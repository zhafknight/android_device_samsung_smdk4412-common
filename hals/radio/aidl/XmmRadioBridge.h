#pragma once

#include <aidl/android/hardware/radio/RadioError.h>
#include <aidl/android/hardware/radio/RadioIndicationType.h>
#include <aidl/android/hardware/radio/RadioResponseInfo.h>
#include <aidl/android/hardware/radio/RadioResponseType.h>
#include <aidl/android/hardware/radio/modem/RadioState.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace aidl::android::hardware::radio::xmm6262 {

class RadioConfig;
class RadioModem;
class RadioSim;
class RadioNetwork;
class RadioVoice;
class RadioData;
class RadioMessaging;

using ResponseCallback = std::function<void(RadioError err, const void* data, size_t len)>;

inline RadioResponseInfo makeResp(int32_t serial, RadioError err = RadioError::NONE) {
    return RadioResponseInfo{
        .type = RadioResponseType::SOLICITED,
        .serial = serial,
        .error = err,
    };
}

RadioError rilErrToRadioError(int rilErr);
modem::RadioState rilStateToRadioState(int rilState);

class XmmRadioBridge {
  public:
    static XmmRadioBridge& instance();

    bool start();

    void submit(int request, const void* data, size_t len, ResponseCallback cb);
    void submitVoid(int request, ResponseCallback cb) { submit(request, nullptr, 0, std::move(cb)); }

    modem::RadioState getRadioState() const;

    void setConfig(std::weak_ptr<RadioConfig> config);
    void setModem(std::weak_ptr<RadioModem> modem);
    void setSim(std::weak_ptr<RadioSim> sim);
    void setNetwork(std::weak_ptr<RadioNetwork> network);
    void setVoice(std::weak_ptr<RadioVoice> voice);
    void setData(std::weak_ptr<RadioData> data);
    void setMessaging(std::weak_ptr<RadioMessaging> messaging);

    void updateSimCardState(int32_t cardState);
    void updateIccidFromHex(const std::string& hexPayload);
    void ensureIccidLoaded(std::function<void(const std::string& iccid)> done);
    std::string getCachedIccid() const;

    void handleRequestComplete(void* token, int err, void* response, size_t len);
    void handleUnsolicited(int unsolId, const void* data, size_t len);

  private:
    XmmRadioBridge() = default;

    mutable std::mutex mLock;
    bool mStarted = false;
    bool mIccidLoading = false;
    int32_t mCachedCardState = 0;
    std::string mCachedIccid;
    std::vector<std::function<void(const std::string&)>> mIccidWaiters;
    std::weak_ptr<RadioConfig> mConfig;
    std::weak_ptr<RadioModem> mModem;
    std::weak_ptr<RadioSim> mSim;
    std::weak_ptr<RadioNetwork> mNetwork;
    std::weak_ptr<RadioVoice> mVoice;
    std::weak_ptr<RadioData> mData;
    std::weak_ptr<RadioMessaging> mMessaging;
};

}  // namespace aidl::android::hardware::radio::xmm6262
