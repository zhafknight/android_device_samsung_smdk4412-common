#pragma once

#include <aidl/android/hardware/radio/config/BnRadioConfig.h>
#include <memory>
#include <mutex>
#include <string>

namespace aidl::android::hardware::radio::xmm6262 {

using ::ndk::ScopedAStatus;

class RadioConfig : public config::BnRadioConfig {
  public:
    ScopedAStatus getHalDeviceCapabilities(int32_t serial) override;
    ScopedAStatus getNumOfLiveModems(int32_t serial) override;
    ScopedAStatus getPhoneCapability(int32_t serial) override;
    ScopedAStatus getSimSlotsStatus(int32_t serial) override;
    ScopedAStatus getSimultaneousCallingSupport(int32_t serial) override;
    ScopedAStatus getSimTypeInfo(int32_t serial) override;
    ScopedAStatus rebootModem(int32_t serial) override;
    ScopedAStatus setNumOfLiveModems(int32_t serial, int8_t numOfLiveModems) override;
    ScopedAStatus setPreferredDataModem(int32_t serial, int8_t modemId) override;
    ScopedAStatus setResponseFunctions(
            const std::shared_ptr<config::IRadioConfigResponse>& response,
            const std::shared_ptr<config::IRadioConfigIndication>& indication) override;
    ScopedAStatus setSimSlotsMapping(
            int32_t serial, const std::vector<config::SlotPortMapping>& slotMap) override;
    ScopedAStatus setSimType(
            int32_t serial, const std::vector<config::SimType>& simTypes) override;

    void notifySimSlotsStatusChanged(int32_t cardState, const std::string& iccid);

  private:
    std::shared_ptr<config::IRadioConfigResponse> getResponse() const;
    std::shared_ptr<config::IRadioConfigIndication> getIndication() const;
    mutable std::mutex mLock;
    std::shared_ptr<config::IRadioConfigResponse> mResponse;
    std::shared_ptr<config::IRadioConfigIndication> mIndication;
};

}  // namespace aidl::android::hardware::radio::xmm6262
