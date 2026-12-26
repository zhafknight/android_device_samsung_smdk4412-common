#pragma once

#include <aidl/android/hardware/radio/sim/BnRadioSim.h>
#include <cstddef>
#include <memory>
#include <functional>
#include <mutex>
#include <vector>

namespace aidl::android::hardware::radio::xmm6262 {

using ::ndk::ScopedAStatus;

class RadioSim : public sim::BnRadioSim {
  public:
    ScopedAStatus areUiccApplicationsEnabled(int32_t serial) override;
    ScopedAStatus changeIccPin2ForApp(int32_t serial, const std::string& oldPin2,
                                      const std::string& newPin2, const std::string& aid) override;
    ScopedAStatus changeIccPinForApp(int32_t serial, const std::string& oldPin,
                                     const std::string& newPin, const std::string& aid) override;
    ScopedAStatus enableUiccApplications(int32_t serial, bool enable) override;
    ScopedAStatus getAllowedCarriers(int32_t serial) override;
    ScopedAStatus getCdmaSubscription(int32_t serial) override;
    ScopedAStatus getCdmaSubscriptionSource(int32_t serial) override;
    ScopedAStatus getFacilityLockForApp(int32_t serial, const std::string& facility,
                                        const std::string& password, int32_t serviceClass,
                                        const std::string& appId) override;
    ScopedAStatus getIccCardStatus(int32_t serial) override;
    ScopedAStatus getImsiForApp(int32_t serial, const std::string& aid) override;
    ScopedAStatus getSimPhonebookCapacity(int32_t serial) override;
    ScopedAStatus getSimPhonebookRecords(int32_t serial) override;
    ScopedAStatus iccCloseLogicalChannel(int32_t serial, int32_t channelId) override;
    ScopedAStatus iccCloseLogicalChannelWithSessionInfo(
            int32_t serial, const sim::SessionInfo& recordInfo) override;
    ScopedAStatus iccIoForApp(int32_t serial, const sim::IccIo& iccIo) override;
    ScopedAStatus iccOpenLogicalChannel(int32_t serial, const std::string& aid,
                                        int32_t p2) override;
    ScopedAStatus iccTransmitApduBasicChannel(int32_t serial,
                                              const sim::SimApdu& message) override;
    ScopedAStatus iccTransmitApduLogicalChannel(int32_t serial,
                                                const sim::SimApdu& message) override;
    ScopedAStatus reportStkServiceIsRunning(int32_t serial) override;
    ScopedAStatus requestIccSimAuthentication(int32_t serial, int32_t authContext,
                                              const std::string& authData,
                                              const std::string& aid) override;
    ScopedAStatus responseAcknowledgement() override;
    ScopedAStatus sendEnvelope(int32_t serial, const std::string& command) override;
    ScopedAStatus sendEnvelopeWithStatus(int32_t serial, const std::string& contents) override;
    ScopedAStatus sendTerminalResponseToSim(int32_t serial,
                                            const std::string& commandResponse) override;
    ScopedAStatus setAllowedCarriers(int32_t serial, const sim::CarrierRestrictions& carriers,
                                     sim::SimLockMultiSimPolicy multiSimPolicy) override;
    ScopedAStatus setCarrierInfoForImsiEncryption(
            int32_t serial, const sim::ImsiEncryptionInfo& imsiEncryptionInfo) override;
    ScopedAStatus setCdmaSubscriptionSource(int32_t serial,
                                            sim::CdmaSubscriptionSource cdmaSub) override;
    ScopedAStatus setFacilityLockForApp(int32_t serial, const std::string& facility, bool lockState,
                                        const std::string& passwd, int32_t serviceClass,
                                        const std::string& appId) override;
    ScopedAStatus setResponseFunctions(
            const std::shared_ptr<sim::IRadioSimResponse>& response,
            const std::shared_ptr<sim::IRadioSimIndication>& indication) override;
    ScopedAStatus setSimCardPower(int32_t serial, sim::CardPowerState powerUp) override;
    ScopedAStatus setUiccSubscription(int32_t serial, const sim::SelectUiccSub& uiccSub) override;
    ScopedAStatus supplyIccPin2ForApp(int32_t serial, const std::string& pin2,
                                      const std::string& aid) override;
    ScopedAStatus supplyIccPinForApp(int32_t serial, const std::string& pin,
                                     const std::string& aid) override;
    ScopedAStatus supplyIccPuk2ForApp(int32_t serial, const std::string& puk2,
                                      const std::string& pin2, const std::string& aid) override;
    ScopedAStatus supplyIccPukForApp(int32_t serial, const std::string& puk, const std::string& pin,
                                     const std::string& aid) override;
    ScopedAStatus supplySimDepersonalization(int32_t serial, sim::PersoSubstate persoType,
                                             const std::string& controlKey) override;
    ScopedAStatus updateSimPhonebookRecords(int32_t serial,
                                            const sim::PhonebookRecordInfo& recordInfo) override;

    void notifySimStatusChanged();
    void notifySimRefresh(const void* data, size_t len);
    void notifyStkProactiveCommand(const void* data, size_t len);
    void notifyStkSessionEnd();

  private:
    std::shared_ptr<sim::IRadioSimResponse> getResponse() const;
    std::shared_ptr<sim::IRadioSimIndication> getIndication() const;

    using ApduCallback =
            std::function<void(RadioError err, int sw1, int sw2, std::vector<uint8_t> data)>;
    using ChannelCallback =
            std::function<void(RadioError err, int channel, std::vector<uint8_t> selectResponse)>;

    void sendApdu(const std::vector<uint8_t>& apdu, ApduCallback done);
    void exchangeApdu(std::vector<uint8_t> apdu, ApduCallback done,
                      std::vector<uint8_t> received = {}, int rounds = 8);
    void openChannel(const std::vector<uint8_t>& aid, uint8_t p2, ChannelCallback done);
    void closeChannel(int channel, std::function<void(RadioError err)> done);
    std::string getAppId(int32_t appType) const;
    void loadAppIds();
    void readAppId(int channel, uint8_t record);
    void finishAppIds(int channel);
    void transmit(int channel, const sim::SimApdu& message,
                  std::function<void(RadioError err, const sim::IccIoResult& result)> done);

    mutable std::mutex mLock;
    std::shared_ptr<sim::IRadioSimResponse> mResponse;
    std::shared_ptr<sim::IRadioSimIndication> mIndication;
    bool mUiccAppsEnabled = true;
    bool mAppIdsLoading = false;
    std::vector<std::vector<uint8_t>> mAppIds;
};

}  // namespace aidl::android::hardware::radio::xmm6262
