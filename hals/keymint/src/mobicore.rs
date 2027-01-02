//
// SPDX-FileCopyrightText: The LineageOS Project
// SPDX-License-Identifier: Apache-2.0
//

//! Userspace ioctl client for the mainline Exynos 4 MobiCore TrustZone driver
//! (`/dev/mobicore`) and the signed Exynos 4412 Keymaster Trustlet
//! (`07060000000000000000000000000000.tlbin`).

use log::{info, warn};
use std::ffi::CString;
use std::fs;
use std::io;
use std::mem::size_of;
use std::os::unix::io::RawFd;

const DEVICE_PATH: &str = "/dev/mobicore";
const TRUSTLET_PATH: &str = "/vendor/firmware/mobicore/07060000000000000000000000000000.tlbin";

const EXYNOS_MC_IOC_MAGIC: u8 = b'M';
const EXYNOS_MC_MAX_BUFS: usize = 4;
const EXYNOS_MC_PRODUCT_LEN: usize = 64;

const EXYNOS_MC_BUF_IN: u32 = 1 << 0;
const EXYNOS_MC_BUF_OUT: u32 = 1 << 1;

const MC_STATUS_INITIALIZED: u32 = 2;

/// Keymaster trustlet (`07060000000000000000000000000000.tlbin`) TCI layout:
/// 11 little-endian 32-bit words (44 bytes).
const KM_TCI_WORDS: usize = 11;
const KM_TCI_LEN: u32 = (KM_TCI_WORDS * size_of::<u32>()) as u32;

/// Keymaster trustlet command IDs verified against `07060000000000000000000000000000.tlbin`.
const CMD_HMAC_KEY_GEN: u32 = 4;
const CMD_HMAC_SIGN: u32 = 5;

/// Algorithm selector `tci[9]` for `CMD_HMAC_SIGN`:
/// 0 = HMAC-SHA1 (20 bytes), 1 = HMAC-SHA256 (32 bytes).
const HMAC_ALG_SHA256: u32 = 1;

/// Exact size of the MobiCore v2.1 `MC_SO_CONTEXT_TLT` Secure Object returned by
/// `CMD_HMAC_KEY_GEN` (44-byte header + 16-byte IV + 16-byte ciphertext + 32-byte MAC).
pub const KEYMASTER_SO_LEN: usize = 108;

/// UUID of the Exynos 4 Keymaster trustlet embedded in the Secure Object header.
const KEYMASTER_TL_UUID: [u8; 16] = [
    0x07, 0x06, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
];

const MC_SO_TYPE_REGULAR: u32 = 1;
const MC_SO_CONTEXT_TLT: u32 = 1;

// Linux generic ioctl encoding (<uapi/asm-generic/ioctl.h>).
const IOC_NRBITS: u32 = 8;
const IOC_TYPEBITS: u32 = 8;
const IOC_SIZEBITS: u32 = 14;
const IOC_NRSHIFT: u32 = 0;
const IOC_TYPESHIFT: u32 = IOC_NRSHIFT + IOC_NRBITS;
const IOC_SIZESHIFT: u32 = IOC_TYPESHIFT + IOC_TYPEBITS;
const IOC_DIRSHIFT: u32 = IOC_SIZESHIFT + IOC_SIZEBITS;
const IOC_WRITE: u32 = 1;
const IOC_READ: u32 = 2;

const fn ioc(dir: u32, ty: u8, nr: u8, size: usize) -> libc::Ioctl {
    ((dir << IOC_DIRSHIFT)
        | ((ty as u32) << IOC_TYPESHIFT)
        | ((nr as u32) << IOC_NRSHIFT)
        | ((size as u32) << IOC_SIZESHIFT)) as libc::Ioctl
}

const fn ior<T>(ty: u8, nr: u8) -> libc::Ioctl {
    ioc(IOC_READ, ty, nr, size_of::<T>())
}

const fn iowr<T>(ty: u8, nr: u8) -> libc::Ioctl {
    ioc(IOC_READ | IOC_WRITE, ty, nr, size_of::<T>())
}

#[repr(C)]
#[derive(Clone, Copy)]
#[allow(dead_code)]
struct ExynosMcInfo {
    state: u32,
    mci_version: u32,
    product_id: [u8; EXYNOS_MC_PRODUCT_LEN],
    version_mci: u32,
    version_so: u32,
    version_mclf: u32,
    version_container: u32,
    version_mc_config: u32,
    version_tl_api: u32,
    version_dr_api: u32,
    version_cmp: u32,
}

