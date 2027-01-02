//
// SPDX-FileCopyrightText: The LineageOS Project
// SPDX-License-Identifier: Apache-2.0
//

//! Exynos 4412 TrustZone-backed KeyMint key derivation (`RetrieveKeyMaterial` and RKP HBK).
//!
//! Root key wrapping (`root_kek`), `UNIQUE_ID` HBK (`unique_id_hbk`), and `IRemotelyProvisionedComponent`
//! HBK (`derive_bytes`) are derived inside Exynos 4412 Secure World via MobiCore `CMD 5` (HMAC-SHA256)
//! using a 108-byte hardware-sealed `MC_SO_CONTEXT_TLT` Secure Object minted by `CMD 4`
//! (`TEE_HMACKeyGenerate`). The Secure Object is encrypted and authenticated by the Exynos 4412
//! TrustZone OS (`tzsw`) with the SoC hardware root key and contains no plaintext secret.

use crate::mobicore::{is_valid_keymaster_so, MobiCoreSession};
use crate::rpc::DeriveBytes;
use kmr_common::crypto::{self, Hkdf, Sha256};
use kmr_common::{km_err, rpc_err, Error};
use kmr_crypto_boring::hmac::BoringHmac;
use kmr_crypto_boring::sha256::BoringSha256;
use kmr_ta::device::RetrieveKeyMaterial;
use log::{info, warn};
use std::fs::{self, File, OpenOptions};
use std::io::Write;
use std::os::unix::fs::OpenOptionsExt;
use std::path::Path;
use std::sync::{Arc, Mutex};

const DATA_DIR: &str = "/data/vendor/keymint";
const HBK_BLOB_PATH: &str = "/data/vendor/keymint/tz_hbk.blob";
const HBK_TMP_PATH: &str = "/data/vendor/keymint/tz_hbk.blob.tmp";

const DOMAIN_SELFTEST: &[u8] = b"Exynos4-KeyMint-V5-SelfTest";
const DOMAIN_ROOT_KEK: &[u8] = b"Exynos4-KeyMint-V5-RootKEK";
const DOMAIN_UNIQUE_ID_HBK: &[u8] = b"Exynos4-KeyMint-V5-UniqueIdHBK";
const DOMAIN_RKP_HBK: &[u8] = b"Exynos4-KeyMint-V5-RKP-HBK\0";

/// Shared state protecting the single Exynos 4 MobiCore Keymaster session and
/// lazily persisted 108-byte TrustZone-sealed HBK Secure Object.
pub struct TrustZoneState {
    session: MobiCoreSession,
    hbk_blob: Option<Vec<u8>>,
    hbk_persisted: bool,
}

impl TrustZoneState {
    pub fn new(session: MobiCoreSession) -> Self {
        Self { session, hbk_blob: None, hbk_persisted: false }
    }

