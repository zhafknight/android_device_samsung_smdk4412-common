#pragma once

#include <aidl/android/hardware/radio/modem/BnRadioModem.h>
#include <memory>
#include <mutex>

namespace aidl::android::hardware::radio::xmm6262 {

using ::ndk::ScopedAStatus;

class RadioModem : public modem::BnRadioModem {
  public:
    ScopedAStatus enableModem(int32_t serial, bool on) override;
    ScopedAStatus getBasebandVersion(int32_t serial) override;
    ScopedAStatus getDeviceIdentity(int32_t serial) override;
    ScopedAStatus getHardwareConfig(int32_t serial) override;
    ScopedAStatus getImei(int32_t serial) override;
    ScopedAStatus getModemActivityInfo(int32_t serial) override;
    ScopedAStatus getModemStackStatus(int32_t serial) override;
    ScopedAStatus getRadioCapability(int32_t serial) override;
    ScopedAStatus nvReadItem(int32_t serial, modem::NvItem itemId) override;
    ScopedAStatus nvResetConfig(int32_t serial, modem::ResetNvType type) override;
    ScopedAStatus nvWriteCdmaPrl(int32_t serial, const std::vector<uint8_t>& prl) override;
    ScopedAStatus nvWriteItem(int32_t serial, const modem::NvWriteItem& item) override;
    ScopedAStatus requestShutdown(int32_t serial) override;
    ScopedAStatus responseAcknowledgement() override;
    ScopedAStatus sendDeviceState(int32_t serial, modem::DeviceStateType stateType,
                                  bool state) override;
    ScopedAStatus setRadioCapability(int32_t serial, const modem::RadioCapability& rc) override;
    ScopedAStatus setRadioPower(int32_t serial, bool powerOn, bool forEmergencyCall,
                                bool preferredForEmergencyCall) override;
    ScopedAStatus setResponseFunctions(
            const std::shared_ptr<modem::IRadioModemResponse>& response,
            const std::shared_ptr<modem::IRadioModemIndication>& indication) override;

    void notifyRadioStateChanged(modem::RadioState state);

    void notifyModemReset();

  private:
    std::shared_ptr<modem::IRadioModemResponse> getResponse() const;
    std::shared_ptr<modem::IRadioModemIndication> getIndication() const;

    mutable std::mutex mLock;
    std::shared_ptr<modem::IRadioModemResponse> mResponse;
    std::shared_ptr<modem::IRadioModemIndication> mIndication;
    bool mModemEnabled = true;
};

}  // namespace aidl::android::hardware::radio::xmm6262