#[repr(C)]
#[derive(Clone, Copy)]
#[allow(dead_code)]
struct ExynosMcOpenSession {
    tlbin_ptr: u64,
    tlbin_len: u32,
    tci_len: u32,
    session_id: u32,
    mcp_result: u32,
}

#[repr(C)]
#[derive(Clone, Copy)]
#[allow(dead_code)]
struct ExynosMcCloseSession {
    session_id: u32,
    mcp_result: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
#[allow(dead_code)]
struct ExynosMcBufDesc {
    user_ptr: u64,
    len: u32,
    tci_sva_offset: u32,
    flags: u32,
    reserved: u32,
}

#[repr(C)]
#[derive(Clone, Copy)]
#[allow(dead_code)]
struct ExynosMcTransact {
    session_id: u32,
    tci_len: u32,
    tci_ptr: u64,
    num_bufs: u32,
    nq_payload: i32,
    bufs: [ExynosMcBufDesc; EXYNOS_MC_MAX_BUFS],
}

// Compile-time UAPI ABI verification against include/uapi/linux/exynos_mobicore.h.
const _: () = assert!(size_of::<ExynosMcInfo>() == 104);
const _: () = assert!(size_of::<ExynosMcOpenSession>() == 24);
const _: () = assert!(size_of::<ExynosMcCloseSession>() == 8);
const _: () = assert!(size_of::<ExynosMcBufDesc>() == 24);
const _: () = assert!(size_of::<ExynosMcTransact>() == 120);

const IOCTL_GET_INFO: libc::Ioctl = ior::<ExynosMcInfo>(EXYNOS_MC_IOC_MAGIC, 0x01);
const IOCTL_OPEN_SESSION: libc::Ioctl = iowr::<ExynosMcOpenSession>(EXYNOS_MC_IOC_MAGIC, 0x02);
const IOCTL_CLOSE_SESSION: libc::Ioctl = iowr::<ExynosMcCloseSession>(EXYNOS_MC_IOC_MAGIC, 0x03);
const IOCTL_TRANSACT: libc::Ioctl = iowr::<ExynosMcTransact>(EXYNOS_MC_IOC_MAGIC, 0x04);

/// Validate that `blob` has the expected 108-byte MobiCore `MC_SO_CONTEXT_TLT`
/// header bound to the Exynos 4 Keymaster trustlet (`07060000...`).
pub fn is_valid_keymaster_so(blob: &[u8]) -> bool {
    if blob.len() != KEYMASTER_SO_LEN {
        return false;
    }
    let so_type = u32::from_le_bytes([blob[0], blob[1], blob[2], blob[3]]);
    let so_ctx = u32::from_le_bytes([blob[8], blob[9], blob[10], blob[11]]);
    so_type == MC_SO_TYPE_REGULAR
        && so_ctx == MC_SO_CONTEXT_TLT
        && blob[20..36] == KEYMASTER_TL_UUID
}

/// Active session with the Exynos 4412 Keymaster TrustZone trustlet.
pub struct MobiCoreSession {
    fd: RawFd,
    session_id: u32,
}

impl MobiCoreSession {
    /// Open `/dev/mobicore`, verify TrustZone state, and load the signed Keymaster trustlet.
    pub fn open() -> Result<Self, String> {
        let dev_path = CString::new(DEVICE_PATH).map_err(|e| format!("invalid path: {e}"))?;
        // Safety: `dev_path` is a valid NUL-terminated C string.
        let fd = unsafe { libc::open(dev_path.as_ptr(), libc::O_RDWR | libc::O_CLOEXEC) };
        if fd < 0 {
            let err = io::Error::last_os_error();
            return Err(format!("open({DEVICE_PATH}) failed: {err}"));
        }

        match Self::init_session(fd) {
            Ok(session) => Ok(session),
            Err(e) => {
                // Safety: `fd` is a valid open file descriptor owned here.
                unsafe { libc::close(fd) };
                Err(e)
            }
        }
    }

