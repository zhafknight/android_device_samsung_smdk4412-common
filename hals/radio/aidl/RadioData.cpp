#define LOG_TAG "radio-service.xmm6262"

#include "RadioData.h"
#include "XmmRadioBridge.h"
#include "ril_handlers.h"

#include <android-base/logging.h>
#include <android-base/properties.h>
#include <cstring>
#include <sstream>
#include <string>
#include <vector>

namespace aidl::android::hardware::radio::xmm6262 {

namespace {

constexpr int kReqSetupDataCall = 27;
constexpr int kReqDeactivateDataCall = 41;
constexpr int kReqGetDataCallList = 57;

std::vector<std::string> splitWhitespace(const char* str) {
    std::vector<std::string> out;
    if (!str || str[0] == '\0') return out;
    std::istringstream iss(str);
    std::string tok;
    while (iss >> tok) {
        out.push_back(tok);
    }
    return out;
}

data::PdpProtocolType parseProtocol(const char* proto) {
    if (!proto) return data::PdpProtocolType::IP;
    if (strcmp(proto, "IPV6") == 0) return data::PdpProtocolType::IPV6;
    if (strcmp(proto, "IPV4V6") == 0) return data::PdpProtocolType::IPV4V6;
    if (strcmp(proto, "PPP") == 0) return data::PdpProtocolType::PPP;
    return data::PdpProtocolType::IP;
}

const char* protocolToString(data::PdpProtocolType proto) {
    switch (proto) {
        case data::PdpProtocolType::IPV6:
            return "IPV6";
        case data::PdpProtocolType::IPV4V6:
            return "IPV4V6";
        case data::PdpProtocolType::PPP:
            return "PPP";
        default:
            return "IP";
    }
}

data::SetupDataCallResult convertDataCall(const recon_ril_data_call_response& in) {
    data::SetupDataCallResult out{};
    out.cause = static_cast<data::DataCallFailCause>(in.status);
    out.suggestedRetryTime = in.suggested_retry_time;
    out.cid = in.cid;
    out.active = in.active;
    out.type = parseProtocol(in.type);
    out.ifname = in.ifname ? in.ifname : "";
    for (const auto& addr : splitWhitespace(in.addresses)) {
        data::LinkAddress la{};
        la.address = addr;
        la.addressProperties = data::LinkAddress::ADDRESS_PROPERTY_NONE;
        la.deprecationTime = -1;
        la.expirationTime = -1;
        out.addresses.push_back(std::move(la));
    }
    out.dnses = splitWhitespace(in.dnses);
    out.gateways = splitWhitespace(in.gateways);
    out.pcscf = splitWhitespace(in.pcscf);
    out.mtuV4 = in.mtu > 0 ? in.mtu : 1500;
    out.mtuV6 = in.mtu > 0 ? in.mtu : 1500;
    out.handoverFailureMode = data::SetupDataCallResult::HANDOVER_FAILURE_MODE_LEGACY;
    out.pduSessionId = 0;
    return out;
}

std::vector<data::SetupDataCallResult> convertDataCallList(const void* raw, size_t len) {
    std::vector<data::SetupDataCallResult> list;
    if (!raw || len < sizeof(recon_ril_data_call_response)) return list;
    size_t count = len / sizeof(recon_ril_data_call_response);
    auto* calls = static_cast<const recon_ril_data_call_response*>(raw);
    list.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        if (calls[i].active == 0 && (!calls[i].ifname || calls[i].ifname[0] == '\0') &&
            calls[i].status == 0) {
            continue;
        }
        list.push_back(convertDataCall(calls[i]));
    }
    return list;
}

}  // namespace

std::shared_ptr<data::IRadioDataResponse> RadioData::getResponse() const {
    std::lock_guard<std::mutex> lock(mLock);
    return mResponse;
}

std::shared_ptr<data::IRadioDataIndication> RadioData::getIndication() const {
    std::lock_guard<std::mutex> lock(mLock);
    return mIndication;
}

void RadioData::notifyDataCallListChanged(const void* raw, size_t len) {
    auto list = convertDataCallList(raw, len);
    if (auto resp = getResponse()) {
        resp->dataCallListUpdated(RadioIndicationType::UNSOLICITED, list);
    } else if (auto ind = getIndication()) {
        ind->dataCallListChanged(RadioIndicationType::UNSOLICITED, list);
    }
}

