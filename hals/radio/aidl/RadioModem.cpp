#define LOG_TAG "radio-service.xmm6262"

#include "RadioModem.h"
#include "XmmRadioBridge.h"
#include "legacy_ril_abi.h"

#include <android-base/logging.h>
#include <cstring>

namespace aidl::android::hardware::radio::xmm6262 {

namespace {
constexpr int kReqRadioPower = 23;
constexpr int kReqBasebandVersion = 51;
constexpr int kReqScreenState = 61;
constexpr int kReqDeviceIdentity = 98;
constexpr int kReqShutdown = 129;
constexpr int kReqGetRadioCapability = 130;
constexpr int kReqSendDeviceState = 138;
}  // namespace

std::shared_ptr<modem::IRadioModemResponse> RadioModem::getResponse() const {
    std::lock_guard<std::mutex> lock(mLock);
    return mResponse;
}

std::shared_ptr<modem::IRadioModemIndication> RadioModem::getIndication() const {
    std::lock_guard<std::mutex> lock(mLock);
    return mIndication;
}

void RadioModem::notifyModemReset() {
    if (auto ind = getIndication()) {
        ind->modemReset(RadioIndicationType::UNSOLICITED, "XMM6262 modem reset");
    }
}

void RadioModem::notifyRadioStateChanged(modem::RadioState state) {
    if (auto ind = getIndication()) {
        ind->radioStateChanged(RadioIndicationType::UNSOLICITED, state);
    }
}

ScopedAStatus RadioModem::setResponseFunctions(
        const std::shared_ptr<modem::IRadioModemResponse>& response,
        const std::shared_ptr<modem::IRadioModemIndication>& indication) {
    {
        std::lock_guard<std::mutex> lock(mLock);
        mResponse = response;
        mIndication = indication;
    }
    if (indication) {
        indication->rilConnected(RadioIndicationType::UNSOLICITED);
        indication->radioStateChanged(RadioIndicationType::UNSOLICITED,
                                      XmmRadioBridge::instance().getRadioState());
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioModem::responseAcknowledgement() {
    return ScopedAStatus::ok();
}

ScopedAStatus RadioModem::enableModem(int32_t serial, bool on) {
    {
        std::lock_guard<std::mutex> lock(mLock);
        mModemEnabled = on;
    }
    if (auto resp = getResponse()) {
        resp->enableModemResponse(makeResp(serial));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioModem::getModemStackStatus(int32_t serial) {
    bool enabled;
    {
        std::lock_guard<std::mutex> lock(mLock);
        enabled = mModemEnabled;
    }
    if (auto resp = getResponse()) {
        resp->getModemStackStatusResponse(makeResp(serial), enabled);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioModem::getBasebandVersion(int32_t serial) {
    XmmRadioBridge::instance().submitVoid(
            kReqBasebandVersion, [this, serial](RadioError err, const void* data, size_t len) {
                std::string ver;
                if (err == RadioError::NONE && data && len > 0) {
                    ver.assign(static_cast<const char*>(data),
                               strnlen(static_cast<const char*>(data), len));
                }
                if (auto resp = getResponse()) {
                    resp->getBasebandVersionResponse(makeResp(serial, err), ver);
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioModem::getDeviceIdentity(int32_t serial) {
    XmmRadioBridge::instance().submitVoid(
            kReqDeviceIdentity, [this, serial](RadioError err, const void* data, size_t len) {
                std::string imei, imeisv, esn, meid;
                if (err == RadioError::NONE && data && len >= 4 * sizeof(const char*)) {
                    auto* strs = static_cast<const char* const*>(data);
                    if (strs[0]) imei = strs[0];
                    if (strs[1]) imeisv = strs[1];
                    if (strs[2]) esn = strs[2];
                    if (strs[3]) meid = strs[3];
                }
                if (auto resp = getResponse()) {
                    resp->getDeviceIdentityResponse(makeResp(serial, err), imei, imeisv, esn, meid);
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioModem::getImei(int32_t serial) {
    XmmRadioBridge::instance().submitVoid(
            kReqDeviceIdentity, [this, serial](RadioError err, const void* data, size_t len) {
                modem::ImeiInfo info{};
                if (err == RadioError::NONE && data && len >= 2 * sizeof(const char*)) {
                    auto* strs = static_cast<const char* const*>(data);
                    info.type = modem::ImeiInfo::ImeiType::PRIMARY;
                    if (strs[0]) info.imei = strs[0];
                    if (strs[1]) info.svn = strs[1];
                }
                if (auto resp = getResponse()) {
                    resp->getImeiResponse(makeResp(serial, err), info);
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioModem::getRadioCapability(int32_t serial) {
    XmmRadioBridge::instance().submitVoid(
            kReqGetRadioCapability, [this, serial](RadioError err, const void* data, size_t len) {
                modem::RadioCapability rc{};
                if (err == RadioError::NONE && data && len >= sizeof(RECON_RIL_RadioCapability)) {
                    const auto* src = static_cast<const RECON_RIL_RadioCapability*>(data);
                    rc.session = src->session;
                    rc.phase = src->phase;
                    rc.raf = src->rat;
                    rc.logicalModemUuid.assign(
                            src->logicalModemUuid,
                            strnlen(src->logicalModemUuid, sizeof(src->logicalModemUuid)));
                    rc.status = src->status;
                }
                if (auto resp = getResponse()) {
                    resp->getRadioCapabilityResponse(makeResp(serial, err), rc);
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioModem::setRadioCapability(int32_t serial, const modem::RadioCapability& rc) {
    modem::RadioCapability out = rc;
    out.status = modem::RadioCapability::STATUS_SUCCESS;
    if (auto resp = getResponse()) {
        resp->setRadioCapabilityResponse(makeResp(serial), out);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioModem::setRadioPower(int32_t serial, bool powerOn, bool /*forEmergencyCall*/,
                                        bool /*preferredForEmergencyCall*/) {
    int on = powerOn ? 1 : 0;
    XmmRadioBridge::instance().submit(
            kReqRadioPower, &on, sizeof(on),
            [this, serial](RadioError err, const void* /*data*/, size_t /*len*/) {
                if (auto resp = getResponse()) {
                    resp->setRadioPowerResponse(makeResp(serial, err));
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioModem::sendDeviceState(int32_t serial, modem::DeviceStateType stateType,
                                          bool state) {
    if (stateType == modem::DeviceStateType::POWER_SAVE_MODE) {
        int on = state ? 0 : 1;
        XmmRadioBridge::instance().submit(
                kReqScreenState, &on, sizeof(on),
                [this, serial](RadioError err, const void* /*data*/, size_t /*len*/) {
                    if (auto resp = getResponse()) {
                        resp->sendDeviceStateResponse(makeResp(serial, err));
                    }
                });
        return ScopedAStatus::ok();
    }
    int args[2] = {static_cast<int>(stateType), state ? 1 : 0};
    XmmRadioBridge::instance().submit(
            kReqSendDeviceState, args, sizeof(args),
            [this, serial](RadioError err, const void* /*data*/, size_t /*len*/) {
                if (auto resp = getResponse()) {
                    resp->sendDeviceStateResponse(makeResp(serial, err));
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioModem::requestShutdown(int32_t serial) {
    XmmRadioBridge::instance().submitVoid(
            kReqShutdown, [this, serial](RadioError err, const void* /*data*/, size_t /*len*/) {
                if (auto resp = getResponse()) {
                    resp->requestShutdownResponse(makeResp(serial, err));
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioModem::getHardwareConfig(int32_t serial) {
    XmmRadioBridge::instance().submitVoid(
            kReqGetRadioCapability, [this, serial](RadioError err, const void* data, size_t len) {
                auto resp = getResponse();
                if (!resp) return;
                if (err != RadioError::NONE || !data || len < sizeof(RECON_RIL_RadioCapability)) {
                    if (err == RadioError::NONE) err = RadioError::GENERIC_FAILURE;
                    resp->getHardwareConfigResponse(makeResp(serial, err), {});
                    return;
                }
                const auto* cap = static_cast<const RECON_RIL_RadioCapability*>(data);
                using Config = modem::HardwareConfig;
                Config radio{}, sim{};
                radio.type = Config::TYPE_MODEM;
                radio.uuid.assign(cap->logicalModemUuid,
                                  strnlen(cap->logicalModemUuid, sizeof(cap->logicalModemUuid)));
                const auto state = XmmRadioBridge::instance().getRadioState();
                radio.state = Config::STATE_DISABLED;
                if (state == modem::RadioState::ON) radio.state = Config::STATE_ENABLED;
                if (state == modem::RadioState::OFF) radio.state = Config::STATE_STANDBY;
                auto& hw = radio.modem.emplace_back();
                hw.rat = static_cast<RadioTechnology>(cap->rat);
                hw.maxVoiceCalls = hw.maxDataCalls = hw.maxStandby = 1;
                sim.type = Config::TYPE_SIM;
                sim.uuid = "com.samsung.sim0";
                sim.state = radio.state;
                sim.sim.emplace_back().modemUuid = radio.uuid;
                resp->getHardwareConfigResponse(makeResp(serial), {radio, sim});
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioModem::getModemActivityInfo(int32_t serial) {
    if (auto resp = getResponse()) {
        resp->getModemActivityInfoResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), {});
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioModem::nvReadItem(int32_t serial, modem::NvItem /*itemId*/) {
    if (auto resp = getResponse()) {
        resp->nvReadItemResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), "");
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioModem::nvResetConfig(int32_t serial, modem::ResetNvType /*type*/) {
    if (auto resp = getResponse()) {
        resp->nvResetConfigResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioModem::nvWriteCdmaPrl(int32_t serial, const std::vector<uint8_t>& /*prl*/) {
    if (auto resp = getResponse()) {
        resp->nvWriteCdmaPrlResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioModem::nvWriteItem(int32_t serial, const modem::NvWriteItem& /*item*/) {
    if (auto resp = getResponse()) {
        resp->nvWriteItemResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

}  // namespace aidl::android::hardware::radio::xmm6262