    fn init_session(fd: RawFd) -> Result<Self, String> {
        let mut mc_info = ExynosMcInfo {
            state: 0,
            mci_version: 0,
            product_id: [0u8; EXYNOS_MC_PRODUCT_LEN],
            version_mci: 0,
            version_so: 0,
            version_mclf: 0,
            version_container: 0,
            version_mc_config: 0,
            version_tl_api: 0,
            version_dr_api: 0,
            version_cmp: 0,
        };

        // Safety: `IOCTL_GET_INFO` expects a mutable `ExynosMcInfo` pointer.
        let rc = unsafe { libc::ioctl(fd, IOCTL_GET_INFO, &mut mc_info as *mut ExynosMcInfo) };
        if rc < 0 {
            let err = io::Error::last_os_error();
            return Err(format!("EXYNOS_MC_IOCTL_GET_INFO failed: {err}"));
        }

        let nul_pos = mc_info
            .product_id
            .iter()
            .position(|&b| b == 0)
            .unwrap_or(EXYNOS_MC_PRODUCT_LEN);
        let product_id = String::from_utf8_lossy(&mc_info.product_id[..nul_pos]);

        info!(
            "Exynos4 MobiCore ready: product='{}' state={} mci=0x{:08x} so=0x{:08x} mclf=0x{:08x} tl_api=0x{:08x}",
            product_id,
            mc_info.state,
            mc_info.mci_version,
            mc_info.version_so,
            mc_info.version_mclf,
            mc_info.version_tl_api,
        );

        if mc_info.state != MC_STATUS_INITIALIZED {
            return Err(format!(
                "MobiCore SWd not initialized (state={}, expected {})",
                mc_info.state, MC_STATUS_INITIALIZED
            ));
        }

        let tlbin = fs::read(TRUSTLET_PATH)
            .map_err(|e| format!("failed to read trustlet {TRUSTLET_PATH}: {e}"))?;
        if tlbin.is_empty() {
            return Err(format!("trustlet {TRUSTLET_PATH} is empty"));
        }

        let mut open_req = ExynosMcOpenSession {
            tlbin_ptr: tlbin.as_ptr() as usize as u64,
            tlbin_len: tlbin.len() as u32,
            tci_len: KM_TCI_LEN,
            session_id: 0,
            mcp_result: 0,
        };

        // Safety: `tlbin` remains live for the duration of the ioctl call.
        let rc = unsafe {
            libc::ioctl(fd, IOCTL_OPEN_SESSION, &mut open_req as *mut ExynosMcOpenSession)
        };
        if rc < 0 {
            let err = io::Error::last_os_error();
            return Err(format!(
                "EXYNOS_MC_IOCTL_OPEN_SESSION failed: {err} (mcp_result={})",
                open_req.mcp_result
            ));
        }

        info!(
            "Opened Exynos4 Keymaster TrustZone session 0x{:08x} (trustlet {} bytes)",
            open_req.session_id,
            tlbin.len()
        );

        Ok(Self { fd, session_id: open_req.session_id })
    }

    /// Invoke TrustZone `CMD 4` (`TEE_HMACKeyGenerate`) to generate a new 108-byte
    /// chip-bound `MC_SO_CONTEXT_TLT` Secure Object sealed by Exynos 4412 TrustZone.
    pub fn hmac_key_generate(&mut self) -> Result<Vec<u8>, String> {
        let mut out_blob = [0u8; 256];
        let mut tci = [0u32; KM_TCI_WORDS];
        tci[0] = CMD_HMAC_KEY_GEN;
        tci[4] = out_blob.len() as u32;

        let mut req = ExynosMcTransact {
            session_id: self.session_id,
            tci_len: KM_TCI_LEN,
            tci_ptr: tci.as_mut_ptr() as usize as u64,
            num_bufs: 1,
            nq_payload: 0,
            bufs: [ExynosMcBufDesc::default(); EXYNOS_MC_MAX_BUFS],
        };
        req.bufs[0] = ExynosMcBufDesc {
            user_ptr: out_blob.as_mut_ptr() as usize as u64,
            len: out_blob.len() as u32,
            tci_sva_offset: (3 * size_of::<u32>()) as u32,
            flags: EXYNOS_MC_BUF_OUT,
            reserved: 0,
        };

        // Safety: `tci` and `out_blob` stay pinned on stack during synchronous ioctl.
        let rc = unsafe { libc::ioctl(self.fd, IOCTL_TRANSACT, &mut req as *mut ExynosMcTransact) };
        if rc < 0 {
            let err = io::Error::last_os_error();
            return Err(format!(
                "CMD_HMAC_KEY_GEN ioctl failed: {err} (nq_payload={})",
                req.nq_payload
            ));
        }
        if tci[1] != 0 {
            return Err(format!("CMD_HMAC_KEY_GEN trustlet error: rsp_ret={}", tci[1]));
        }

        let blob_len = tci[5] as usize;
        if blob_len == 0 || blob_len > out_blob.len() {
            return Err(format!("CMD_HMAC_KEY_GEN invalid blob_len={blob_len}"));
        }

        let blob = out_blob[..blob_len].to_vec();
        if !is_valid_keymaster_so(&blob) {
            return Err(format!("CMD_HMAC_KEY_GEN returned unexpected SO header (len={blob_len})"));
        }
        Ok(blob)
    }

