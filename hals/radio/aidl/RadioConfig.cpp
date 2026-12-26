#define LOG_TAG "radio-service.xmm6262"

#include "RadioConfig.h"
#include "XmmRadioBridge.h"
#include "legacy_ril_abi.h"
#include <aidl/android/hardware/radio/sim/CardStatus.h>

namespace aidl::android::hardware::radio::xmm6262 {

namespace {
constexpr int kReqGetSimStatus = 1;

config::SimSlotStatus buildSlotStatus(int32_t cardState, const std::string& iccid) {
    config::SimSlotStatus slot{};
    slot.cardState = cardState;
    slot.supportedMepMode = config::MultipleEnabledProfilesMode::NONE;
    config::SimPortInfo port{};
    port.logicalSlotId = 0;
    port.portActive = true;
    port.iccId = (cardState == sim::CardStatus::STATE_PRESENT) ? iccid : "";
    slot.portInfo = {port};
    return slot;
}
}  // namespace

std::shared_ptr<config::IRadioConfigResponse> RadioConfig::getResponse() const {
    std::lock_guard<std::mutex> lock(mLock);
    return mResponse;
}

std::shared_ptr<config::IRadioConfigIndication> RadioConfig::getIndication() const {
    std::lock_guard<std::mutex> lock(mLock);
    return mIndication;
}

void RadioConfig::notifySimSlotsStatusChanged(int32_t cardState, const std::string& iccid) {
    if (auto ind = getIndication()) {
        ind->simSlotsStatusChanged(RadioIndicationType::UNSOLICITED,
                                   {buildSlotStatus(cardState, iccid)});
    }
}

ScopedAStatus RadioConfig::setResponseFunctions(
        const std::shared_ptr<config::IRadioConfigResponse>& response,
        const std::shared_ptr<config::IRadioConfigIndication>& indication) {
    std::lock_guard<std::mutex> lock(mLock);
    mResponse = response;
    mIndication = indication;
    return ScopedAStatus::ok();
}

ScopedAStatus RadioConfig::getHalDeviceCapabilities(int32_t serial) {
    if (auto resp = getResponse()) {
        resp->getHalDeviceCapabilitiesResponse(makeResp(serial), false);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioConfig::getNumOfLiveModems(int32_t serial) {
    if (auto resp = getResponse()) {
        resp->getNumOfLiveModemsResponse(makeResp(serial), 1);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioConfig::getPhoneCapability(int32_t serial) {
    if (auto resp = getResponse()) {
        config::PhoneCapability cap{};
        cap.maxActiveData = 1;
        cap.maxActiveInternetData = 1;
        cap.isInternetLingeringSupported = false;
        cap.logicalModemIds = {0};
        cap.maxActiveVoice = 1;
        resp->getPhoneCapabilityResponse(makeResp(serial), cap);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioConfig::getSimSlotsStatus(int32_t serial) {
    XmmRadioBridge::instance().submitVoid(
            kReqGetSimStatus, [this, serial](RadioError err, const void* data, size_t len) {
                int32_t cardState = sim::CardStatus::STATE_ABSENT;
                if (err == RadioError::NONE && data && len >= sizeof(RECON_RIL_CardStatus_v6)) {
                    const auto* src = static_cast<const RECON_RIL_CardStatus_v6*>(data);
                    cardState = src->card_state;
                }
                auto& bridge = XmmRadioBridge::instance();
                bridge.updateSimCardState(cardState);
                if (cardState == sim::CardStatus::STATE_PRESENT) {
                    bridge.ensureIccidLoaded([this, serial, cardState](const std::string& iccid) {
                        if (auto resp = getResponse()) {
                            resp->getSimSlotsStatusResponse(
                                    makeResp(serial), {buildSlotStatus(cardState, iccid)});
                        }
                    });
                    return;
                }
                if (auto resp = getResponse()) {
                    resp->getSimSlotsStatusResponse(
                            makeResp(serial), {buildSlotStatus(cardState, "")});
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioConfig::getSimultaneousCallingSupport(int32_t serial) {
    if (auto resp = getResponse()) {
        resp->getSimultaneousCallingSupportResponse(makeResp(serial), {});
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioConfig::getSimTypeInfo(int32_t serial) {
    if (auto resp = getResponse()) {
        config::SimTypeInfo info{};
        info.currentSimType = config::SimType::PHYSICAL;
        info.supportedSimTypes = static_cast<int32_t>(config::SimType::PHYSICAL);
        resp->getSimTypeInfoResponse(makeResp(serial), {info});
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioConfig::rebootModem(int32_t serial) {
    if (auto resp = getResponse()) {
        resp->rebootModemResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioConfig::setNumOfLiveModems(int32_t serial, int8_t numOfLiveModems) {
    if (auto resp = getResponse()) {
        auto err = (numOfLiveModems == 1) ? RadioError::NONE : RadioError::INVALID_ARGUMENTS;
        resp->setNumOfLiveModemsResponse(makeResp(serial, err));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioConfig::setPreferredDataModem(int32_t serial, int8_t modemId) {
    if (auto resp = getResponse()) {
        auto err = (modemId == 0) ? RadioError::NONE : RadioError::INVALID_ARGUMENTS;
        resp->setPreferredDataModemResponse(makeResp(serial, err));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioConfig::setSimSlotsMapping(
        int32_t serial, const std::vector<config::SlotPortMapping>& /*slotMap*/) {
    if (auto resp = getResponse()) {
        resp->setSimSlotsMappingResponse(makeResp(serial));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioConfig::setSimType(
        int32_t serial, const std::vector<config::SimType>& /*simTypes*/) {
    if (auto resp = getResponse()) {
        resp->setSimTypeResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

}  // namespace aidl::android::hardware::radio::xmm6262
