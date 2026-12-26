#define LOG_TAG "radio-service.xmm6262"

#include "XmmRadioBridge.h"
#include "RadioConfig.h"
#include "RadioData.h"
#include "RadioMessaging.h"
#include "RadioModem.h"
#include "RadioNetwork.h"
#include "RadioSim.h"
#include "RadioVoice.h"

#include <aidl/android/hardware/radio/sim/CardStatus.h>

#include "legacy_ril_abi.h"
#include "ril_multiclient.h"
#include "ril_request.h"
#include "ril_transport.h"

#include <android-base/logging.h>
#include <pthread.h>
#include <sys/time.h>
#include <unistd.h>
#include <cstdlib>
#include <cstring>
#include <thread>

namespace aidl::android::hardware::radio::xmm6262 {

namespace {

struct PendingReq {
    ResponseCallback cb;
};

constexpr int kReqSimIoInternal = 28;

struct InternalSimIoArgs {
    int command;
    int fileid;
    const char* path;
    int p1;
    int p2;
    int p3;
    const char* data;
    const char* pin2;
    const char* aidPtr;
};

struct InternalSimIoResponse {
    int sw1;
    int sw2;
    char* response;
};

int hexNibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

std::string decodeIccidHex(const std::string& hex) {
    std::string out;
    out.reserve(hex.size());
    for (size_t i = 0; i + 1 < hex.size(); i += 2) {
        int hi = hexNibble(hex[i]);
        int lo = hexNibble(hex[i + 1]);
        if (hi < 0 || lo < 0) break;
        if (lo > 9) break;
        out.push_back(static_cast<char>('0' + lo));
        if (hi > 9) break;
        out.push_back(static_cast<char>('0' + hi));
    }
    return out;
}

void onRequestCompleteC(RIL_Token token, int err, void* response, size_t len) {
    XmmRadioBridge::instance().handleRequestComplete(token, err, response, len);
}

void onUnsolicitedResponseC(int response, const void* data, size_t len) {
    XmmRadioBridge::instance().handleUnsolicited(response, data, len);
}

void requestTimedCallbackC(RIL_TimedCallback cb, void* param, const struct timeval* relative) {
    if (!cb) return;
    int64_t delayUs = 0;
    if (relative) {
        delayUs = static_cast<int64_t>(relative->tv_sec) * 1000000LL +
                  static_cast<int64_t>(relative->tv_usec);
    }
    std::thread([cb, param, delayUs]() {
        if (delayUs > 0) {
            usleep(static_cast<useconds_t>(delayUs));
        }
        cb(param);
    }).detach();
}

void onRequestAckC(RIL_Token /*token*/) {}

const RIL_Env kRilEnv = {
    .OnRequestComplete = onRequestCompleteC,
    .OnUnsolicitedResponse = onUnsolicitedResponseC,
    .RequestTimedCallback = requestTimedCallbackC,
    .OnRequestAck = onRequestAckC,
};

void modemStartupWorker() {
    const char* skipBoot = getenv("RIL_RECON_SKIP_BOOT");
    if ((!skipBoot || strcmp(skipBoot, "1") != 0) && ril_transport_boot_modem() < 0) {
        LOG(ERROR) << "XMM6262 modem boot wait failed; radio unavailable";
        ril_request_set_radio_state(RECON_RIL_RADIO_UNAVAILABLE);
    }
    if (ril_multiclient_start("Multiclient") < 0) {
        LOG(WARNING) << "Multiclient server not started";
    }
    LOG(INFO) << "Starting XMM6262 IPC/RFS transport reader";
    if (ril_transport_start() < 0) {
        LOG(ERROR) << "XMM6262 transport start failed";
        ril_request_set_radio_state(RECON_RIL_RADIO_UNAVAILABLE);
    }
}

}  // namespace

RadioError rilErrToRadioError(int rilErr) {
    switch (rilErr) {
        case RECON_RIL_E_SUCCESS:
            return RadioError::NONE;
        case RECON_RIL_E_RADIO_NOT_AVAILABLE:
            return RadioError::RADIO_NOT_AVAILABLE;
        case RECON_RIL_E_GENERIC_FAILURE:
            return RadioError::GENERIC_FAILURE;
        case RECON_RIL_E_PASSWORD_INCORRECT:
            return RadioError::PASSWORD_INCORRECT;
        case RECON_RIL_E_SIM_PIN2:
            return RadioError::SIM_PIN2;
        case RECON_RIL_E_SIM_PUK2:
            return RadioError::SIM_PUK2;
        case RECON_RIL_E_REQUEST_NOT_SUPPORTED:
            return RadioError::REQUEST_NOT_SUPPORTED;
        case RECON_RIL_E_CANCELLED:
            return RadioError::CANCELLED;
        case RECON_RIL_E_OP_NOT_ALLOWED_DURING_VOICE_CALL:
            return RadioError::OP_NOT_ALLOWED_DURING_VOICE_CALL;
        case RECON_RIL_E_OP_NOT_ALLOWED_BEFORE_REG_TO_NW:
            return RadioError::OP_NOT_ALLOWED_BEFORE_REG_TO_NW;
        case RECON_RIL_E_SMS_SEND_FAIL_RETRY:
            return RadioError::SMS_SEND_FAIL_RETRY;
        case RECON_RIL_E_SIM_ABSENT:
            return RadioError::SIM_ABSENT;
        case RECON_RIL_E_INVALID_ARGUMENTS:
            return RadioError::INVALID_ARGUMENTS;
        default:
            return static_cast<RadioError>(rilErr);
    }
}

modem::RadioState rilStateToRadioState(int rilState) {
    switch (rilState) {
        case RECON_RIL_RADIO_OFF:
            return modem::RadioState::OFF;
        case RECON_RIL_RADIO_UNAVAILABLE:
            return modem::RadioState::UNAVAILABLE;
        default:
            return modem::RadioState::ON;
    }
}

XmmRadioBridge& XmmRadioBridge::instance() {
    static XmmRadioBridge sInstance;
    return sInstance;
}

bool XmmRadioBridge::start() {
    std::lock_guard<std::mutex> lock(mLock);
    if (mStarted) return true;
    if (ril_request_engine_init(&kRilEnv) != 0) {
        LOG(ERROR) << "ril_request_engine_init failed";
        return false;
    }
    mStarted = true;
    std::thread(modemStartupWorker).detach();
    return true;
}

void XmmRadioBridge::submit(int request, const void* data, size_t len, ResponseCallback cb) {
    auto* pending = new PendingReq{std::move(cb)};
    ril_request_submit(request, data, len, static_cast<RIL_Token>(pending));
}

modem::RadioState XmmRadioBridge::getRadioState() const {
    return rilStateToRadioState(ril_request_radio_state());
}

void XmmRadioBridge::setConfig(std::weak_ptr<RadioConfig> config) {
    std::lock_guard<std::mutex> lock(mLock);
    mConfig = std::move(config);
}
void XmmRadioBridge::setModem(std::weak_ptr<RadioModem> modem) {
    std::lock_guard<std::mutex> lock(mLock);
    mModem = std::move(modem);
}
void XmmRadioBridge::setSim(std::weak_ptr<RadioSim> sim) {
    std::lock_guard<std::mutex> lock(mLock);
    mSim = std::move(sim);
}
void XmmRadioBridge::setNetwork(std::weak_ptr<RadioNetwork> network) {
    std::lock_guard<std::mutex> lock(mLock);
    mNetwork = std::move(network);
}
void XmmRadioBridge::setVoice(std::weak_ptr<RadioVoice> voice) {
    std::lock_guard<std::mutex> lock(mLock);
    mVoice = std::move(voice);
}
void XmmRadioBridge::setData(std::weak_ptr<RadioData> data) {
    std::lock_guard<std::mutex> lock(mLock);
    mData = std::move(data);
}
void XmmRadioBridge::setMessaging(std::weak_ptr<RadioMessaging> messaging) {
    std::lock_guard<std::mutex> lock(mLock);
    mMessaging = std::move(messaging);
}

std::string XmmRadioBridge::getCachedIccid() const {
    std::lock_guard<std::mutex> lock(mLock);
    return mCachedIccid;
}

void XmmRadioBridge::updateSimCardState(int32_t cardState) {
    std::shared_ptr<RadioConfig> config;
    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(mLock);
        if (mCachedCardState != cardState) {
            mCachedCardState = cardState;
            changed = true;
        }
        if (cardState != sim::CardStatus::STATE_PRESENT && !mCachedIccid.empty()) {
            mCachedIccid.clear();
            changed = true;
        }
        if (changed && cardState != sim::CardStatus::STATE_PRESENT) {
            config = mConfig.lock();
        }
    }
    if (config) {
        config->notifySimSlotsStatusChanged(cardState, "");
    }
}

