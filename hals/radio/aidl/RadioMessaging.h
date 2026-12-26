#pragma once

#include <aidl/android/hardware/radio/messaging/BnRadioMessaging.h>
#include <cstddef>
#include <memory>
#include <mutex>

namespace aidl::android::hardware::radio::xmm6262 {

using ::ndk::ScopedAStatus;

class RadioMessaging : public messaging::BnRadioMessaging {
  public:
    void notifyNewSms(const void* data, size_t len);
    void notifyNewSmsStatusReport(const void* data, size_t len);

    ScopedAStatus acknowledgeIncomingGsmSmsWithPdu(int32_t serial, bool success,
                                                   const std::string& ackPdu) override;
    ScopedAStatus acknowledgeLastIncomingCdmaSms(int32_t serial,
                                                 const messaging::CdmaSmsAck& smsAck) override;
    ScopedAStatus acknowledgeLastIncomingGsmSms(
            int32_t serial, bool success, messaging::SmsAcknowledgeFailCause cause) override;
    ScopedAStatus deleteSmsOnRuim(int32_t serial, int32_t index) override;
    ScopedAStatus deleteSmsOnSim(int32_t serial, int32_t index) override;
    ScopedAStatus getCdmaBroadcastConfig(int32_t serial) override;
    ScopedAStatus getGsmBroadcastConfig(int32_t serial) override;
    ScopedAStatus getSmscAddress(int32_t serial) override;
    ScopedAStatus reportSmsMemoryStatus(int32_t serial, bool available) override;
    ScopedAStatus responseAcknowledgement() override;
    ScopedAStatus sendCdmaSms(int32_t serial,
                              const messaging::CdmaSmsMessage& sms) override;
    ScopedAStatus sendCdmaSmsExpectMore(int32_t serial,
                                        const messaging::CdmaSmsMessage& sms) override;
    ScopedAStatus sendImsSms(int32_t serial,
                             const messaging::ImsSmsMessage& message) override;
    ScopedAStatus sendSms(int32_t serial, const messaging::GsmSmsMessage& message) override;
    ScopedAStatus sendSmsExpectMore(int32_t serial,
                                    const messaging::GsmSmsMessage& message) override;
    ScopedAStatus setCdmaBroadcastActivation(int32_t serial, bool activate) override;
    ScopedAStatus setCdmaBroadcastConfig(
            int32_t serial,
            const std::vector<messaging::CdmaBroadcastSmsConfigInfo>& configInfo) override;
    ScopedAStatus setGsmBroadcastActivation(int32_t serial, bool activate) override;
    ScopedAStatus setGsmBroadcastConfig(
            int32_t serial,
            const std::vector<messaging::GsmBroadcastSmsConfigInfo>& configInfo) override;
    ScopedAStatus setResponseFunctions(
            const std::shared_ptr<messaging::IRadioMessagingResponse>& radioMessagingResponse,
            const std::shared_ptr<messaging::IRadioMessagingIndication>& radioMessagingIndication)
            override;
    ScopedAStatus setSmscAddress(int32_t serial, const std::string& smsc) override;
    ScopedAStatus writeSmsToRuim(int32_t serial,
                                 const messaging::CdmaSmsWriteArgs& cdmaSms) override;
    ScopedAStatus writeSmsToSim(int32_t serial,
                                const messaging::SmsWriteArgs& smsWriteArgs) override;

    void notifyBroadcastSms(const void* data, size_t len);

  private:
    std::shared_ptr<messaging::IRadioMessagingResponse> getResponse() const;
    std::shared_ptr<messaging::IRadioMessagingIndication> getIndication() const;

    mutable std::mutex mLock;
    std::shared_ptr<messaging::IRadioMessagingResponse> mResponse;
    std::shared_ptr<messaging::IRadioMessagingIndication> mIndication;
};

}  // namespace aidl::android::hardware::radio::xmm6262
