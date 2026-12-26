#define LOG_TAG "radio-service.xmm6262"

#include "RadioVoice.h"
#include "XmmRadioBridge.h"
#include "ril_handlers.h"

#include <android-base/logging.h>
#include <cstring>

namespace aidl::android::hardware::radio::xmm6262 {

namespace {
constexpr int kReqGetCurrentCalls = 9;
constexpr int kReqDial = 10;
constexpr int kReqHangup = 12;
constexpr int kReqHangupWaitingOrBg = 13;
constexpr int kReqHangupFgResumeBg = 14;
constexpr int kReqSwitchWaitingHoldingActive = 15;
constexpr int kReqConference = 16;
constexpr int kReqUdub = 17;
constexpr int kReqLastCallFailCause = 18;
constexpr int kReqDtmf = 24;
constexpr int kReqSendUssd = 29;
constexpr int kReqCancelUssd = 30;
constexpr int kReqGetClir = 31;
constexpr int kReqSetClir = 32;
constexpr int kReqQueryCallForwardStatus = 33;
constexpr int kReqSetCallForward = 34;
constexpr int kReqQueryCallWaiting = 35;
constexpr int kReqSetCallWaiting = 36;
constexpr int kReqAnswer = 40;
constexpr int kReqDtmfStart = 49;
constexpr int kReqDtmfStop = 50;
constexpr int kReqSeparateConnection = 52;
constexpr int kReqSetMute = 53;
constexpr int kReqGetMute = 54;
constexpr int kReqQueryClip = 55;
constexpr int kReqStkHandleCallSetup = 71;
constexpr int kReqExplicitCallTransfer = 72;
constexpr int kReqSetTtyMode = 80;
constexpr int kReqQueryTtyMode = 81;
constexpr int kReqDialEmergency = 10016;

struct RilDialArgs {
    const char* address;
    int clir;
    void* uusInfo;
};

struct RilCallForwardArgs {
    int status;
    int reason;
    int serviceClass;
    int toa;
    const char* number;
    int timeSeconds;
};
}  // namespace

std::shared_ptr<voice::IRadioVoiceResponse> RadioVoice::getResponse() const {
    std::lock_guard<std::mutex> lock(mLock);
    return mResponse;
}

std::shared_ptr<voice::IRadioVoiceIndication> RadioVoice::getIndication() const {
    std::lock_guard<std::mutex> lock(mLock);
    return mIndication;
}

void RadioVoice::notifyStkAlpha(const void* data, size_t len) {
    if (!data || !len) return;
    if (auto ind = getIndication()) {
        ind->stkCallControlAlphaNotify(RadioIndicationType::UNSOLICITED,
                                       std::string(static_cast<const char*>(data), len));
    }
}

void RadioVoice::notifyUssd(const void* data, size_t len) {
    if (!data || len < 1) return;
    const auto* p = static_cast<const uint8_t*>(data);
    if (auto ind = getIndication()) {
        ind->onUssd(RadioIndicationType::UNSOLICITED, static_cast<voice::UssdModeType>(p[0]),
                    std::string(reinterpret_cast<const char*>(p + 1), len - 1));
    }
}

void RadioVoice::notifyCallStateChanged() {
    if (auto ind = getIndication()) {
        ind->callStateChanged(RadioIndicationType::UNSOLICITED);
    }
}

void RadioVoice::notifyCallRing() {
    if (auto ind = getIndication()) {
        ind->callRing(RadioIndicationType::UNSOLICITED, true, {});
    }
}

void RadioVoice::notifyRingbackTone(const void* data, size_t len) {
    if (auto ind = getIndication(); ind && data && len >= sizeof(int)) {
        ind->indicateRingbackTone(RadioIndicationType::UNSOLICITED,
                                  *static_cast<const int*>(data) != 0);
    }
}

ScopedAStatus RadioVoice::setResponseFunctions(
        const std::shared_ptr<voice::IRadioVoiceResponse>& response,
        const std::shared_ptr<voice::IRadioVoiceIndication>& indication) {
    std::lock_guard<std::mutex> lock(mLock);
    mResponse = response;
    mIndication = indication;
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::responseAcknowledgement() {
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::getCurrentCalls(int32_t serial) {
    XmmRadioBridge::instance().submitVoid(
            kReqGetCurrentCalls, [this, serial](RadioError err, const void* data, size_t len) {
                std::vector<voice::Call> calls;
                if (err == RadioError::NONE && data && len >= sizeof(recon_ril_call*)) {
                    size_t count = len / sizeof(recon_ril_call*);
                    auto* list = static_cast<const recon_ril_call* const*>(data);
                    calls.reserve(count);
                    for (size_t i = 0; i < count; ++i) {
                        if (!list[i]) continue;
                        const auto& c = *list[i];
                        voice::Call out{};
                        out.state = c.state;
                        out.index = c.index;
                        out.toa = c.toa;
                        out.isMpty = (c.is_mpty != 0);
                        out.isMT = (c.is_mt != 0);
                        out.als = static_cast<int8_t>(c.als);
                        out.isVoice = (c.is_voice != 0);
                        out.isVoicePrivacy = (c.is_voice_privacy != 0);
                        if (c.number) out.number = c.number;
                        out.numberPresentation = c.number_presentation;
                        if (c.name) out.name = c.name;
                        out.namePresentation = c.name_presentation;
                        calls.push_back(std::move(out));
                    }
                }
                if (auto resp = getResponse()) {
                    resp->getCurrentCallsResponse(makeResp(serial, err), calls);
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::dial(int32_t serial, const voice::Dial& dialInfo) {
    RilDialArgs args{
        .address = dialInfo.address.c_str(),
        .clir = dialInfo.clir,
        .uusInfo = nullptr,
    };
    XmmRadioBridge::instance().submit(
            kReqDial, &args, sizeof(args),
            [this, serial](RadioError err, const void*, size_t) {
                if (auto resp = getResponse()) resp->dialResponse(makeResp(serial, err));
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::emergencyDial(int32_t serial, const voice::Dial& dialInfo,
                                        int32_t /*categories*/,
                                        const std::vector<std::string>& /*urns*/,
                                        voice::EmergencyCallRouting /*routing*/,
                                        bool /*hasKnownUserIntentEmergency*/, bool /*isTesting*/) {
    RilDialArgs args{
        .address = dialInfo.address.c_str(),
        .clir = dialInfo.clir,
        .uusInfo = nullptr,
    };
    XmmRadioBridge::instance().submit(
            kReqDialEmergency, &args, sizeof(args),
            [this, serial](RadioError err, const void*, size_t) {
                if (auto resp = getResponse()) resp->emergencyDialResponse(makeResp(serial, err));
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::acceptCall(int32_t serial) {
    XmmRadioBridge::instance().submitVoid(
            kReqAnswer, [this, serial](RadioError err, const void*, size_t) {
                if (auto resp = getResponse()) resp->acceptCallResponse(makeResp(serial, err));
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::hangup(int32_t serial, int32_t gsmIndex) {
    XmmRadioBridge::instance().submit(
            kReqHangup, &gsmIndex, sizeof(gsmIndex),
            [this, serial](RadioError err, const void*, size_t) {
                if (auto resp = getResponse()) resp->hangupConnectionResponse(makeResp(serial, err));
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::hangupWaitingOrBackground(int32_t serial) {
    XmmRadioBridge::instance().submitVoid(
            kReqHangupWaitingOrBg, [this, serial](RadioError err, const void*, size_t) {
                if (auto resp = getResponse()) {
                    resp->hangupWaitingOrBackgroundResponse(makeResp(serial, err));
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::hangupForegroundResumeBackground(int32_t serial) {
    XmmRadioBridge::instance().submitVoid(
            kReqHangupFgResumeBg, [this, serial](RadioError err, const void*, size_t) {
                if (auto resp = getResponse()) {
                    resp->hangupForegroundResumeBackgroundResponse(makeResp(serial, err));
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::switchWaitingOrHoldingAndActive(int32_t serial) {
    XmmRadioBridge::instance().submitVoid(
            kReqSwitchWaitingHoldingActive, [this, serial](RadioError err, const void*, size_t) {
                if (auto resp = getResponse()) {
                    resp->switchWaitingOrHoldingAndActiveResponse(makeResp(serial, err));
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::conference(int32_t serial) {
    XmmRadioBridge::instance().submitVoid(
            kReqConference, [this, serial](RadioError err, const void*, size_t) {
                if (auto resp = getResponse()) resp->conferenceResponse(makeResp(serial, err));
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::rejectCall(int32_t serial) {
    XmmRadioBridge::instance().submitVoid(
            kReqUdub, [this, serial](RadioError err, const void*, size_t) {
                if (auto resp = getResponse()) resp->rejectCallResponse(makeResp(serial, err));
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::getLastCallFailCause(int32_t serial) {
    XmmRadioBridge::instance().submitVoid(
            kReqLastCallFailCause, [this, serial](RadioError err, const void* data, size_t len) {
                voice::LastCallFailCauseInfo info{};
                info.causeCode = voice::LastCallFailCause::NORMAL;
                if (err == RadioError::NONE && data && len >= sizeof(int)) {
                    info.causeCode =
                            static_cast<voice::LastCallFailCause>(*static_cast<const int*>(data));
                }
                if (auto resp = getResponse()) {
                    resp->getLastCallFailCauseResponse(makeResp(serial, err), info);
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::separateConnection(int32_t serial, int32_t gsmIndex) {
    XmmRadioBridge::instance().submit(
            kReqSeparateConnection, &gsmIndex, sizeof(gsmIndex),
            [this, serial](RadioError err, const void*, size_t) {
                if (auto resp = getResponse()) resp->separateConnectionResponse(makeResp(serial, err));
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::explicitCallTransfer(int32_t serial) {
    XmmRadioBridge::instance().submitVoid(
            kReqExplicitCallTransfer, [this, serial](RadioError err, const void*, size_t) {
                if (auto resp = getResponse()) {
                    resp->explicitCallTransferResponse(makeResp(serial, err));
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::sendDtmf(int32_t serial, const std::string& s) {
    char c = s.empty() ? 0 : s[0];
    XmmRadioBridge::instance().submit(
            kReqDtmf, &c, 1, [this, serial](RadioError err, const void*, size_t) {
                if (auto resp = getResponse()) resp->sendDtmfResponse(makeResp(serial, err));
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::startDtmf(int32_t serial, const std::string& s) {
    char c = s.empty() ? 0 : s[0];
    XmmRadioBridge::instance().submit(
            kReqDtmfStart, &c, 1, [this, serial](RadioError err, const void*, size_t) {
                if (auto resp = getResponse()) resp->startDtmfResponse(makeResp(serial, err));
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::stopDtmf(int32_t serial) {
    XmmRadioBridge::instance().submitVoid(
            kReqDtmfStop, [this, serial](RadioError err, const void*, size_t) {
                if (auto resp = getResponse()) resp->stopDtmfResponse(makeResp(serial, err));
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::sendUssd(int32_t serial, const std::string& ussd) {
    XmmRadioBridge::instance().submit(
            kReqSendUssd, ussd.c_str(), ussd.size() + 1,
            [this, serial](RadioError err, const void*, size_t) {
                if (auto resp = getResponse()) resp->sendUssdResponse(makeResp(serial, err));
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::cancelPendingUssd(int32_t serial) {
    XmmRadioBridge::instance().submitVoid(
            kReqCancelUssd, [this, serial](RadioError err, const void*, size_t) {
                if (auto resp = getResponse()) resp->cancelPendingUssdResponse(makeResp(serial, err));
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::getClir(int32_t serial) {
    XmmRadioBridge::instance().submitVoid(
            kReqGetClir, [this, serial](RadioError err, const void* data, size_t len) {
                int n = 0, m = 0;
                if (err == RadioError::NONE && data && len >= 2 * sizeof(int)) {
                    const int* v = static_cast<const int*>(data);
                    n = v[0];
                    m = v[1];
                }
                if (auto resp = getResponse()) resp->getClirResponse(makeResp(serial, err), n, m);
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::setClir(int32_t serial, int32_t status) {
    XmmRadioBridge::instance().submit(
            kReqSetClir, &status, sizeof(status),
            [this, serial](RadioError err, const void*, size_t) {
                if (auto resp = getResponse()) resp->setClirResponse(makeResp(serial, err));
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::getCallForwardStatus(int32_t serial,
                                               const voice::CallForwardInfo& callInfo) {
    RilCallForwardArgs args{
        .status = callInfo.status,
        .reason = callInfo.reason,
        .serviceClass = callInfo.serviceClass,
        .toa = callInfo.toa,
        .number = callInfo.number.empty() ? nullptr : callInfo.number.c_str(),
        .timeSeconds = callInfo.timeSeconds,
    };
    XmmRadioBridge::instance().submit(
            kReqQueryCallForwardStatus, &args, sizeof(args),
            [this, serial](RadioError err, const void* data, size_t len) {
                std::vector<voice::CallForwardInfo> out;
                if (err == RadioError::NONE && data && len >= sizeof(RilCallForwardArgs*)) {
                    size_t count = len / sizeof(RilCallForwardArgs*);
                    auto* list = static_cast<const RilCallForwardArgs* const*>(data);
                    out.reserve(count);
                    for (size_t i = 0; i < count; ++i) {
                        if (!list[i]) continue;
                        voice::CallForwardInfo cf{};
                        cf.status = list[i]->status;
                        cf.reason = list[i]->reason;
                        cf.serviceClass = list[i]->serviceClass;
                        cf.toa = list[i]->toa;
                        if (list[i]->number) cf.number = list[i]->number;
                        cf.timeSeconds = list[i]->timeSeconds;
                        out.push_back(std::move(cf));
                    }
                }
                if (auto resp = getResponse()) {
                    resp->getCallForwardStatusResponse(makeResp(serial, err), out);
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::setCallForward(int32_t serial, const voice::CallForwardInfo& callInfo) {
    RilCallForwardArgs args{
        .status = callInfo.status,
        .reason = callInfo.reason,
        .serviceClass = callInfo.serviceClass,
        .toa = callInfo.toa,
        .number = callInfo.number.empty() ? nullptr : callInfo.number.c_str(),
        .timeSeconds = callInfo.timeSeconds,
    };
    XmmRadioBridge::instance().submit(
            kReqSetCallForward, &args, sizeof(args),
            [this, serial](RadioError err, const void*, size_t) {
                if (auto resp = getResponse()) resp->setCallForwardResponse(makeResp(serial, err));
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::getCallWaiting(int32_t serial, int32_t serviceClass) {
    XmmRadioBridge::instance().submit(
            kReqQueryCallWaiting, &serviceClass, sizeof(serviceClass),
            [this, serial](RadioError err, const void* data, size_t len) {
                bool enable = false;
                int sc = 0;
                if (err == RadioError::NONE && data && len >= 2 * sizeof(int)) {
                    const int* v = static_cast<const int*>(data);
                    enable = (v[0] != 0);
                    sc = v[1];
                }
                if (auto resp = getResponse()) {
                    resp->getCallWaitingResponse(makeResp(serial, err), enable, sc);
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::setCallWaiting(int32_t serial, bool enable, int32_t serviceClass) {
    int args[2] = {enable ? 1 : 0, serviceClass};
    XmmRadioBridge::instance().submit(
            kReqSetCallWaiting, args, sizeof(args),
            [this, serial](RadioError err, const void*, size_t) {
                if (auto resp = getResponse()) resp->setCallWaitingResponse(makeResp(serial, err));
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::getClip(int32_t serial) {
    XmmRadioBridge::instance().submitVoid(
            kReqQueryClip, [this, serial](RadioError err, const void* data, size_t len) {
                auto status = voice::ClipStatus::UNKNOWN;
                if (err == RadioError::NONE && data && len >= sizeof(int)) {
                    status = static_cast<voice::ClipStatus>(*static_cast<const int*>(data));
                }
                if (auto resp = getResponse()) {
                    resp->getClipResponse(makeResp(serial, err), status);
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::setMute(int32_t serial, bool enable) {
    int m = enable ? 1 : 0;
    XmmRadioBridge::instance().submit(
            kReqSetMute, &m, sizeof(m), [this, serial](RadioError err, const void*, size_t) {
                if (auto resp = getResponse()) resp->setMuteResponse(makeResp(serial, err));
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::getMute(int32_t serial) {
    XmmRadioBridge::instance().submitVoid(
            kReqGetMute, [this, serial](RadioError err, const void* data, size_t len) {
                bool muted = (err == RadioError::NONE && data && len >= sizeof(int))
                                     ? (*static_cast<const int*>(data) != 0)
                                     : false;
                if (auto resp = getResponse()) resp->getMuteResponse(makeResp(serial, err), muted);
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::getTtyMode(int32_t serial) {
    XmmRadioBridge::instance().submitVoid(
            kReqQueryTtyMode, [this, serial](RadioError err, const void* data, size_t len) {
                auto mode = voice::TtyMode::OFF;
                if (err == RadioError::NONE && data && len >= sizeof(int)) {
                    mode = static_cast<voice::TtyMode>(*static_cast<const int*>(data));
                }
                if (auto resp = getResponse()) {
                    resp->getTtyModeResponse(makeResp(serial, err), mode);
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::setTtyMode(int32_t serial, voice::TtyMode mode) {
    int m = static_cast<int>(mode);
    XmmRadioBridge::instance().submit(
            kReqSetTtyMode, &m, sizeof(m), [this, serial](RadioError err, const void*, size_t) {
                if (auto resp = getResponse()) resp->setTtyModeResponse(makeResp(serial, err));
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::handleStkCallSetupRequestFromSim(int32_t serial, bool accept) {
    int a = accept ? 1 : 0;
    XmmRadioBridge::instance().submit(
            kReqStkHandleCallSetup, &a, sizeof(a),
            [this, serial](RadioError err, const void*, size_t) {
                if (auto resp = getResponse()) {
                    resp->handleStkCallSetupRequestFromSimResponse(makeResp(serial, err));
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::exitEmergencyCallbackMode(int32_t serial) {
    if (auto resp = getResponse()) {
        resp->exitEmergencyCallbackModeResponse(
                makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::getPreferredVoicePrivacy(int32_t serial) {
    if (auto resp = getResponse()) {
        resp->getPreferredVoicePrivacyResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED),
                                               false);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::setPreferredVoicePrivacy(int32_t serial, bool) {
    if (auto resp = getResponse()) {
        resp->setPreferredVoicePrivacyResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::isVoNrEnabled(int32_t serial) {
    if (auto resp = getResponse()) {
        resp->isVoNrEnabledResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), false);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::setVoNrEnabled(int32_t serial, bool) {
    if (auto resp = getResponse()) {
        resp->setVoNrEnabledResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::sendBurstDtmf(int32_t serial, const std::string&, int32_t, int32_t) {
    if (auto resp = getResponse()) {
        resp->sendBurstDtmfResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioVoice::sendCdmaFeatureCode(int32_t serial, const std::string&) {
    if (auto resp = getResponse()) {
        resp->sendCdmaFeatureCodeResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

}  // namespace aidl::android::hardware::radio::xmm6262
