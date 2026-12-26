#pragma once

#include <aidl/android/hardware/radio/voice/BnRadioVoice.h>
#include <cstddef>
#include <memory>
#include <mutex>

namespace aidl::android::hardware::radio::xmm6262 {

using ::ndk::ScopedAStatus;

class RadioVoice : public voice::BnRadioVoice {
  public:
    ScopedAStatus acceptCall(int32_t serial) override;
    ScopedAStatus cancelPendingUssd(int32_t serial) override;
    ScopedAStatus conference(int32_t serial) override;
    ScopedAStatus dial(int32_t serial, const voice::Dial& dialInfo) override;
    ScopedAStatus emergencyDial(int32_t serial, const voice::Dial& dialInfo, int32_t categories,
                                const std::vector<std::string>& urns,
                                voice::EmergencyCallRouting routing,
                                bool hasKnownUserIntentEmergency, bool isTesting) override;
    ScopedAStatus exitEmergencyCallbackMode(int32_t serial) override;
    ScopedAStatus explicitCallTransfer(int32_t serial) override;
    ScopedAStatus getCallForwardStatus(int32_t serial,
                                       const voice::CallForwardInfo& callInfo) override;
    ScopedAStatus getCallWaiting(int32_t serial, int32_t serviceClass) override;
    ScopedAStatus getClip(int32_t serial) override;
    ScopedAStatus getClir(int32_t serial) override;
    ScopedAStatus getCurrentCalls(int32_t serial) override;
    ScopedAStatus getLastCallFailCause(int32_t serial) override;
    ScopedAStatus getMute(int32_t serial) override;
    ScopedAStatus getPreferredVoicePrivacy(int32_t serial) override;
    ScopedAStatus getTtyMode(int32_t serial) override;
    ScopedAStatus handleStkCallSetupRequestFromSim(int32_t serial, bool accept) override;
    ScopedAStatus hangup(int32_t serial, int32_t gsmIndex) override;
    ScopedAStatus hangupForegroundResumeBackground(int32_t serial) override;
    ScopedAStatus hangupWaitingOrBackground(int32_t serial) override;
    ScopedAStatus isVoNrEnabled(int32_t serial) override;
    ScopedAStatus rejectCall(int32_t serial) override;
    ScopedAStatus responseAcknowledgement() override;
    ScopedAStatus sendBurstDtmf(int32_t serial, const std::string& dtmf, int32_t on,
                                int32_t off) override;
    ScopedAStatus sendCdmaFeatureCode(int32_t serial, const std::string& fcode) override;
    ScopedAStatus sendDtmf(int32_t serial, const std::string& s) override;
    ScopedAStatus sendUssd(int32_t serial, const std::string& ussd) override;
    ScopedAStatus separateConnection(int32_t serial, int32_t gsmIndex) override;
    ScopedAStatus setCallForward(int32_t serial, const voice::CallForwardInfo& callInfo) override;
    ScopedAStatus setCallWaiting(int32_t serial, bool enable, int32_t serviceClass) override;
    ScopedAStatus setClir(int32_t serial, int32_t status) override;
    ScopedAStatus setMute(int32_t serial, bool enable) override;
    ScopedAStatus setPreferredVoicePrivacy(int32_t serial, bool enable) override;
    ScopedAStatus setResponseFunctions(
            const std::shared_ptr<voice::IRadioVoiceResponse>& response,
            const std::shared_ptr<voice::IRadioVoiceIndication>& indication) override;
    ScopedAStatus setTtyMode(int32_t serial, voice::TtyMode mode) override;
    ScopedAStatus setVoNrEnabled(int32_t serial, bool enable) override;
    ScopedAStatus startDtmf(int32_t serial, const std::string& s) override;
    ScopedAStatus stopDtmf(int32_t serial) override;
    ScopedAStatus switchWaitingOrHoldingAndActive(int32_t serial) override;

    void notifyCallStateChanged();
    void notifyCallRing();
    void notifyRingbackTone(const void* data, size_t len);

    void notifyUssd(const void* data, size_t len);

    void notifyStkAlpha(const void* data, size_t len);

  private:
    std::shared_ptr<voice::IRadioVoiceResponse> getResponse() const;
    std::shared_ptr<voice::IRadioVoiceIndication> getIndication() const;

    mutable std::mutex mLock;
    std::shared_ptr<voice::IRadioVoiceResponse> mResponse;
    std::shared_ptr<voice::IRadioVoiceIndication> mIndication;
};

}  // namespace aidl::android::hardware::radio::xmm6262
