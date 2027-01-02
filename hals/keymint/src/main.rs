//
// SPDX-FileCopyrightText: The LineageOS Project
// SPDX-License-Identifier: Apache-2.0
//

//! Open-source Exynos 4 AIDL KeyMint V5 HAL backed by Exynos 4412 TrustZone (MobiCore).

extern crate alloc;

mod attest;
mod boot_info;
mod clock;
mod keys;
mod mobicore;
mod rpc;

use kmr_crypto_boring::rng::BoringRng;
use kmr_hal::{register_binder_services, HalServiceError, SerializedChannel, ALL_HALS};
use kmr_ta::device::{
    BootloaderDone, CsrSigningAlgorithm, Implementation, TrustedPresenceUnsupported,
};
use kmr_ta::{HardwareInfo, KeyMintTa, RpcInfo, RpcInfoV3};
use kmr_wire::keymint::SecurityLevel;
use kmr_wire::rpc::MINIMUM_SUPPORTED_KEYS_IN_CSR;
use log::{error, info};
use std::ops::DerefMut;
use std::sync::{mpsc, Arc, Mutex};

static SERVICE_INSTANCE: &str = "default";

fn main() {
    if let Err(HalServiceError(e)) = inner_main() {
        panic!("Exynos4 KeyMint HAL service failed: {:?}", e);
    }
}

fn build_exynos_ta(tz: Arc<Mutex<keys::TrustZoneState>>) -> KeyMintTa {
    let hw_info = HardwareInfo {
        version_number: 1,
        security_level: SecurityLevel::TrustedEnvironment,
        impl_name: "Exynos4 MobiCore KeyMint",
        author_name: "LineageOS",
        unique_id: "Exynos4412 MobiCore TA",
    };
    let rpc_info_v3 = RpcInfoV3 {
        author_name: "LineageOS",
        unique_id: "Exynos4412 MobiCore TA",
        fused: false,
        supported_num_of_keys_in_csr: MINIMUM_SUPPORTED_KEYS_IN_CSR,
    };

    let crypto_impls =
        kmr_crypto_boring::implementation(Box::new(BoringRng), Box::new(clock::BootTimeClock::new()));

    let dev = Implementation {
        keys: Box::new(keys::ExynosKeys::new(Arc::clone(&tz))),
        sign_info: Some(Box::new(attest::CertSignInfo::new())),
        attest_ids: None,
        sdd_mgr: None,
        bootloader: Box::new(BootloaderDone),
        sk_wrapper: None,
        tup: Box::new(TrustedPresenceUnsupported),
        legacy_key: None,
        rpc: Box::new(rpc::Artifacts::new(
            keys::ExynosRpcDerive::new(tz),
            CsrSigningAlgorithm::EdDSA,
        )),
    };

    KeyMintTa::new(hw_info, RpcInfo::V3(rpc_info_v3), crypto_impls, dev)
}

fn inner_main() -> Result<(), HalServiceError> {
    android_logger::init_once(
        android_logger::Config::default()
            .with_tag("keymint-hal-exynos4")
            .with_max_level(log::LevelFilter::Info)
            .with_log_buffer(android_logger::LogId::System),
    );
    std::panic::set_hook(Box::new(|panic_info| {
        error!("{}", panic_info);
    }));

    info!("Starting Exynos4 MobiCore AIDL KeyMint V5 HAL service.");

    let session = mobicore::MobiCoreSession::open()
        .map_err(|e| HalServiceError(format!("Failed to initialize Exynos4 MobiCore: {e}")))?;
    let tz_state = Arc::new(Mutex::new(keys::TrustZoneState::new(session)));

    binder::ProcessState::start_thread_pool();

    let channel = Arc::new(Mutex::new(LocalTa::new(tz_state)));

    boot_info::send_boot_info_and_attestation_id_info(&channel)?;

    if let Err(e) = kmr_hal::send_hal_info(channel.lock().unwrap().deref_mut()) {
        error!("Failed to send HAL info: {:?}", e);
    }

    register_binder_services(&channel, ALL_HALS, SERVICE_INSTANCE)?;

    info!("Exynos4 KeyMint V5 binder services registered.");
    binder::ProcessState::join_thread_pool();
    info!("Exynos4 KeyMint HAL service terminating.");
    Ok(())
}

#[derive(Debug)]
struct LocalTa {
    in_tx: mpsc::Sender<Vec<u8>>,
    out_rx: mpsc::Receiver<Vec<u8>>,
}

impl LocalTa {
    fn new(tz_state: Arc<Mutex<keys::TrustZoneState>>) -> Self {
        let (in_tx, in_rx) = mpsc::channel();
        let (out_tx, out_rx) = mpsc::channel();

        std::thread::spawn(move || {
            let mut ta = build_exynos_ta(tz_state);
            loop {
                let req_data: Vec<u8> = in_rx.recv().expect("failed to receive TA request");
                let rsp_data = ta.process(&req_data);
                out_tx.send(rsp_data).expect("failed to send TA response");
            }
        });
        Self { in_tx, out_rx }
    }
}

impl SerializedChannel for LocalTa {
    const MAX_SIZE: usize = 4000;

    fn execute(&mut self, req_data: &[u8]) -> binder::Result<Vec<u8>> {
        self.in_tx.send(req_data.to_vec()).expect("failed to send TA request");
        Ok(self.out_rx.recv().expect("failed to receive TA response"))
    }
}