    /// Return the 108-byte TrustZone-sealed `MC_SO_CONTEXT_TLT` HBK Secure Object.
    ///
    /// Lazily loads `/data/vendor/keymint/tz_hbk.blob` once `/data` is mounted,
    /// or generates and atomically persists a new Secure Object via TrustZone `CMD 4`.
    fn get_or_init_hbk_blob(&mut self) -> Result<Vec<u8>, String> {
        if self.hbk_persisted {
            if let Some(ref blob) = self.hbk_blob {
                return Ok(blob.clone());
            }
        }

        // Try loading an existing persisted TrustZone-sealed HBK blob.
        if let Ok(bytes) = fs::read(HBK_BLOB_PATH) {
            if is_valid_keymaster_so(&bytes) {
                match self.session.hmac_sha256(&bytes, DOMAIN_SELFTEST) {
                    Ok(_) => {
                        info!("Loaded and verified persisted Exynos4 TrustZone HBK blob ({} bytes)", bytes.len());
                        self.hbk_blob = Some(bytes.clone());
                        self.hbk_persisted = true;
                        return Ok(bytes);
                    }
                    Err(e) => {
                        warn!(
                            "Persisted HBK blob failed TrustZone unseal self-test ({e}); regenerating"
                        );
                    }
                }
            } else {
                warn!(
                    "Persisted HBK blob at {HBK_BLOB_PATH} has invalid header (len={}); regenerating",
                    bytes.len()
                );
            }
        }

        // If /data/vendor/keymint exists (post-fs-data mounted), generate & persist atomically.
        if Path::new(DATA_DIR).is_dir() {
            let blob = match self.hbk_blob.clone() {
                Some(existing) if is_valid_keymaster_so(&existing) => existing,
                _ => self.session.hmac_key_generate()?,
            };
            persist_blob_atomic(&blob)?;
            info!(
                "Generated and persisted Exynos4 TrustZone HBK blob to {HBK_BLOB_PATH} ({} bytes)",
                blob.len()
            );
            self.hbk_blob = Some(blob.clone());
            self.hbk_persisted = true;
            return Ok(blob);
        }

        // Fallback if invoked before /data is mounted: mint an ephemeral TrustZone-sealed
        // Secure Object (still chip-bound via `kek_context` inside each keyblob).
        if let Some(ref blob) = self.hbk_blob {
            return Ok(blob.clone());
        }
        warn!(
            "{DATA_DIR} not yet available during early boot; using TrustZone-sealed HBK in keyblob kek_context"
        );
        let blob = self.session.hmac_key_generate()?;
        self.hbk_blob = Some(blob.clone());
        Ok(blob)
    }

    fn hmac_sha256(&mut self, sealed_blob: &[u8], msg: &[u8]) -> Result<[u8; 32], String> {
        self.session.hmac_sha256(sealed_blob, msg)
    }
}

fn persist_blob_atomic(blob: &[u8]) -> Result<(), String> {
    {
        let mut f = OpenOptions::new()
            .write(true)
            .create(true)
            .truncate(true)
            .mode(0o600)
            .open(HBK_TMP_PATH)
            .map_err(|e| format!("failed to open {HBK_TMP_PATH}: {e}"))?;
        f.write_all(blob).map_err(|e| format!("failed to write {HBK_TMP_PATH}: {e}"))?;
        f.sync_all().map_err(|e| format!("failed to sync {HBK_TMP_PATH}: {e}"))?;
    }
    fs::rename(HBK_TMP_PATH, HBK_BLOB_PATH)
        .map_err(|e| format!("failed to rename {HBK_TMP_PATH} -> {HBK_BLOB_PATH}: {e}"))?;
    if let Ok(dir) = File::open(DATA_DIR) {
        let _ = dir.sync_all();
    }
    Ok(())
}

/// Hardware-backed [`RetrieveKeyMaterial`] implementation using Exynos 4412 TrustZone.
pub struct ExynosKeys {
    tz: Arc<Mutex<TrustZoneState>>,
}

impl ExynosKeys {
    pub fn new(tz: Arc<Mutex<TrustZoneState>>) -> Self {
        Self { tz }
    }
}

impl RetrieveKeyMaterial for ExynosKeys {
    fn kek_context(&self) -> Result<Vec<u8>, Error> {
        let mut tz = self
            .tz
            .lock()
            .map_err(|_| km_err!(UnknownError, "TrustZone mutex poisoned"))?;
        tz.get_or_init_hbk_blob()
            .map_err(|e| km_err!(UnknownError, "failed to get Exynos4 TZ HBK blob: {e}"))
    }

    fn kek_context_is_outdated(&self, kek_context: &[u8]) -> Result<bool, Error> {
        if kek_context.is_empty() {
            // Keyblob was wrapped by the previous `keymint-service.nonsecure` HAL.
            // Signal `KeyRequiresUpgrade` so keystore2 automatically re-wraps it with
            // our Exynos 4412 TrustZone-derived KEK via `upgradeKey()`.
            return Ok(true);
        }
        if is_valid_keymaster_so(kek_context) {
            return Ok(false);
        }
        Err(km_err!(
            InvalidKeyBlob,
            "unrecognized KEK context (len={})",
            kek_context.len()
        ))
    }