ScopedAStatus RadioData::setResponseFunctions(
        const std::shared_ptr<data::IRadioDataResponse>& radioDataResponse,
        const std::shared_ptr<data::IRadioDataIndication>& radioDataIndication) {
    std::lock_guard<std::mutex> lock(mLock);
    mResponse = radioDataResponse;
    mIndication = radioDataIndication;
    return ScopedAStatus::ok();
}

ScopedAStatus RadioData::responseAcknowledgement() {
    return ScopedAStatus::ok();
}

ScopedAStatus RadioData::setupDataCall(
        int32_t serial, AccessNetwork accessNetwork,
        const data::DataProfileInfo& dataProfileInfo, bool /*roamingAllowed*/,
        data::DataRequestReason /*reason*/, const std::vector<data::LinkAddress>& /*addresses*/,
        const std::vector<std::string>& /*dnses*/, int32_t /*pduSessionId*/,
        const std::optional<data::SliceInfo>& /*sliceInfo*/, bool /*matchAllRuleAllowed*/) {
    // Map AccessNetwork -> 3GPP RIL_DATA_TECH_GSM ("1") / radioTech+2 ("5" for UMTS, "3" for GPRS)
    const char* techStr = "1";
    if (accessNetwork == AccessNetwork::UTRAN) {
        techStr = "5";
    } else if (accessNetwork == AccessNetwork::GERAN) {
        techStr = "3";
    }
    std::string profileStr = std::to_string(dataProfileInfo.profileId);
    std::string authStr = std::to_string(static_cast<int>(dataProfileInfo.authType));
    bool ipv4Only = ::android::base::GetBoolProperty("ro.vendor.ril.ipv4_only", false);
    const char* protoStr = protocolToString(dataProfileInfo.protocol);
    if (ipv4Only && strcmp(protoStr, "IPV4V6") == 0) {
        protoStr = "IP";
    }

    const char* args[7] = {
            techStr,
            profileStr.c_str(),
            dataProfileInfo.apn.c_str(),
            dataProfileInfo.user.c_str(),
            dataProfileInfo.password.c_str(),
            authStr.c_str(),
            protoStr,
    };

    bool canFallbackV4 = (!ipv4Only && strcmp(protoStr, "IPV4V6") == 0);
    std::string techCopy(techStr);
    std::string apnCopy(dataProfileInfo.apn);
    std::string userCopy(dataProfileInfo.user);
    std::string passCopy(dataProfileInfo.password);

    XmmRadioBridge::instance().submit(
            kReqSetupDataCall, args, sizeof(args),
            [this, serial, canFallbackV4, techCopy, profileStr, apnCopy, userCopy, passCopy,
             authStr](RadioError err, const void* raw, size_t len) {
                if (err != RadioError::NONE && canFallbackV4) {
                    const char* v4Args[7] = {
                            techCopy.c_str(),
                            profileStr.c_str(),
                            apnCopy.c_str(),
                            userCopy.c_str(),
                            passCopy.c_str(),
                            authStr.c_str(),
                            "IP",
                    };
                    XmmRadioBridge::instance().submit(
                            kReqSetupDataCall, v4Args, sizeof(v4Args),
                            [this, serial](RadioError err2, const void* raw2, size_t len2) {
                                data::SetupDataCallResult result{};
                                if (err2 == RadioError::NONE && raw2 &&
                                    len2 >= sizeof(recon_ril_data_call_response)) {
                                    result = convertDataCall(
                                            *static_cast<const recon_ril_data_call_response*>(
                                                    raw2));
                                } else {
                                    result.cause = data::DataCallFailCause::ERROR_UNSPECIFIED;
                                    result.suggestedRetryTime = -1;
                                }
                                if (auto resp = getResponse()) {
                                    resp->setupDataCallResponse(makeResp(serial, err2), result);
                                }
                            });
                    return;
                }
                data::SetupDataCallResult result{};
                if (err == RadioError::NONE && raw &&
                    len >= sizeof(recon_ril_data_call_response)) {
                    result = convertDataCall(
                            *static_cast<const recon_ril_data_call_response*>(raw));
                } else {
                    result.cause = data::DataCallFailCause::ERROR_UNSPECIFIED;
                    result.suggestedRetryTime = -1;
                }
                if (auto resp = getResponse()) {
                    resp->setupDataCallResponse(makeResp(serial, err), result);
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioData::deactivateDataCall(int32_t serial, int32_t cid,
                                            data::DataRequestReason reason) {
    std::string cidStr = std::to_string(cid);
    std::string reasonStr = std::to_string(static_cast<int>(reason));
    const char* args[2] = {cidStr.c_str(), reasonStr.c_str()};

    XmmRadioBridge::instance().submit(
            kReqDeactivateDataCall, args, sizeof(args),
            [this, serial](RadioError err, const void*, size_t) {
                if (auto resp = getResponse()) {
                    resp->deactivateDataCallResponse(makeResp(serial, err));
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioData::getDataCallList(int32_t serial) {
    XmmRadioBridge::instance().submitVoid(
            kReqGetDataCallList, [this, serial](RadioError err, const void* raw, size_t len) {
                std::vector<data::SetupDataCallResult> list;
                if (err == RadioError::NONE) {
                    list = convertDataCallList(raw, len);
                }
                if (auto resp = getResponse()) {
                    resp->getDataCallListResponse(makeResp(serial, err), list);
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioData::setInitialAttachApn(
        int32_t serial, const std::optional<data::DataProfileInfo>& /*dataProfileInfo*/) {
    if (auto resp = getResponse()) {
        resp->setInitialAttachApnResponse(makeResp(serial, RadioError::NONE));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioData::setDataProfile(
        int32_t serial, const std::vector<data::DataProfileInfo>& /*profiles*/) {
    if (auto resp = getResponse()) {
        resp->setDataProfileResponse(makeResp(serial, RadioError::NONE));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioData::setDataAllowed(int32_t serial, bool /*allow*/) {
    if (auto resp = getResponse()) {
        resp->setDataAllowedResponse(makeResp(serial, RadioError::NONE));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioData::setUserDataEnabled(int32_t serial, bool /*enabled*/) {
    if (auto resp = getResponse()) {
        resp->setUserDataEnabledResponse(makeResp(serial, RadioError::NONE));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioData::setUserDataRoamingEnabled(int32_t serial, bool /*enabled*/) {
    if (auto resp = getResponse()) {
        resp->setUserDataRoamingEnabledResponse(makeResp(serial, RadioError::NONE));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioData::setDataThrottling(int32_t serial,
                                           data::DataThrottlingAction /*dataThrottlingAction*/,
                                           int64_t /*completionDurationMillis*/) {
    if (auto resp = getResponse()) {
        resp->setDataThrottlingResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioData::allocatePduSessionId(int32_t serial) {
    if (auto resp = getResponse()) {
        resp->allocatePduSessionIdResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), 0);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioData::releasePduSessionId(int32_t serial, int32_t /*id*/) {
    if (auto resp = getResponse()) {
        resp->releasePduSessionIdResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioData::startHandover(int32_t serial, int32_t /*callId*/) {
    if (auto resp = getResponse()) {
        resp->startHandoverResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioData::cancelHandover(int32_t serial, int32_t /*callId*/) {
    if (auto resp = getResponse()) {
        resp->cancelHandoverResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioData::getSlicingConfig(int32_t serial) {
    if (auto resp = getResponse()) {
        resp->getSlicingConfigResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), {});
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioData::startKeepalive(int32_t serial,
                                        const data::KeepaliveRequest& /*keepalive*/) {
    if (auto resp = getResponse()) {
        resp->startKeepaliveResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), {});
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioData::stopKeepalive(int32_t serial, int32_t /*sessionHandle*/) {
    if (auto resp = getResponse()) {
        resp->stopKeepaliveResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioData::notifyImsDataNetwork(int32_t serial,
                                              const data::ImsDataNetworkInfo& /*info*/) {
    if (auto resp = getResponse()) {
        resp->notifyImsDataNetworkResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

}  // namespace aidl::android::hardware::radio::xmm6262
