#pragma once

#include <aidl/android/hardware/radio/data/BnRadioData.h>
#include <cstddef>
#include <memory>
#include <mutex>

namespace aidl::android::hardware::radio::xmm6262 {

using ::ndk::ScopedAStatus;

class RadioData : public data::BnRadioData {
  public:
    void notifyDataCallListChanged(const void* data, size_t len);

    ScopedAStatus allocatePduSessionId(int32_t serial) override;
    ScopedAStatus cancelHandover(int32_t serial, int32_t callId) override;
    ScopedAStatus deactivateDataCall(int32_t serial, int32_t cid,
                                     data::DataRequestReason reason) override;
    ScopedAStatus getDataCallList(int32_t serial) override;
    ScopedAStatus getSlicingConfig(int32_t serial) override;
    ScopedAStatus notifyImsDataNetwork(int32_t serial,
                                       const data::ImsDataNetworkInfo& info) override;
    ScopedAStatus releasePduSessionId(int32_t serial, int32_t id) override;
    ScopedAStatus responseAcknowledgement() override;
    ScopedAStatus setDataAllowed(int32_t serial, bool allow) override;
    ScopedAStatus setDataProfile(int32_t serial,
                                 const std::vector<data::DataProfileInfo>& profiles) override;
    ScopedAStatus setDataThrottling(int32_t serial,
                                    data::DataThrottlingAction dataThrottlingAction,
                                    int64_t completionDurationMillis) override;
    ScopedAStatus setInitialAttachApn(
            int32_t serial, const std::optional<data::DataProfileInfo>& dataProfileInfo) override;
    ScopedAStatus setResponseFunctions(
            const std::shared_ptr<data::IRadioDataResponse>& radioDataResponse,
            const std::shared_ptr<data::IRadioDataIndication>& radioDataIndication) override;
    ScopedAStatus setUserDataEnabled(int32_t serial, bool enabled) override;
    ScopedAStatus setUserDataRoamingEnabled(int32_t serial, bool enabled) override;
    ScopedAStatus setupDataCall(
            int32_t serial, AccessNetwork accessNetwork,
            const data::DataProfileInfo& dataProfileInfo, bool roamingAllowed,
            data::DataRequestReason reason, const std::vector<data::LinkAddress>& addresses,
            const std::vector<std::string>& dnses, int32_t pduSessionId,
            const std::optional<data::SliceInfo>& sliceInfo, bool matchAllRuleAllowed) override;
    ScopedAStatus startHandover(int32_t serial, int32_t callId) override;
    ScopedAStatus startKeepalive(int32_t serial, const data::KeepaliveRequest& keepalive) override;
    ScopedAStatus stopKeepalive(int32_t serial, int32_t sessionHandle) override;

  private:
    std::shared_ptr<data::IRadioDataResponse> getResponse() const;
    std::shared_ptr<data::IRadioDataIndication> getIndication() const;

    mutable std::mutex mLock;
    std::shared_ptr<data::IRadioDataResponse> mResponse;
    std::shared_ptr<data::IRadioDataIndication> mIndication;
};

}  // namespace aidl::android::hardware::radio::xmm6262
