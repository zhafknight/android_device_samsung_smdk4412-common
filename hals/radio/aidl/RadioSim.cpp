#define LOG_TAG "radio-service.xmm6262"

#include "RadioSim.h"
#include "XmmRadioBridge.h"
#include "legacy_ril_abi.h"
#include "ril_handlers.h"

#include <android-base/logging.h>
#include <openssl/base64.h>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>

namespace aidl::android::hardware::radio::xmm6262 {

namespace {
constexpr int kReqGetSimStatus = 1;
constexpr int kReqEnterSimPin = 2;
constexpr int kReqEnterSimPuk = 3;
constexpr int kReqEnterSimPin2 = 4;
constexpr int kReqEnterSimPuk2 = 5;
constexpr int kReqChangeSimPin = 6;
constexpr int kReqChangeSimPin2 = 7;
constexpr int kReqNetworkDeperso = 8;
constexpr int kReqGetImsi = 11;
constexpr int kReqSimIo = 28;
constexpr int kReqQueryFacilityLock = 42;
constexpr int kReqSetFacilityLock = 43;
constexpr int kReqStkSendEnvelope = 69;
constexpr int kReqStkSendTerminalResp = 70;
constexpr int kReqReportStkRunning = 103;
constexpr int kReqCdmaGetSubSource = 104;
constexpr int kReqStkEnvelopeWithStatus = 107;
constexpr int kReqSimApdu = 114;

constexpr int kAuthContextSim = 128;
constexpr int kAuthContextAka = 129;
constexpr int kMaxLogicalChannel = 19;
constexpr uint8_t kMaxDirRecords = 8;
const std::vector<uint8_t> kUsimAid = {0xA0, 0x00, 0x00, 0x00, 0x87, 0x10, 0x02};
const std::vector<uint8_t> kIsimAid = {0xA0, 0x00, 0x00, 0x00, 0x87, 0x10, 0x04};

struct RilSimIoArgs {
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

struct RilSimIoResponse {
    int sw1;
    int sw2;
    char* response;
};

int extractRetries(const void* data, size_t len) {
    if (data && len >= sizeof(int)) {
        return *static_cast<const int*>(data);
    }
    return -1;
}

bool hexToBytes(const std::string& hex, std::vector<uint8_t>* out) {
    auto nibble = [](char c) {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    if (hex.size() % 2) return false;
    out->clear();
    out->reserve(hex.size() / 2);
    for (size_t i = 0; i < hex.size(); i += 2) {
        int hi = nibble(hex[i]);
        int lo = nibble(hex[i + 1]);
        if (hi < 0 || lo < 0) return false;
        out->push_back(static_cast<uint8_t>(hi << 4 | lo));
    }
    return true;
}

std::string bytesToHex(const uint8_t* data, size_t len) {
    static constexpr char kDigits[] = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out.push_back(kDigits[data[i] >> 4]);
        out.push_back(kDigits[data[i] & 0x0F]);
    }
    return out;
}

std::string base64Encode(const std::vector<uint8_t>& data) {
    if (data.empty()) return "";
    std::string out((data.size() + 2) / 3 * 4 + 1, '\0');
    int len = EVP_EncodeBlock(reinterpret_cast<uint8_t*>(out.data()), data.data(), data.size());
    out.resize(len);
    return out;
}

bool base64Decode(std::string text, std::vector<uint8_t>* out) {
    text.erase(std::remove_if(text.begin(), text.end(),
                              [](unsigned char c) { return isspace(c); }),
               text.end());
    out->resize(text.size() / 4 * 3 + 3);
    size_t len = 0;
    if (!EVP_DecodeBase64(out->data(), &len, out->size(),
                          reinterpret_cast<const uint8_t*>(text.data()), text.size())) {
        return false;
    }
    out->resize(len);
    return true;
}

/* ETSI TS 102 221, 10.1.1 */
uint8_t channelClass(int cla, int channel) {
    if (channel < 4) return static_cast<uint8_t>((cla & 0xFC) | channel);
    return static_cast<uint8_t>((cla & 0xB0) | 0x40 | (channel - 4));
}

/* ETSI TS 102 221, 13.1: application template 61, application identifier 4F */
std::vector<uint8_t> parseDirRecord(const std::vector<uint8_t>& record) {
    if (record.size() < 4 || record[0] != 0x61) return {};
    const size_t end = std::min(record.size(), static_cast<size_t>(record[1]) + 2);
    for (size_t i = 2; i + 2 <= end; i += 2 + record[i + 1]) {
        const size_t length = record[i + 1];
        if (i + 2 + length > end) break;
        if (record[i] != 0x4F) continue;
        if (length < kUsimAid.size() || length > 16) break;
        return {record.begin() + i + 2, record.begin() + i + 2 + length};
    }
    return {};
}

std::vector<uint8_t> findAppId(const std::vector<std::vector<uint8_t>>& ids,
                               const std::vector<uint8_t>& prefix) {
    for (const auto& id : ids) {
        if (id.size() >= prefix.size() && std::equal(prefix.begin(), prefix.end(), id.begin())) {
            return id;
        }
    }
    return {};
}

bool isSelectSuccess(int sw1) {
    return sw1 == 0x90 || sw1 == 0x91 || sw1 == 0x61 || sw1 == 0x62 || sw1 == 0x63;
}
}  // namespace

std::shared_ptr<sim::IRadioSimResponse> RadioSim::getResponse() const {
    std::lock_guard<std::mutex> lock(mLock);
    return mResponse;
}

std::shared_ptr<sim::IRadioSimIndication> RadioSim::getIndication() const {
    std::lock_guard<std::mutex> lock(mLock);
    return mIndication;
}

std::string RadioSim::getAppId(int32_t appType) const {
    std::vector<uint8_t> aid;
    {
        std::lock_guard<std::mutex> lock(mLock);
        if (appType == sim::AppStatus::APP_TYPE_USIM) aid = findAppId(mAppIds, kUsimAid);
        if (appType == sim::AppStatus::APP_TYPE_ISIM) aid = findAppId(mAppIds, kIsimAid);
    }
    std::string hex = bytesToHex(aid.data(), aid.size());
    std::transform(hex.begin(), hex.end(), hex.begin(), ::toupper);
    return hex;
}

void RadioSim::notifySimStatusChanged() {
    if (auto ind = getIndication()) {
        ind->simStatusChanged(RadioIndicationType::UNSOLICITED);
    }
}

void RadioSim::notifySimRefresh(const void* data, size_t len) {
    if (auto ind = getIndication()) {
        sim::SimRefreshResult res{};
        if (data && len >= sizeof(RECON_RIL_SimRefreshResponse_v7)) {
            const auto* src = static_cast<const RECON_RIL_SimRefreshResponse_v7*>(data);
            res.type = src->result;
            res.efId = src->ef_id;
            if (src->aid) res.aid = src->aid;
        }
        ind->simRefresh(RadioIndicationType::UNSOLICITED, res);
    }
}

void RadioSim::notifyStkProactiveCommand(const void* data, size_t len) {
    if (auto ind = getIndication(); ind && data && len > 0) {
        std::string cmd(static_cast<const char*>(data),
                        strnlen(static_cast<const char*>(data), len));
        ind->stkProactiveCommand(RadioIndicationType::UNSOLICITED, cmd);
    }
}

void RadioSim::notifyStkSessionEnd() {
    if (auto ind = getIndication()) {
        ind->stkSessionEnd(RadioIndicationType::UNSOLICITED);
    }
}

void RadioSim::sendApdu(const std::vector<uint8_t>& apdu, ApduCallback done) {
    struct ril_sim_apdu request {};
    if (apdu.size() > sizeof(request.data)) {
        done(RadioError::INVALID_ARGUMENTS, 0, 0, {});
        return;
    }
    request.length = apdu.size();
    std::copy(apdu.begin(), apdu.end(), request.data);
    XmmRadioBridge::instance().submit(
            kReqSimApdu, &request, sizeof(request),
            [done = std::move(done)](RadioError err, const void* data, size_t len) {
                if (err != RadioError::NONE || !data || len < sizeof(ril_sim_apdu_response)) {
                    done(err == RadioError::NONE ? RadioError::MODEM_ERR : err, 0, 0, {});
                    return;
                }
                const auto* reply = static_cast<const ril_sim_apdu_response*>(data);
                done(RadioError::NONE, reply->sw1, reply->sw2,
                     std::vector<uint8_t>(reply->data, reply->data + reply->length));
            });
}

/* Collects the whole answer of a T=0 card (61xx: GET RESPONSE, 6Cxx: right Le). */
void RadioSim::exchangeApdu(std::vector<uint8_t> apdu, ApduCallback done,
                            std::vector<uint8_t> received, int rounds) {
    sendApdu(apdu, [this, apdu, done = std::move(done), received = std::move(received), rounds](
                           RadioError err, int sw1, int sw2, std::vector<uint8_t> data) mutable {
        received.insert(received.end(), data.begin(), data.end());
        if (err == RadioError::NONE && rounds > 0 && apdu.size() >= 5) {
            if (sw1 == 0x61) {
                uint8_t cla = apdu[0] & ((apdu[0] & 0x40) ? 0x4F : 0x03);
                exchangeApdu({cla, 0xC0, 0x00, 0x00, static_cast<uint8_t>(sw2)}, std::move(done),
                             std::move(received), rounds - 1);
                return;
            }
            if (sw1 == 0x6C && apdu.size() == 5) {
                apdu[4] = static_cast<uint8_t>(sw2);
                exchangeApdu(std::move(apdu), std::move(done), std::move(received), rounds - 1);
                return;
            }
        }
        done(err, sw1, sw2, std::move(received));
    });
}

void RadioSim::openChannel(const std::vector<uint8_t>& aid, uint8_t p2, ChannelCallback done) {
    sendApdu({0x00, 0x70, 0x00, 0x00, 0x01}, [this, aid, p2, done = std::move(done)](
                                                     RadioError err, int sw1, int sw2,
                                                     std::vector<uint8_t> data) {
        if (err != RadioError::NONE) {
            done(err, 0, {});
            return;
        }
        if (sw1 != 0x90 && sw1 != 0x91) {
            bool unsupported = sw1 == 0x68 || sw1 == 0x6D || sw1 == 0x6E;
            done(unsupported ? RadioError::REQUEST_NOT_SUPPORTED : RadioError::MISSING_RESOURCE, 0,
                 {});
            return;
        }
        if (data.size() != 1 || data[0] == 0 || data[0] > kMaxLogicalChannel) {
            done(RadioError::MODEM_ERR, 0, {});
            return;
        }
        const int channel = data[0];
        if (aid.empty()) {
            done(RadioError::NONE, channel,
                 {static_cast<uint8_t>(sw1), static_cast<uint8_t>(sw2)});
            return;
        }
        std::vector<uint8_t> select = {channelClass(0x00, channel), 0xA4, 0x04, p2,
                                       static_cast<uint8_t>(aid.size())};
        select.insert(select.end(), aid.begin(), aid.end());
        select.push_back(0x00);
        exchangeApdu(std::move(select), [this, channel, done](RadioError err, int sw1, int sw2,
                                                              std::vector<uint8_t> response) {
            if (err == RadioError::NONE && isSelectSuccess(sw1)) {
                response.push_back(static_cast<uint8_t>(sw1));
                response.push_back(static_cast<uint8_t>(sw2));
                done(RadioError::NONE, channel, std::move(response));
                return;
            }
            closeChannel(channel, [err, done](RadioError /*closeErr*/) {
                done(err == RadioError::NONE ? RadioError::NO_SUCH_ELEMENT : err, 0, {});
            });
        });
    });
}

void RadioSim::closeChannel(int channel, std::function<void(RadioError err)> done) {
    if (channel <= 0 || channel > kMaxLogicalChannel) {
        done(RadioError::INVALID_ARGUMENTS);
        return;
    }
    sendApdu({0x00, 0x70, 0x80, static_cast<uint8_t>(channel), 0x00},
             [done = std::move(done)](RadioError err, int sw1, int /*sw2*/,
                                      std::vector<uint8_t> /*data*/) {
                 if (err == RadioError::NONE && sw1 != 0x90 && sw1 != 0x91) {
                     err = RadioError::INVALID_ARGUMENTS;
                 }
                 done(err);
             });
}

/* USIM cards may only accept the full identifier listed in EF_DIR. */
void RadioSim::loadAppIds() {
    {
        std::lock_guard<std::mutex> lock(mLock);
        if (mAppIdsLoading || !mAppIds.empty()) return;
        mAppIdsLoading = true;
    }
    openChannel({}, 0x00, [this](RadioError err, int channel, std::vector<uint8_t> /*status*/) {
        if (err != RadioError::NONE) {
            std::lock_guard<std::mutex> lock(mLock);
            mAppIdsLoading = false;
            return;
        }
        exchangeApdu({channelClass(0x00, channel), 0xA4, 0x08, 0x04, 0x02, 0x2F, 0x00},
                     [this, channel](RadioError err, int sw1, int /*sw2*/,
                                     std::vector<uint8_t> /*data*/) {
                         if (err == RadioError::NONE && isSelectSuccess(sw1)) {
                             readAppId(channel, 1);
                         } else {
                             finishAppIds(channel);
                         }
                     });
    });
}

void RadioSim::readAppId(int channel, uint8_t record) {
    exchangeApdu({channelClass(0x00, channel), 0xB2, record, 0x04, 0x00},
                 [this, channel, record](RadioError err, int sw1, int /*sw2*/,
                                         std::vector<uint8_t> data) {
                     const bool ok = err == RadioError::NONE && sw1 == 0x90;
                     std::vector<uint8_t> aid = ok ? parseDirRecord(data) : std::vector<uint8_t>{};
                     if (!aid.empty()) {
                         std::lock_guard<std::mutex> lock(mLock);
                         mAppIds.push_back(std::move(aid));
                     }
                     if (ok && record < kMaxDirRecords) {
                         readAppId(channel, record + 1);
                     } else {
                         finishAppIds(channel);
                     }
                 });
}

void RadioSim::finishAppIds(int channel) {
    closeChannel(channel, [this](RadioError /*err*/) {
        bool found;
        {
            std::lock_guard<std::mutex> lock(mLock);
            mAppIdsLoading = false;
            found = !mAppIds.empty();
        }
        if (found) notifySimStatusChanged();
    });
}

void RadioSim::transmit(int channel, const sim::SimApdu& message,
                        std::function<void(RadioError err, const sim::IccIoResult& result)> done) {
    std::vector<uint8_t> data;
    if (channel < 0 || channel > kMaxLogicalChannel || !hexToBytes(message.data, &data) ||
        (message.p3 < 0 && !data.empty())) {
        done(RadioError::INVALID_ARGUMENTS, {});
        return;
    }
    std::vector<uint8_t> apdu = {channel ? channelClass(message.cla, channel)
                                         : static_cast<uint8_t>(message.cla),
                                 static_cast<uint8_t>(message.instruction),
                                 static_cast<uint8_t>(message.p1),
                                 static_cast<uint8_t>(message.p2)};
    if (message.p3 >= 0) apdu.push_back(static_cast<uint8_t>(message.p3));
    apdu.insert(apdu.end(), data.begin(), data.end());
    exchangeApdu(std::move(apdu), [done = std::move(done)](RadioError err, int sw1, int sw2,
                                                           std::vector<uint8_t> response) {
        sim::IccIoResult result{};
        result.sw1 = sw1;
        result.sw2 = sw2;
        result.simResponse = bytesToHex(response.data(), response.size());
        done(err, result);
    });
}

ScopedAStatus RadioSim::setResponseFunctions(
        const std::shared_ptr<sim::IRadioSimResponse>& response,
        const std::shared_ptr<sim::IRadioSimIndication>& indication) {
    std::lock_guard<std::mutex> lock(mLock);
    mResponse = response;
    mIndication = indication;
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::responseAcknowledgement() {
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::getIccCardStatus(int32_t serial) {
    XmmRadioBridge::instance().submitVoid(
            kReqGetSimStatus, [this, serial](RadioError err, const void* data, size_t len) {
                sim::CardStatus card{};
                card.cardState = sim::CardStatus::STATE_ABSENT;
                card.universalPinState = sim::PinState::UNKNOWN;
                card.gsmUmtsSubscriptionAppIndex = -1;
                card.cdmaSubscriptionAppIndex = -1;
                card.imsSubscriptionAppIndex = -1;
                card.slotMap.physicalSlotId = 0;
                card.slotMap.portId = 0;
                card.supportedMepMode = config::MultipleEnabledProfilesMode::NONE;

                if (err == RadioError::NONE && data && len >= sizeof(RECON_RIL_CardStatus_v6)) {
                    const auto* src = static_cast<const RECON_RIL_CardStatus_v6*>(data);
                    card.cardState = src->card_state;
                    card.universalPinState = static_cast<sim::PinState>(src->universal_pin_state);
                    card.gsmUmtsSubscriptionAppIndex = src->gsm_umts_subscription_app_index;
                    card.cdmaSubscriptionAppIndex = src->cdma_subscription_app_index;
                    card.imsSubscriptionAppIndex = src->ims_subscription_app_index;
                    int count = src->num_applications;
                    if (count < 0) count = 0;
                    if (count > RECON_RIL_CARD_MAX_APPS) count = RECON_RIL_CARD_MAX_APPS;
                    card.applications.reserve(count);
                    for (int i = 0; i < count; ++i) {
                        const auto& a = src->applications[i];
                        sim::AppStatus app{};
                        app.appType = a.app_type;
                        app.appState = a.app_state;
                        app.persoSubstate = static_cast<sim::PersoSubstate>(a.perso_substate);
                        if (a.aid_ptr) app.aidPtr = a.aid_ptr;
                        if (app.aidPtr.empty()) app.aidPtr = getAppId(app.appType);
                        if (a.app_label_ptr) app.appLabelPtr = a.app_label_ptr;
                        app.pin1Replaced = (a.pin1_replaced != 0);
                        app.pin1 = static_cast<sim::PinState>(a.pin1);
                        app.pin2 = static_cast<sim::PinState>(a.pin2);
                        card.applications.push_back(std::move(app));
                    }
                }
                auto& bridge = XmmRadioBridge::instance();
                bridge.updateSimCardState(card.cardState);
                if (err == RadioError::NONE) {
                    if (card.cardState == sim::CardStatus::STATE_PRESENT) {
                        loadAppIds();
                    } else {
                        std::lock_guard<std::mutex> lock(mLock);
                        if (!mAppIdsLoading) mAppIds.clear();
                    }
                }
                if (err == RadioError::NONE && card.cardState == sim::CardStatus::STATE_PRESENT) {
                    bridge.ensureIccidLoaded(
                            [this, serial, err, card = std::move(card)](
                                    const std::string& iccid) mutable {
                                card.iccid = iccid;
                                if (auto resp = getResponse()) {
                                    resp->getIccCardStatusResponse(makeResp(serial, err), card);
                                }
                            });
                    return;
                }
                if (auto resp = getResponse()) {
                    resp->getIccCardStatusResponse(makeResp(serial, err), card);
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::getImsiForApp(int32_t serial, const std::string& aid) {
    const char* args[1] = {aid.empty() ? nullptr : aid.c_str()};
    XmmRadioBridge::instance().submit(
            kReqGetImsi, aid.empty() ? nullptr : args, aid.empty() ? 0 : sizeof(args),
            [this, serial](RadioError err, const void* data, size_t len) {
                std::string imsi;
                if (err == RadioError::NONE && data && len > 0) {
                    imsi.assign(static_cast<const char*>(data),
                                strnlen(static_cast<const char*>(data), len));
                }
                if (auto resp = getResponse()) {
                    resp->getImsiForAppResponse(makeResp(serial, err), imsi);
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::iccIoForApp(int32_t serial, const sim::IccIo& iccIo) {
    RilSimIoArgs args{
        .command = iccIo.command,
        .fileid = iccIo.fileId,
        .path = iccIo.path.empty() ? nullptr : iccIo.path.c_str(),
        .p1 = iccIo.p1,
        .p2 = iccIo.p2,
        .p3 = iccIo.p3,
        .data = iccIo.data.empty() ? nullptr : iccIo.data.c_str(),
        .pin2 = iccIo.pin2.empty() ? nullptr : iccIo.pin2.c_str(),
        .aidPtr = iccIo.aid.empty() ? nullptr : iccIo.aid.c_str(),
    };
    const int command = iccIo.command;
    const int fileId = iccIo.fileId;
    XmmRadioBridge::instance().submit(
            kReqSimIo, &args, sizeof(args),
            [this, serial, command, fileId](RadioError err, const void* data, size_t len) {
                sim::IccIoResult res{};
                if (err == RadioError::NONE && data && len >= sizeof(RilSimIoResponse)) {
                    const auto* src = static_cast<const RilSimIoResponse*>(data);
                    res.sw1 = src->sw1;
                    res.sw2 = src->sw2;
                    if (src->response) res.simResponse = src->response;
                    if (command == 0xB0 && fileId == 0x2FE2 &&
                        res.sw1 == 0x90 && res.sw2 == 0x00 && !res.simResponse.empty()) {
                        XmmRadioBridge::instance().updateIccidFromHex(res.simResponse);
                    }
                }
                if (auto resp = getResponse()) {
                    resp->iccIoForAppResponse(makeResp(serial, err), res);
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::supplyIccPinForApp(int32_t serial, const std::string& pin,
                                           const std::string& aid) {
    const char* args[2] = {pin.c_str(), aid.empty() ? nullptr : aid.c_str()};
    XmmRadioBridge::instance().submit(
            kReqEnterSimPin, args, sizeof(args),
            [this, serial](RadioError err, const void* data, size_t len) {
                if (auto resp = getResponse()) {
                    resp->supplyIccPinForAppResponse(makeResp(serial, err),
                                                     extractRetries(data, len));
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::supplyIccPukForApp(int32_t serial, const std::string& puk,
                                           const std::string& pin, const std::string& aid) {
    const char* args[3] = {puk.c_str(), pin.c_str(), aid.empty() ? nullptr : aid.c_str()};
    XmmRadioBridge::instance().submit(
            kReqEnterSimPuk, args, sizeof(args),
            [this, serial](RadioError err, const void* data, size_t len) {
                if (auto resp = getResponse()) {
                    resp->supplyIccPukForAppResponse(makeResp(serial, err),
                                                     extractRetries(data, len));
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::supplyIccPin2ForApp(int32_t serial, const std::string& pin2,
                                            const std::string& aid) {
    const char* args[2] = {pin2.c_str(), aid.empty() ? nullptr : aid.c_str()};
    XmmRadioBridge::instance().submit(
            kReqEnterSimPin2, args, sizeof(args),
            [this, serial](RadioError err, const void* data, size_t len) {
                if (auto resp = getResponse()) {
                    resp->supplyIccPin2ForAppResponse(makeResp(serial, err),
                                                      extractRetries(data, len));
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::supplyIccPuk2ForApp(int32_t serial, const std::string& puk2,
                                            const std::string& pin2, const std::string& aid) {
    const char* args[3] = {puk2.c_str(), pin2.c_str(), aid.empty() ? nullptr : aid.c_str()};
    XmmRadioBridge::instance().submit(
            kReqEnterSimPuk2, args, sizeof(args),
            [this, serial](RadioError err, const void* data, size_t len) {
                if (auto resp = getResponse()) {
                    resp->supplyIccPuk2ForAppResponse(makeResp(serial, err),
                                                      extractRetries(data, len));
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::changeIccPinForApp(int32_t serial, const std::string& oldPin,
                                           const std::string& newPin, const std::string& aid) {
    const char* args[3] = {oldPin.c_str(), newPin.c_str(), aid.empty() ? nullptr : aid.c_str()};
    XmmRadioBridge::instance().submit(
            kReqChangeSimPin, args, sizeof(args),
            [this, serial](RadioError err, const void* data, size_t len) {
                if (auto resp = getResponse()) {
                    resp->changeIccPinForAppResponse(makeResp(serial, err),
                                                     extractRetries(data, len));
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::changeIccPin2ForApp(int32_t serial, const std::string& oldPin2,
                                            const std::string& newPin2, const std::string& aid) {
    const char* args[3] = {oldPin2.c_str(), newPin2.c_str(), aid.empty() ? nullptr : aid.c_str()};
    XmmRadioBridge::instance().submit(
            kReqChangeSimPin2, args, sizeof(args),
            [this, serial](RadioError err, const void* data, size_t len) {
                if (auto resp = getResponse()) {
                    resp->changeIccPin2ForAppResponse(makeResp(serial, err),
                                                      extractRetries(data, len));
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::getFacilityLockForApp(int32_t serial, const std::string& facility,
                                              const std::string& password, int32_t serviceClass,
                                              const std::string& appId) {
    char scBuf[16];
    snprintf(scBuf, sizeof(scBuf), "%d", serviceClass);
    const char* args[4] = {
        facility.c_str(),
        password.c_str(),
        scBuf,
        appId.empty() ? nullptr : appId.c_str(),
    };
    XmmRadioBridge::instance().submit(
            kReqQueryFacilityLock, args, sizeof(args),
            [this, serial](RadioError err, const void* data, size_t len) {
                int val = (err == RadioError::NONE && data && len >= sizeof(int))
                                  ? *static_cast<const int*>(data)
                                  : 0;
                if (auto resp = getResponse()) {
                    resp->getFacilityLockForAppResponse(makeResp(serial, err), val);
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::setFacilityLockForApp(int32_t serial, const std::string& facility,
                                              bool lockState, const std::string& passwd,
                                              int32_t serviceClass, const std::string& appId) {
    char scBuf[16];
    snprintf(scBuf, sizeof(scBuf), "%d", serviceClass);
    const char* args[5] = {
        facility.c_str(),
        lockState ? "1" : "0",
        passwd.c_str(),
        scBuf,
        appId.empty() ? nullptr : appId.c_str(),
    };
    XmmRadioBridge::instance().submit(
            kReqSetFacilityLock, args, sizeof(args),
            [this, serial](RadioError err, const void* data, size_t len) {
                if (auto resp = getResponse()) {
                    resp->setFacilityLockForAppResponse(makeResp(serial, err),
                                                        extractRetries(data, len));
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::reportStkServiceIsRunning(int32_t serial) {
    XmmRadioBridge::instance().submitVoid(
            kReqReportStkRunning, [this, serial](RadioError err, const void* /*data*/, size_t /*len*/) {
                if (auto resp = getResponse()) {
                    resp->reportStkServiceIsRunningResponse(makeResp(serial, err));
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::sendEnvelope(int32_t serial, const std::string& command) {
    XmmRadioBridge::instance().submit(
            kReqStkSendEnvelope, command.c_str(), command.size() + 1,
            [this, serial](RadioError err, const void* data, size_t len) {
                std::string out;
                if (err == RadioError::NONE && data && len > 0) {
                    out.assign(static_cast<const char*>(data),
                               strnlen(static_cast<const char*>(data), len));
                }
                if (auto resp = getResponse()) {
                    resp->sendEnvelopeResponse(makeResp(serial, err), out);
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::sendTerminalResponseToSim(int32_t serial,
                                                  const std::string& commandResponse) {
    XmmRadioBridge::instance().submit(
            kReqStkSendTerminalResp, commandResponse.c_str(), commandResponse.size() + 1,
            [this, serial](RadioError err, const void* /*data*/, size_t /*len*/) {
                if (auto resp = getResponse()) {
                    resp->sendTerminalResponseToSimResponse(makeResp(serial, err));
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::areUiccApplicationsEnabled(int32_t serial) {
    bool enabled;
    {
        std::lock_guard<std::mutex> lock(mLock);
        enabled = mUiccAppsEnabled;
    }
    if (auto resp = getResponse()) {
        resp->areUiccApplicationsEnabledResponse(makeResp(serial), enabled);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::enableUiccApplications(int32_t serial, bool enable) {
    {
        std::lock_guard<std::mutex> lock(mLock);
        mUiccAppsEnabled = enable;
    }
    if (auto resp = getResponse()) {
        resp->enableUiccApplicationsResponse(makeResp(serial));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::getAllowedCarriers(int32_t serial) {
    if (auto resp = getResponse()) {
        sim::CarrierRestrictions cr{};
        cr.allowedCarriersPrioritized = true;
        resp->getAllowedCarriersResponse(makeResp(serial), cr,
                                         sim::SimLockMultiSimPolicy::NO_MULTISIM_POLICY);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::getCdmaSubscriptionSource(int32_t serial) {
    XmmRadioBridge::instance().submitVoid(
            kReqCdmaGetSubSource, [this, serial](RadioError err, const void* data, size_t len) {
                auto src = sim::CdmaSubscriptionSource::RUIM_SIM;
                if (err == RadioError::NONE && data && len >= sizeof(int)) {
                    src = static_cast<sim::CdmaSubscriptionSource>(*static_cast<const int*>(data));
                }
                if (auto resp = getResponse()) {
                    resp->getCdmaSubscriptionSourceResponse(makeResp(serial, err), src);
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::setSimCardPower(int32_t serial, sim::CardPowerState /*powerUp*/) {
    if (auto resp = getResponse()) {
        resp->setSimCardPowerResponse(makeResp(serial));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::setUiccSubscription(int32_t serial, const sim::SelectUiccSub& /*uiccSub*/) {
    if (auto resp = getResponse()) {
        resp->setUiccSubscriptionResponse(makeResp(serial));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::getCdmaSubscription(int32_t serial) {
    if (auto resp = getResponse()) {
        resp->getCdmaSubscriptionResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED),
                                          "", "", "", "", "");
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::getSimPhonebookCapacity(int32_t serial) {
    if (auto resp = getResponse()) {
        resp->getSimPhonebookCapacityResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED),
                                              {});
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::getSimPhonebookRecords(int32_t serial) {
    if (auto resp = getResponse()) {
        resp->getSimPhonebookRecordsResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::iccCloseLogicalChannel(int32_t serial, int32_t channelId) {
    closeChannel(channelId, [this, serial](RadioError err) {
        if (auto resp = getResponse()) {
            resp->iccCloseLogicalChannelResponse(makeResp(serial, err));
        }
    });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::iccCloseLogicalChannelWithSessionInfo(int32_t serial,
                                                              const sim::SessionInfo& recordInfo) {
    closeChannel(recordInfo.sessionId, [this, serial](RadioError err) {
        if (auto resp = getResponse()) {
            resp->iccCloseLogicalChannelWithSessionInfoResponse(makeResp(serial, err));
        }
    });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::iccOpenLogicalChannel(int32_t serial, const std::string& aid, int32_t p2) {
    auto done = [this, serial](RadioError err, int channel, std::vector<uint8_t> selectResponse) {
        if (auto resp = getResponse()) {
            resp->iccOpenLogicalChannelResponse(makeResp(serial, err), channel, selectResponse);
        }
    };
    std::vector<uint8_t> aidBytes;
    if (!hexToBytes(aid, &aidBytes) || aidBytes.size() > 16) {
        done(RadioError::INVALID_ARGUMENTS, 0, {});
        return ScopedAStatus::ok();
    }
    openChannel(aidBytes, p2 < 0 ? 0 : static_cast<uint8_t>(p2), done);
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::iccTransmitApduBasicChannel(int32_t serial,
                                       const sim::SimApdu& message) {
    transmit(0, message, [this, serial](RadioError err, const sim::IccIoResult& result) {
        if (auto resp = getResponse()) {
            resp->iccTransmitApduBasicChannelResponse(makeResp(serial, err), result);
        }
    });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::iccTransmitApduLogicalChannel(int32_t serial,
                                       const sim::SimApdu& message) {
    transmit(message.sessionId, message, [this, serial](RadioError err, const sim::IccIoResult& result) {
        if (auto resp = getResponse()) {
            resp->iccTransmitApduLogicalChannelResponse(makeResp(serial, err), result);
        }
    });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::requestIccSimAuthentication(int32_t serial, int32_t authContext,
                                                    const std::string& authData,
                                                    const std::string& aid) {
    auto done = [this, serial](RadioError err, const sim::IccIoResult& result) {
        if (auto resp = getResponse()) {
            resp->requestIccSimAuthenticationResponse(makeResp(serial, err), result);
        }
    };
    std::vector<uint8_t> challenge;
    std::vector<uint8_t> aidBytes;
    if ((authContext != kAuthContextSim && authContext != kAuthContextAka) ||
        !base64Decode(authData, &challenge) || challenge.empty() || challenge.size() > 255 ||
        !hexToBytes(aid, &aidBytes) || aidBytes.size() > 16) {
        done(RadioError::INVALID_ARGUMENTS, {});
        return ScopedAStatus::ok();
    }
    if (aidBytes.empty()) {
        std::lock_guard<std::mutex> lock(mLock);
        aidBytes = findAppId(mAppIds, kUsimAid);
        if (aidBytes.empty()) aidBytes = kUsimAid;
    }
    const uint8_t p2 = static_cast<uint8_t>(authContext);
    openChannel(aidBytes, 0x00, [this, done, p2, challenge](RadioError err, int channel,
                                                           std::vector<uint8_t> /*select*/) {
        if (err != RadioError::NONE) {
            done(err, {});
            return;
        }
        std::vector<uint8_t> apdu = {channelClass(0x00, channel), 0x88, 0x00, p2,
                                     static_cast<uint8_t>(challenge.size())};
        apdu.insert(apdu.end(), challenge.begin(), challenge.end());
        apdu.push_back(0x00);
        exchangeApdu(std::move(apdu), [this, done, channel](RadioError err, int sw1, int sw2,
                                                            std::vector<uint8_t> response) {
            sim::IccIoResult result{};
            result.sw1 = sw1;
            result.sw2 = sw2;
            result.simResponse = base64Encode(response);
            closeChannel(channel, [done, err, result](RadioError /*closeErr*/) {
                done(err, result);
            });
        });
    });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::sendEnvelopeWithStatus(int32_t serial, const std::string& contents) {
    XmmRadioBridge::instance().submit(
            kReqStkEnvelopeWithStatus, contents.c_str(), contents.size() + 1,
            [this, serial](RadioError err, const void* data, size_t len) {
                sim::IccIoResult result{};
                if (err == RadioError::NONE && data && len >= sizeof(ril_sim_apdu_response)) {
                    const auto* reply = static_cast<const ril_sim_apdu_response*>(data);
                    result.sw1 = reply->sw1;
                    result.sw2 = reply->sw2;
                    result.simResponse = bytesToHex(reply->data, reply->length);
                }
                if (auto resp = getResponse()) {
                    resp->sendEnvelopeWithStatusResponse(makeResp(serial, err), result);
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::setAllowedCarriers(int32_t serial,
                                           const sim::CarrierRestrictions& /*carriers*/,
                                           sim::SimLockMultiSimPolicy /*multiSimPolicy*/) {
    if (auto resp = getResponse()) {
        resp->setAllowedCarriersResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::setCarrierInfoForImsiEncryption(
        int32_t serial, const sim::ImsiEncryptionInfo& /*imsiEncryptionInfo*/) {
    if (auto resp = getResponse()) {
        resp->setCarrierInfoForImsiEncryptionResponse(
                makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::setCdmaSubscriptionSource(int32_t serial,
                                                  sim::CdmaSubscriptionSource /*cdmaSub*/) {
    if (auto resp = getResponse()) {
        resp->setCdmaSubscriptionSourceResponse(
                makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::supplySimDepersonalization(int32_t serial, sim::PersoSubstate persoType,
                                                   const std::string& controlKey) {
    const char* args[1] = {controlKey.c_str()};
    XmmRadioBridge::instance().submit(
            kReqNetworkDeperso, args, sizeof(args),
            [this, serial, persoType](RadioError err, const void* data, size_t len) {
                if (auto resp = getResponse()) {
                    resp->supplySimDepersonalizationResponse(makeResp(serial, err), persoType,
                                                             extractRetries(data, len));
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioSim::updateSimPhonebookRecords(
        int32_t serial, const sim::PhonebookRecordInfo& /*recordInfo*/) {
    if (auto resp = getResponse()) {
        resp->updateSimPhonebookRecordsResponse(
                makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), 0);
    }
    return ScopedAStatus::ok();
}

}  // namespace aidl::android::hardware::radio::xmm6262
