#define LOG_TAG "radio-service.xmm6262"

#include "RadioMessaging.h"
#include "XmmRadioBridge.h"
#include "ril_handlers.h"

#include <android-base/logging.h>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace aidl::android::hardware::radio::xmm6262 {

namespace {

constexpr int kReqSendSms = 25;
constexpr int kReqSendSmsExpectMore = 26;
constexpr int kReqSmsAcknowledge = 37;
constexpr int kReqWriteSmsToSim = 63;
constexpr int kReqDeleteSmsOnSim = 64;
constexpr int kReqGetGsmBroadcastConfig = 89;
constexpr int kReqSetGsmBroadcastConfig = 90;
constexpr int kReqSetGsmBroadcastActivation = 91;
constexpr int kReqGetSmscAddress = 100;
constexpr int kReqSetSmscAddress = 101;
constexpr int kReqReportSmsMemoryStatus = 102;

struct SamsungSmsWriteArgs {
    int status;
    const char* pdu;
    const char* smsc;
    int index;
};

int hexNibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::vector<uint8_t> decodeHexPdu(const void* data, size_t len) {
    std::vector<uint8_t> out;
    if (!data || len == 0) return out;
    const char* hex = static_cast<const char*>(data);
    size_t slen = strnlen(hex, len);
    out.reserve(slen / 2);
    for (size_t i = 0; i + 1 < slen; i += 2) {
        int hi = hexNibble(hex[i]);
        int lo = hexNibble(hex[i + 1]);
        if (hi < 0 || lo < 0) break;
        out.push_back(static_cast<uint8_t>((hi << 4) | lo));
    }
    return out;
}

messaging::SendSmsResult convertSendSmsResult(const void* data, size_t len) {
    messaging::SendSmsResult res{};
    res.messageRef = -1;
    res.errorCode = -1;
    if (data && len >= sizeof(recon_ril_sms_response)) {
        const auto* r = static_cast<const recon_ril_sms_response*>(data);
        res.messageRef = r->message_ref;
        res.ackPDU = r->ack_pdu ? r->ack_pdu : "";
        res.errorCode = r->error_code;
    }
    return res;
}

}  // namespace

std::shared_ptr<messaging::IRadioMessagingResponse> RadioMessaging::getResponse() const {
    std::lock_guard<std::mutex> lock(mLock);
    return mResponse;
}

std::shared_ptr<messaging::IRadioMessagingIndication> RadioMessaging::getIndication() const {
    std::lock_guard<std::mutex> lock(mLock);
    return mIndication;
}

void RadioMessaging::notifyBroadcastSms(const void* data, size_t len) {
    if (!data || !len) return;
    const auto* p = static_cast<const uint8_t*>(data);
    if (auto ind = getIndication()) {
        ind->newBroadcastSms(RadioIndicationType::UNSOLICITED, std::vector<uint8_t>(p, p + len));
    }
}

void RadioMessaging::notifyNewSms(const void* data, size_t len) {
    if (auto ind = getIndication()) {
        ind->newSms(RadioIndicationType::UNSOLICITED, decodeHexPdu(data, len));
    }
}

void RadioMessaging::notifyNewSmsStatusReport(const void* data, size_t len) {
    if (auto ind = getIndication()) {
        ind->newSmsStatusReport(RadioIndicationType::UNSOLICITED, decodeHexPdu(data, len));
    }
}

ScopedAStatus RadioMessaging::setResponseFunctions(
        const std::shared_ptr<messaging::IRadioMessagingResponse>& radioMessagingResponse,
        const std::shared_ptr<messaging::IRadioMessagingIndication>& radioMessagingIndication) {
    std::lock_guard<std::mutex> lock(mLock);
    mResponse = radioMessagingResponse;
    mIndication = radioMessagingIndication;
    return ScopedAStatus::ok();
}

ScopedAStatus RadioMessaging::responseAcknowledgement() {
    return ScopedAStatus::ok();
}