void XmmRadioBridge::updateIccidFromHex(const std::string& hexPayload) {
    std::string decoded = decodeIccidHex(hexPayload);
    if (decoded.empty()) return;
    std::shared_ptr<RadioConfig> config;
    int32_t cardState = sim::CardStatus::STATE_PRESENT;
    {
        std::lock_guard<std::mutex> lock(mLock);
        if (mCachedIccid == decoded) return;
        mCachedIccid = decoded;
        cardState = mCachedCardState ? mCachedCardState : sim::CardStatus::STATE_PRESENT;
        config = mConfig.lock();
    }
    if (config) {
        config->notifySimSlotsStatusChanged(cardState, decoded);
    }
}

void XmmRadioBridge::ensureIccidLoaded(std::function<void(const std::string& iccid)> done) {
    std::string cached;
    {
        std::lock_guard<std::mutex> lock(mLock);
        if (!mCachedIccid.empty()) {
            cached = mCachedIccid;
        } else {
            mIccidWaiters.push_back(std::move(done));
            if (mIccidLoading) return;
            mIccidLoading = true;
        }
    }
    if (!cached.empty()) {
        done(cached);
        return;
    }

    InternalSimIoArgs args{
        .command = 0xB0,
        .fileid = 0x2FE2,
        .path = "3F00",
        .p1 = 0,
        .p2 = 0,
        .p3 = 10,
        .data = nullptr,
        .pin2 = nullptr,
        .aidPtr = nullptr,
    };
    submit(kReqSimIoInternal, &args, sizeof(args),
           [this](RadioError err, const void* data, size_t len) {
               std::string iccid;
               if (err == RadioError::NONE && data && len >= sizeof(InternalSimIoResponse)) {
                   const auto* res = static_cast<const InternalSimIoResponse*>(data);
                   if (res->sw1 == 0x90 && res->sw2 == 0x00 && res->response) {
                       iccid = decodeIccidHex(res->response);
                   }
               }
               std::vector<std::function<void(const std::string&)>> waiters;
               std::shared_ptr<RadioConfig> config;
               int32_t cardState = sim::CardStatus::STATE_PRESENT;
               bool notifyConfig = false;
               {
                   std::lock_guard<std::mutex> lock(mLock);
                   mIccidLoading = false;
                   if (!iccid.empty() && mCachedIccid != iccid) {
                       mCachedIccid = iccid;
                       cardState = mCachedCardState ? mCachedCardState
                                                    : sim::CardStatus::STATE_PRESENT;
                       config = mConfig.lock();
                       notifyConfig = true;
                   } else if (iccid.empty()) {
                       iccid = mCachedIccid;
                   }
                   waiters.swap(mIccidWaiters);
               }
               for (auto& cb : waiters) {
                   if (cb) cb(iccid);
               }
               if (notifyConfig && config) {
                   config->notifySimSlotsStatusChanged(cardState, iccid);
               }
           });
}

