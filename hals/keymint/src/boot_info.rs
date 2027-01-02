//
// SPDX-FileCopyrightText: The LineageOS Project
// SPDX-License-Identifier: Apache-2.0
//

//! Boot and attestation ID property collection for Exynos 4412 devices.

use kmr_hal::{env::get_property, HalServiceError, SerializedChannel};
use log::{error, info};
use std::ops::DerefMut;
use std::sync::{Arc, Mutex};

/// Send boot info and attestation ID info to the KeyMint TA.
pub fn send_boot_info_and_attestation_id_info<T: SerializedChannel>(
    channel: &Arc<Mutex<T>>,
) -> Result<(), HalServiceError> {
    let boot_req = get_boot_info();
    info!("Exynos4 KeyMint boot info: {:?}", boot_req);
    kmr_hal::send_boot_info(channel.lock().unwrap().deref_mut(), boot_req)
        .map_err(|e| format!("Failed to send boot info: {e:?}"))?;

    let attest_ids = attestation_id_info();
    if let Err(e) = kmr_hal::send_attest_ids(channel.lock().unwrap().deref_mut(), attest_ids) {
        error!("Failed to send attestation ID info: {e:?}");
    } else {
        info!("Sent attestation ID info to Exynos4 KeyMint TA.");
    }
    Ok(())
}

fn attestation_property(name: &str) -> Vec<u8> {
    let prop_val = get_property(&format!("ro.product.vendor.{name}")).unwrap_or_default();
    if !prop_val.is_empty() {
        prop_val
    } else {
        get_property(&format!("ro.product.{name}"))
            .unwrap_or_else(|prop_name| format!("{prop_name} unavailable"))
    }
    .into_bytes()
}

fn attestation_id_info() -> kmr_wire::AttestationIdInfo {
    let serial = get_property("ro.serialno").unwrap_or_default().into_bytes();
    kmr_wire::AttestationIdInfo {
        brand: attestation_property("brand"),
        device: attestation_property("device"),
        product: attestation_property("name"),
        serial,
        manufacturer: attestation_property("manufacturer"),
        model: attestation_property("model"),
        imei: Vec::new(),
        imei2: Vec::new(),
        meid: Vec::new(),
    }
}

fn get_boot_info() -> kmr_wire::SetBootInfoRequest {
    let vbmeta_digest = get_property("ro.boot.vbmeta.digest").unwrap_or_default();
    let verified_boot_hash = if vbmeta_digest.is_empty() {
        vec![0u8; 32]
    } else {
        hex::decode(&vbmeta_digest).unwrap_or_else(|_| vec![0u8; 32])
    };

    let device_boot_locked = matches!(
        get_property("ro.boot.vbmeta.device_state").unwrap_or_default().as_str(),
        "locked"
    );

    let verified_boot_key = if device_boot_locked {
        let key_digest = get_property("ro.boot.vbmeta.public_key_digest").unwrap_or_default();
        if key_digest.is_empty() {
            vec![0u8; 32]
        } else {
            hex::decode(&key_digest).unwrap_or_else(|_| vec![0u8; 32])
        }
    } else {
        // KeyMint / VTS requires 32 zero bytes when bootloader is unlocked.
        vec![0u8; 32]
    };

    let verified_boot_state = match get_property("ro.boot.verifiedbootstate")
        .unwrap_or_default()
        .as_str()
    {
        "green" => 0,  // Verified
        "yellow" => 1, // SelfSigned
        "orange" => 2, // Unverified
        "red" => 3,    // Failed
        _ => 2,        // Unverified on legacy Samsung S-Boot
    };

    let boot_patchlevel_prop = get_property("ro.vendor.build.security_patch")
        .ok()
        .filter(|v| !v.is_empty())
        .or_else(|| {
            get_property(kmr_hal::env::OS_PATCHLEVEL_PROPERTY)
                .ok()
                .filter(|v| !v.is_empty())
        })
        .unwrap_or_else(|| "1970-09-19".to_string());
    let boot_patchlevel =
        kmr_hal::env::extract_patchlevel(&boot_patchlevel_prop).unwrap_or(19700919);

    kmr_wire::SetBootInfoRequest {
        verified_boot_key,
        device_boot_locked,
        verified_boot_state,
        verified_boot_hash,
        boot_patchlevel,
    }
}