ScopedAStatus RadioMessaging::sendSms(int32_t serial, const messaging::GsmSmsMessage& message) {
    const char* args[2] = {
            message.smscPdu.empty() ? nullptr : message.smscPdu.c_str(),
            message.pdu.c_str(),
    };
    XmmRadioBridge::instance().submit(
            kReqSendSms, args, sizeof(args),
            [this, serial](RadioError err, const void* data, size_t len) {
                if (auto resp = getResponse()) {
                    resp->sendSmsResponse(makeResp(serial, err), convertSendSmsResult(data, len));
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioMessaging::sendSmsExpectMore(int32_t serial,
                                                const messaging::GsmSmsMessage& message) {
    const char* args[2] = {
            message.smscPdu.empty() ? nullptr : message.smscPdu.c_str(),
            message.pdu.c_str(),
    };
    XmmRadioBridge::instance().submit(
            kReqSendSmsExpectMore, args, sizeof(args),
            [this, serial](RadioError err, const void* data, size_t len) {
                if (auto resp = getResponse()) {
                    resp->sendSmsExpectMoreResponse(makeResp(serial, err),
                                                    convertSendSmsResult(data, len));
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioMessaging::acknowledgeLastIncomingGsmSms(
        int32_t serial, bool success, messaging::SmsAcknowledgeFailCause cause) {
    int args[2] = {success ? 1 : 0, static_cast<int>(cause)};
    XmmRadioBridge::instance().submit(
            kReqSmsAcknowledge, args, sizeof(args),
            [this, serial](RadioError err, const void*, size_t) {
                if (auto resp = getResponse()) {
                    resp->acknowledgeLastIncomingGsmSmsResponse(makeResp(serial, err));
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioMessaging::acknowledgeIncomingGsmSmsWithPdu(int32_t serial, bool success,
                                                               const std::string& /*ackPdu*/) {
    int args[2] = {success ? 1 : 0, 0};
    XmmRadioBridge::instance().submit(
            kReqSmsAcknowledge, args, sizeof(args),
            [this, serial](RadioError err, const void*, size_t) {
                if (auto resp = getResponse()) {
                    resp->acknowledgeIncomingGsmSmsWithPduResponse(makeResp(serial, err));
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioMessaging::writeSmsToSim(int32_t serial,
                                            const messaging::SmsWriteArgs& smsWriteArgs) {
    SamsungSmsWriteArgs args{
            .status = smsWriteArgs.status,
            .pdu = smsWriteArgs.pdu.c_str(),
            .smsc = smsWriteArgs.smsc.empty() ? nullptr : smsWriteArgs.smsc.c_str(),
            .index = 0,
    };
    XmmRadioBridge::instance().submit(
            kReqWriteSmsToSim, &args, sizeof(args),
            [this, serial](RadioError err, const void* data, size_t len) {
                int32_t index = 0;
                if (err == RadioError::NONE && data && len >= sizeof(int)) {
                    index = *static_cast<const int*>(data);
                }
                if (auto resp = getResponse()) {
                    resp->writeSmsToSimResponse(makeResp(serial, err), index);
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioMessaging::deleteSmsOnSim(int32_t serial, int32_t index) {
    int slot = index;
    XmmRadioBridge::instance().submit(
            kReqDeleteSmsOnSim, &slot, sizeof(slot),
            [this, serial](RadioError err, const void*, size_t) {
                if (auto resp = getResponse()) {
                    resp->deleteSmsOnSimResponse(makeResp(serial, err));
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioMessaging::getSmscAddress(int32_t serial) {
    XmmRadioBridge::instance().submitVoid(
            kReqGetSmscAddress, [this, serial](RadioError err, const void* data, size_t len) {
                std::string smsc;
                if (err == RadioError::NONE && data && len > 0) {
                    const char* s = static_cast<const char*>(data);
                    smsc.assign(s, strnlen(s, len));
                }
                if (auto resp = getResponse()) {
                    resp->getSmscAddressResponse(makeResp(serial, err), smsc);
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioMessaging::setSmscAddress(int32_t serial, const std::string& smsc) {
    XmmRadioBridge::instance().submit(
            kReqSetSmscAddress, smsc.c_str(), smsc.size() + 1,
            [this, serial](RadioError err, const void*, size_t) {
                if (auto resp = getResponse()) {
                    resp->setSmscAddressResponse(makeResp(serial, err));
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioMessaging::reportSmsMemoryStatus(int32_t serial, bool available) {
    uint8_t avail = available ? 1 : 0;
    XmmRadioBridge::instance().submit(
            kReqReportSmsMemoryStatus, &avail, sizeof(avail),
            [this, serial](RadioError err, const void*, size_t) {
                if (auto resp = getResponse()) {
                    resp->reportSmsMemoryStatusResponse(makeResp(serial, err));
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioMessaging::getGsmBroadcastConfig(int32_t serial) {
    XmmRadioBridge::instance().submitVoid(
            kReqGetGsmBroadcastConfig, [this, serial](RadioError err, const void* data, size_t len) {
                std::vector<messaging::GsmBroadcastSmsConfigInfo> config;
                const auto* items = static_cast<const ril_cb_entry*>(data);
                for (size_t i = 0; items && i < len / sizeof(*items); ++i) {
                    auto& entry = config.emplace_back();
                    entry.fromServiceId = items[i].from;
                    entry.toServiceId = items[i].to;
                    entry.fromCodeScheme = items[i].dcs_from;
                    entry.toCodeScheme = items[i].dcs_to;
                    entry.selected = items[i].selected != 0;
                }
                if (auto resp = getResponse()) {
                    resp->getGsmBroadcastConfigResponse(makeResp(serial, err), config);
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioMessaging::setGsmBroadcastConfig(
        int32_t serial, const std::vector<messaging::GsmBroadcastSmsConfigInfo>& configInfo) {
    std::vector<ril_cb_entry> items;
    std::vector<const ril_cb_entry*> ptrs;
    items.reserve(configInfo.size());
    ptrs.reserve(configInfo.size());
    for (const auto& c : configInfo) {
        items.push_back(ril_cb_entry{
                .from = c.fromServiceId,
                .to = c.toServiceId,
                .dcs_from = c.fromCodeScheme,
                .dcs_to = c.toCodeScheme,
                .selected = static_cast<unsigned char>(c.selected ? 1 : 0),
        });
    }
    for (const auto& item : items) {
        ptrs.push_back(&item);
    }
    XmmRadioBridge::instance().submit(
            kReqSetGsmBroadcastConfig, ptrs.empty() ? nullptr : ptrs.data(),
            ptrs.size() * sizeof(const ril_cb_entry*),
            [this, serial](RadioError err, const void*, size_t) {
                if (auto resp = getResponse()) {
                    resp->setGsmBroadcastConfigResponse(makeResp(serial, err));
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioMessaging::setGsmBroadcastActivation(int32_t serial, bool activate) {
    int val = activate ? 1 : 0;
    XmmRadioBridge::instance().submit(
            kReqSetGsmBroadcastActivation, &val, sizeof(val),
            [this, serial](RadioError err, const void*, size_t) {
                if (auto resp = getResponse()) {
                    resp->setGsmBroadcastActivationResponse(makeResp(serial, err));
                }
            });
    return ScopedAStatus::ok();
}

// CDMA & IMS SMS are unsupported on GSM/WCDMA XMM6262
ScopedAStatus RadioMessaging::acknowledgeLastIncomingCdmaSms(
        int32_t serial, const messaging::CdmaSmsAck& /*smsAck*/) {
    if (auto resp = getResponse()) {
        resp->acknowledgeLastIncomingCdmaSmsResponse(
                makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioMessaging::deleteSmsOnRuim(int32_t serial, int32_t /*index*/) {
    if (auto resp = getResponse()) {
        resp->deleteSmsOnRuimResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioMessaging::getCdmaBroadcastConfig(int32_t serial) {
    if (auto resp = getResponse()) {
        resp->getCdmaBroadcastConfigResponse(
                makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), {});
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioMessaging::sendCdmaSms(int32_t serial,
                                          const messaging::CdmaSmsMessage& /*sms*/) {
    if (auto resp = getResponse()) {
        resp->sendCdmaSmsResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), {});
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioMessaging::sendCdmaSmsExpectMore(int32_t serial,
                                                    const messaging::CdmaSmsMessage& /*sms*/) {
    if (auto resp = getResponse()) {
        resp->sendCdmaSmsExpectMoreResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED),
                                            {});
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioMessaging::sendImsSms(int32_t serial,
                                         const messaging::ImsSmsMessage& /*message*/) {
    if (auto resp = getResponse()) {
        resp->sendImsSmsResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), {});
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioMessaging::setCdmaBroadcastActivation(int32_t serial, bool /*activate*/) {
    if (auto resp = getResponse()) {
        resp->setCdmaBroadcastActivationResponse(
                makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioMessaging::setCdmaBroadcastConfig(
        int32_t serial,
        const std::vector<messaging::CdmaBroadcastSmsConfigInfo>& /*configInfo*/) {
    if (auto resp = getResponse()) {
        resp->setCdmaBroadcastConfigResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioMessaging::writeSmsToRuim(int32_t serial,
                                             const messaging::CdmaSmsWriteArgs& /*cdmaSms*/) {
    if (auto resp = getResponse()) {
        resp->writeSmsToRuimResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), 0);
    }
    return ScopedAStatus::ok();
}

}  // namespace aidl::android::hardware::radio::xmm6262