    fn root_kek(&self, context: &[u8]) -> Result<crypto::OpaqueOr<crypto::hmac::Key>, Error> {
        if context.is_empty() {
            // Legacy empty-context keyblob path reached only during `upgradeKey()`
            // back-level decryption (`kek_context_is_outdated(&[]) == true` blocks direct use).
            info!("Unwrapping legacy nonsecure keyblob for upgrade to Exynos4 TrustZone KEK");
            return Ok(crypto::hmac::Key::new([0u8; 16].to_vec()).into());
        }
        if !is_valid_keymaster_so(context) {
            return Err(km_err!(
                InvalidKeyBlob,
                "invalid Exynos4 TrustZone KEK context (len={})",
                context.len()
            ));
        }

        let mut tz = self
            .tz
            .lock()
            .map_err(|_| km_err!(UnknownError, "TrustZone mutex poisoned"))?;
        let mut kek = tz
            .hmac_sha256(context, DOMAIN_ROOT_KEK)
            .map_err(|e| km_err!(UnknownError, "TrustZone root_kek derivation failed: {e}"))?;
        let key = crypto::hmac::Key::new(kek.to_vec());
        kek.fill(0);
        Ok(key.into())
    }

    fn kak(&self) -> Result<crypto::OpaqueOr<crypto::aes::Key>, Error> {
        // Must match `kFakeKeyAgreementKey` in `com.android.hardware.gatekeeper.nonsecure`
        // so ISharedSecret negotiation succeeds and lockscreen auth tokens verify cleanly.
        Ok(crypto::aes::Key::Aes256([0u8; 32]).into())
    }

    fn unique_id_hbk(&self, _ckdf: &dyn crypto::Ckdf) -> Result<crypto::hmac::Key, Error> {
        let mut tz = self
            .tz
            .lock()
            .map_err(|_| km_err!(UnknownError, "TrustZone mutex poisoned"))?;
        let blob = tz
            .get_or_init_hbk_blob()
            .map_err(|e| km_err!(UnknownError, "failed to get Exynos4 TZ HBK blob: {e}"))?;
        let mut hbk = tz
            .hmac_sha256(&blob, DOMAIN_UNIQUE_ID_HBK)
            .map_err(|e| km_err!(UnknownError, "TrustZone unique_id_hbk failed: {e}"))?;
        let key = crypto::hmac::Key::new(hbk.to_vec());
        hbk.fill(0);
        Ok(key)
    }
}

/// Hardware-backed [`DeriveBytes`] implementation for `IRemotelyProvisionedComponent` V3
/// backed by the persisted Exynos 4412 TrustZone HBK Secure Object.
pub struct ExynosRpcDerive {
    tz: Arc<Mutex<TrustZoneState>>,
}

impl ExynosRpcDerive {
    pub fn new(tz: Arc<Mutex<TrustZoneState>>) -> Self {
        Self { tz }
    }
}

impl DeriveBytes for ExynosRpcDerive {
    fn derive_bytes(&self, context: &[u8], output_len: usize) -> Result<Vec<u8>, Error> {
        // Keep TrustZone WSM input compact (well within a single 4 KiB page).
        let mut msg = Vec::with_capacity(DOMAIN_RKP_HBK.len() + 64);
        msg.extend_from_slice(DOMAIN_RKP_HBK);
        if context.len() <= 256 {
            msg.extend_from_slice(context);
        } else {
            let digest = BoringSha256.hash(context)?;
            msg.extend_from_slice(&digest);
        }

        let mut prk = {
            let mut tz = self
                .tz
                .lock()
                .map_err(|_| rpc_err!(Failed, "TrustZone mutex poisoned"))?;
            let blob = tz
                .get_or_init_hbk_blob()
                .map_err(|e| rpc_err!(Failed, "failed to get Exynos4 TZ HBK blob: {e}"))?;
            tz.hmac_sha256(&blob, &msg)
                .map_err(|e| rpc_err!(Failed, "TrustZone RKP HBK derivation failed: {e}"))?
        };

        let derived = BoringHmac.hkdf(&[], &prk, context, output_len);
        prk.fill(0);
        derived
    }
}