void XmmRadioBridge::handleRequestComplete(void* token, int err, void* response, size_t len) {
    std::unique_ptr<PendingReq> req(static_cast<PendingReq*>(token));
    if (req && req->cb) {
        req->cb(rilErrToRadioError(err), response, len);
    }
}

void XmmRadioBridge::handleUnsolicited(int unsolId, const void* data, size_t len) {
    std::shared_ptr<RadioModem> modem;
    std::shared_ptr<RadioSim> sim;
    std::shared_ptr<RadioNetwork> network;
    std::shared_ptr<RadioVoice> voice;
    std::shared_ptr<RadioData> dataSvc;
    std::shared_ptr<RadioMessaging> messaging;
    {
        std::lock_guard<std::mutex> lock(mLock);
        modem = mModem.lock();
        sim = mSim.lock();
        network = mNetwork.lock();
        voice = mVoice.lock();
        dataSvc = mData.lock();
        messaging = mMessaging.lock();
    }

    switch (unsolId) {
        case RECON_RIL_UNSOL_MODEM_RESET:
            ril_multiclient_notify_wb_amr(0);
            if (modem) modem->notifyModemReset();
            break;
        case RECON_RIL_UNSOL_RESPONSE_NEW_BROADCAST_SMS:
            if (messaging) messaging->notifyBroadcastSms(data, len);
            break;
        case RECON_RIL_UNSOL_STK_CALL_CONTROL_RESULT:
            if (voice) voice->notifyStkAlpha(data, len);
            break;
        case RECON_RIL_UNSOL_ON_USSD:
            if (voice) voice->notifyUssd(data, len);
            break;
        case RECON_RIL_UNSOL_RESPONSE_RADIO_STATE_CHANGED:
            if (modem) modem->notifyRadioStateChanged(getRadioState());
            break;
        case RECON_RIL_UNSOL_RESPONSE_SIM_STATUS_CHANGED:
            if (sim) sim->notifySimStatusChanged();
            break;
        case RECON_RIL_UNSOL_SIM_REFRESH:
            if (sim) sim->notifySimRefresh(data, len);
            break;
        case RECON_RIL_UNSOL_STK_PROACTIVE_COMMAND:
            if (sim) sim->notifyStkProactiveCommand(data, len);
            break;
        case RECON_RIL_UNSOL_STK_SESSION_END:
            if (sim) sim->notifyStkSessionEnd();
            break;
        case RECON_RIL_UNSOL_RESPONSE_VOICE_NETWORK_STATE_CHANGED:
            if (network) network->notifyNetworkStateChanged();
            break;
        case RECON_RIL_UNSOL_SIGNAL_STRENGTH:
            if (network) network->notifySignalStrength(data, len);
            break;
        case RECON_RIL_UNSOL_NITZ_TIME_RECEIVED:
            if (network) network->notifyNitzTime(data, len);
            break;
        case RECON_RIL_UNSOL_VOICE_RADIO_TECH_CHANGED:
            if (network) network->notifyVoiceRadioTech(data, len);
            break;
        case RECON_RIL_UNSOL_SUPP_SVC_NOTIFICATION:
            if (network) network->notifySuppSvc(data, len);
            break;
        case RECON_RIL_UNSOL_RESPONSE_CALL_STATE_CHANGED:
            if (voice) voice->notifyCallStateChanged();
            break;
        case RECON_RIL_UNSOL_CALL_RING:
            if (voice) voice->notifyCallRing();
            break;
        case RECON_RIL_UNSOL_RINGBACK_TONE:
            if (voice) voice->notifyRingbackTone(data, len);
            break;
        case RECON_RIL_UNSOL_WB_AMR_STATE:
            if (data && len >= sizeof(int32_t))
                ril_multiclient_notify_wb_amr(*static_cast<const int32_t*>(data));
            break;
        case RECON_RIL_UNSOL_RESPONSE_DATA_CALL_LIST_CHANGED:
            if (dataSvc) dataSvc->notifyDataCallListChanged(data, len);
            break;
        case RECON_RIL_UNSOL_RESPONSE_NEW_SMS:
            if (messaging) messaging->notifyNewSms(data, len);
            break;
        case RECON_RIL_UNSOL_RESPONSE_NEW_SMS_STATUS_REPORT:
            if (messaging) messaging->notifyNewSmsStatusReport(data, len);
            break;
        default:
            LOG(VERBOSE) << "Unhandled unsolicited RIL event " << unsolId;
            break;
    }
}

}  // namespace aidl::android::hardware::radio::xmm6262