    /// Invoke TrustZone `CMD 5` (`TEE_HMACSign`, `tci[9] = 1` = HMAC-SHA256) using the
    /// hardware-sealed 108-byte Secure Object inside TrustZone to produce a 32-byte MAC.
    pub fn hmac_sha256(&mut self, sealed_blob: &[u8], msg: &[u8]) -> Result<[u8; 32], String> {
        if !is_valid_keymaster_so(sealed_blob) {
            return Err(format!("invalid Keymaster Secure Object (len={})", sealed_blob.len()));
        }
        if msg.is_empty() {
            return Err("hmac_sha256 message must not be empty".to_string());
        }

        let mut mac = [0u8; 32];
        let mut tci = [0u32; KM_TCI_WORDS];
        tci[0] = CMD_HMAC_SIGN;
        tci[4] = sealed_blob.len() as u32;
        tci[6] = msg.len() as u32;
        tci[8] = mac.len() as u32;
        tci[9] = HMAC_ALG_SHA256;

        let mut req = ExynosMcTransact {
            session_id: self.session_id,
            tci_len: KM_TCI_LEN,
            tci_ptr: tci.as_mut_ptr() as usize as u64,
            num_bufs: 3,
            nq_payload: 0,
            bufs: [ExynosMcBufDesc::default(); EXYNOS_MC_MAX_BUFS],
        };
        req.bufs[0] = ExynosMcBufDesc {
            user_ptr: sealed_blob.as_ptr() as usize as u64,
            len: sealed_blob.len() as u32,
            tci_sva_offset: (3 * size_of::<u32>()) as u32,
            flags: EXYNOS_MC_BUF_IN,
            reserved: 0,
        };
        req.bufs[1] = ExynosMcBufDesc {
            user_ptr: msg.as_ptr() as usize as u64,
            len: msg.len() as u32,
            tci_sva_offset: (5 * size_of::<u32>()) as u32,
            flags: EXYNOS_MC_BUF_IN,
            reserved: 0,
        };
        req.bufs[2] = ExynosMcBufDesc {
            user_ptr: mac.as_mut_ptr() as usize as u64,
            len: mac.len() as u32,
            tci_sva_offset: (7 * size_of::<u32>()) as u32,
            flags: EXYNOS_MC_BUF_OUT,
            reserved: 0,
        };

        // Safety: `tci`, `sealed_blob`, `msg`, and `mac` remain valid during ioctl.
        let rc = unsafe { libc::ioctl(self.fd, IOCTL_TRANSACT, &mut req as *mut ExynosMcTransact) };
        if rc < 0 {
            let err = io::Error::last_os_error();
            return Err(format!(
                "CMD_HMAC_SIGN ioctl failed: {err} (nq_payload={})",
                req.nq_payload
            ));
        }
        if tci[1] != 0 {
            return Err(format!("CMD_HMAC_SIGN trustlet error: rsp_ret={}", tci[1]));
        }
        if tci[8] != 32 {
            return Err(format!("CMD_HMAC_SIGN unexpected mac_len={} (expected 32)", tci[8]));
        }
        Ok(mac)
    }
}

impl Drop for MobiCoreSession {
    fn drop(&mut self) {
        let mut close_req = ExynosMcCloseSession {
            session_id: self.session_id,
            mcp_result: 0,
        };
        // Safety: `self.fd` is a valid open file descriptor.
        let rc = unsafe {
            libc::ioctl(self.fd, IOCTL_CLOSE_SESSION, &mut close_req as *mut ExynosMcCloseSession)
        };
        if rc < 0 {
            warn!(
                "EXYNOS_MC_IOCTL_CLOSE_SESSION failed for session 0x{:08x}: {}",
                self.session_id,
                io::Error::last_os_error()
            );
        }
        // Safety: closing owned file descriptor on drop.
        unsafe { libc::close(self.fd) };
    }
}
