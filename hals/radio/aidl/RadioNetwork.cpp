#define LOG_TAG "radio-service.xmm6262"

#include "RadioNetwork.h"
#include "XmmRadioBridge.h"
#include "legacy_ril_abi.h"
#include "ril_handlers.h"

#include <aidl/android/hardware/radio/RadioAccessFamily.h>
#include <aidl/android/hardware/radio/RadioTechnology.h>
#include <android-base/logging.h>
#include <algorithm>
#include <chrono>
#include <climits>
#include <cstdlib>
#include <cstring>

namespace aidl::android::hardware::radio::xmm6262 {

namespace {
constexpr int kReqNetworkDeperso = 8;
constexpr int kReqSignalStrength = 19;
constexpr int kReqVoiceRegState = 20;
constexpr int kReqDataRegState = 21;
constexpr int kReqOperator = 22;
constexpr int kReqChangeBarringPwd = 44;
constexpr int kReqQueryNetworkSelectionMode = 45;
constexpr int kReqSetNetworkSelectionAuto = 46;
constexpr int kReqSetNetworkSelectionManual = 47;
constexpr int kReqAvailableNetworks = 48;
constexpr int kReqSetBandMode = 65;
constexpr int kReqQueryAvailableBandMode = 66;
constexpr int kReqSetPreferredNetworkType = 73;
constexpr int kReqGetPreferredNetworkType = 74;
constexpr int kReqVoiceRadioTech = 108;
constexpr int kReqGetCellInfoList = 109;
constexpr int kReqSetCellInfoListRate = 110;
constexpr int kReqSetUnsolRespFilter = 141;
constexpr int kReqNetworkScan = 142;

constexpr int32_t kRafGsm =
        static_cast<int32_t>(RadioAccessFamily::GSM) |
        static_cast<int32_t>(RadioAccessFamily::GPRS) |
        static_cast<int32_t>(RadioAccessFamily::EDGE);
constexpr int32_t kRafWcdma =
        static_cast<int32_t>(RadioAccessFamily::UMTS) |
        static_cast<int32_t>(RadioAccessFamily::HSDPA) |
        static_cast<int32_t>(RadioAccessFamily::HSUPA) |
        static_cast<int32_t>(RadioAccessFamily::HSPA) |
        static_cast<int32_t>(RadioAccessFamily::HSPAP);

int32_t legacyPrefNetTypeToRaf(int prefType) {
    switch (prefType) {
        case 1:  // GSM_ONLY
            return kRafGsm;
        case 2:  // WCDMA_ONLY
            return kRafWcdma;
        default:  // WCDMA_PREF / GSM_UMTS / GLOBAL
            return kRafGsm | kRafWcdma;
    }
}

int rafToLegacyPrefNetType(int32_t bitmap) {
    bool hasGsm = (bitmap & kRafGsm) != 0;
    bool hasWcdma = (bitmap & kRafWcdma) != 0;
    if (hasGsm && !hasWcdma) return 1;
    if (hasWcdma && !hasGsm) return 2;
    return 0;  // GSM/WCDMA preferred
}

bool isWcdmaRat(RadioTechnology rat) {
    return rat == RadioTechnology::UMTS || rat == RadioTechnology::HSDPA ||
           rat == RadioTechnology::HSUPA || rat == RadioTechnology::HSPA ||
           rat == RadioTechnology::HSPAP;
}

network::SignalStrength convertSignalStrength(const void* data, size_t len,
                                              RadioTechnology activeRat) {
    network::SignalStrength ss{};
    ss.gsm.signalStrength = 99;
    ss.gsm.bitErrorRate = 99;
    ss.gsm.timingAdvance = INT_MAX;
    ss.wcdma.signalStrength = 99;
    ss.wcdma.bitErrorRate = 99;
    ss.wcdma.rscp = 255;
    ss.wcdma.ecno = 255;
    ss.cdma.dbm = INT_MAX;
    ss.cdma.ecio = INT_MAX;
    ss.evdo.dbm = INT_MAX;
    ss.evdo.ecio = INT_MAX;
    ss.evdo.signalNoiseRatio = INT_MAX;
    ss.lte.signalStrength = 99;
    ss.lte.rsrp = INT_MAX;
    ss.lte.rsrq = INT_MAX;
    ss.lte.rssnr = INT_MAX;
    ss.lte.cqi = INT_MAX;
    ss.lte.timingAdvance = INT_MAX;
    ss.tdscdma.signalStrength = 99;
    ss.tdscdma.bitErrorRate = 99;
    ss.tdscdma.rscp = 255;
    ss.nr.ssRsrp = INT_MAX;
    ss.nr.ssRsrq = INT_MAX;
    ss.nr.ssSinr = INT_MAX;
    ss.nr.csiRsrp = INT_MAX;
    ss.nr.csiRsrq = INT_MAX;
    ss.nr.csiSinr = INT_MAX;

    if (data && len >= sizeof(RECON_RIL_SignalStrength_v10)) {
        const auto* src = static_cast<const RECON_RIL_SignalStrength_v10*>(data);
        if (isWcdmaRat(activeRat)) {
            ss.wcdma.signalStrength = src->GW_SignalStrength.signalStrength;
            ss.wcdma.bitErrorRate = src->GW_SignalStrength.bitErrorRate;
            if (src->GW_SignalStrength.signalStrength >= 0 &&
                src->GW_SignalStrength.signalStrength <= 31) {
                int dbm = -113 + 2 * src->GW_SignalStrength.signalStrength;
                ss.wcdma.rscp = dbm + 120;
            }
        } else {
            ss.gsm.signalStrength = src->GW_SignalStrength.signalStrength;
            ss.gsm.bitErrorRate = src->GW_SignalStrength.bitErrorRate;
        }
    }
    return ss;
}

void splitPlmn(const std::string& numeric, std::string& mcc, std::string& mnc) {
    if (numeric.size() >= 5) {
        mcc = numeric.substr(0, 3);
        mnc = numeric.substr(3);
    }
}
}  // namespace

std::shared_ptr<network::IRadioNetworkResponse> RadioNetwork::getResponse() const {
    std::lock_guard<std::mutex> lock(mLock);
    return mResponse;
}

std::shared_ptr<network::IRadioNetworkIndication> RadioNetwork::getIndication() const {
    std::lock_guard<std::mutex> lock(mLock);
    return mIndication;
}

void RadioNetwork::notifyNetworkStateChanged() {
    if (auto ind = getIndication()) {
        ind->networkStateChanged(RadioIndicationType::UNSOLICITED);
    }
}

void RadioNetwork::notifySignalStrength(const void* data, size_t len) {
    RadioTechnology rat;
    std::shared_ptr<network::IRadioNetworkIndication> ind;
    {
        std::lock_guard<std::mutex> lock(mLock);
        rat = mActiveRat;
        ind = mIndication;
    }
    if (ind) {
        ind->currentSignalStrength(RadioIndicationType::UNSOLICITED,
                                   convertSignalStrength(data, len, rat));
    }
}

void RadioNetwork::notifyNitzTime(const void* data, size_t len) {
    if (auto ind = getIndication(); ind && data && len > 0) {
        std::string nitz(static_cast<const char*>(data),
                         strnlen(static_cast<const char*>(data), len));
        auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now().time_since_epoch())
                             .count();
        ind->nitzTimeReceived(RadioIndicationType::UNSOLICITED, nitz, nowMs, 0);
    }
}

void RadioNetwork::notifyVoiceRadioTech(const void* data, size_t len) {
    if (data && len >= sizeof(int)) {
        auto rat = static_cast<RadioTechnology>(*static_cast<const int*>(data));
        std::shared_ptr<network::IRadioNetworkIndication> ind;
        {
            std::lock_guard<std::mutex> lock(mLock);
            if (rat != RadioTechnology::UNKNOWN) mActiveRat = rat;
            ind = mIndication;
        }
        if (ind) {
            ind->voiceRadioTechChanged(RadioIndicationType::UNSOLICITED, rat);
        }
    }
}

void RadioNetwork::notifySuppSvc(const void* data, size_t len) {
    if (auto ind = getIndication(); ind && data && len >= sizeof(RECON_RIL_SuppSvcNotification)) {
        const auto* src = static_cast<const RECON_RIL_SuppSvcNotification*>(data);
        network::SuppSvcNotification n{};
        n.isMT = (src->notificationType != 0);
        n.code = src->code;
        n.index = src->index;
        n.type = src->type;
        if (src->number) n.number = src->number;
        ind->suppSvcNotify(RadioIndicationType::UNSOLICITED, n);
    }
}

network::RegStateResult RadioNetwork::parseRegState(const void* data, size_t len, bool /*isData*/) {
    network::RegStateResult res{};
    res.regState = network::RegState::NOT_REG_MT_NOT_SEARCHING_OP;
    res.rat = RadioTechnology::UNKNOWN;
    res.reasonForDenial = network::RegistrationFailCause::NONE;

    if (!data || len < 4 * sizeof(const char*)) {
        return res;
    }
    auto* strs = static_cast<const char* const*>(data);
    size_t count = len / sizeof(const char*);

    int status = strs[0] ? atoi(strs[0]) : 0;
    int lac = strs[1] ? static_cast<int>(strtoul(strs[1], nullptr, 16)) : INT_MAX;
    int cid = strs[2] ? static_cast<int>(strtoul(strs[2], nullptr, 16)) : INT_MAX;
    int ratInt = strs[3] ? atoi(strs[3]) : 0;

    res.regState = static_cast<network::RegState>(status);
    res.rat = static_cast<RadioTechnology>(ratInt);
    if (count > 13 && strs[13]) {
        res.reasonForDenial = static_cast<network::RegistrationFailCause>(atoi(strs[13]));
    }

    std::string plmn, opLong, opShort;
    {
        std::lock_guard<std::mutex> lock(mLock);
        if (res.rat != RadioTechnology::UNKNOWN) mActiveRat = res.rat;
        plmn = mCachedPlmn;
        opLong = mCachedOpLong;
        opShort = mCachedOpShort;
    }
    if (status == 1 || status == 5) {
        res.registeredPlmn = plmn;
    }

    std::string mcc, mnc;
    splitPlmn(plmn, mcc, mnc);
    network::OperatorInfo op{};
    op.alphaLong = opLong;
    op.alphaShort = opShort;
    op.operatorNumeric = plmn;

    if (isWcdmaRat(res.rat)) {
        network::CellIdentityWcdma w{};
        w.mcc = mcc;
        w.mnc = mnc;
        w.lac = lac;
        w.cid = cid;
        w.psc = INT_MAX;
        w.uarfcn = INT_MAX;
        w.operatorNames = op;
        res.cellIdentity.set<network::CellIdentity::Tag::wcdma>(std::move(w));
    } else if (res.rat != RadioTechnology::UNKNOWN || (lac != INT_MAX && cid != INT_MAX)) {
        network::CellIdentityGsm g{};
        g.mcc = mcc;
        g.mnc = mnc;
        g.lac = lac;
        g.cid = cid;
        g.arfcn = INT_MAX;
        g.bsic = -1;
        g.operatorNames = op;
        res.cellIdentity.set<network::CellIdentity::Tag::gsm>(std::move(g));
    }
    return res;
}

ScopedAStatus RadioNetwork::setResponseFunctions(
        const std::shared_ptr<network::IRadioNetworkResponse>& response,
        const std::shared_ptr<network::IRadioNetworkIndication>& indication) {
    std::lock_guard<std::mutex> lock(mLock);
    mResponse = response;
    mIndication = indication;
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::responseAcknowledgement() {
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::getVoiceRegistrationState(int32_t serial) {
    XmmRadioBridge::instance().submitVoid(
            kReqVoiceRegState, [this, serial](RadioError err, const void* data, size_t len) {
                auto res = (err == RadioError::NONE) ? parseRegState(data, len, false)
                                                     : network::RegStateResult{};
                if (auto resp = getResponse()) {
                    resp->getVoiceRegistrationStateResponse(makeResp(serial, err), res);
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::getDataRegistrationState(int32_t serial) {
    XmmRadioBridge::instance().submitVoid(
            kReqDataRegState, [this, serial](RadioError err, const void* data, size_t len) {
                auto res = (err == RadioError::NONE) ? parseRegState(data, len, true)
                                                     : network::RegStateResult{};
                if (auto resp = getResponse()) {
                    resp->getDataRegistrationStateResponse(makeResp(serial, err), res);
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::getOperator(int32_t serial) {
    XmmRadioBridge::instance().submitVoid(
            kReqOperator, [this, serial](RadioError err, const void* data, size_t len) {
                std::string longName, shortName, numeric;
                if (err == RadioError::NONE && data && len >= 3 * sizeof(const char*)) {
                    auto* strs = static_cast<const char* const*>(data);
                    if (strs[0]) longName = strs[0];
                    if (strs[1]) shortName = strs[1];
                    if (strs[2]) numeric = strs[2];
                    std::lock_guard<std::mutex> lock(mLock);
                    mCachedOpLong = longName;
                    mCachedOpShort = shortName;
                    mCachedPlmn = numeric;
                }
                if (auto resp = getResponse()) {
                    resp->getOperatorResponse(makeResp(serial, err), longName, shortName, numeric);
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::getSignalStrength(int32_t serial) {
    XmmRadioBridge::instance().submitVoid(
            kReqSignalStrength, [this, serial](RadioError err, const void* data, size_t len) {
                RadioTechnology rat;
                {
                    std::lock_guard<std::mutex> lock(mLock);
                    rat = mActiveRat;
                }
                auto ss = convertSignalStrength(err == RadioError::NONE ? data : nullptr, len, rat);
                if (auto resp = getResponse()) {
                    resp->getSignalStrengthResponse(makeResp(serial, err), ss);
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::getVoiceRadioTechnology(int32_t serial) {
    XmmRadioBridge::instance().submitVoid(
            kReqVoiceRadioTech, [this, serial](RadioError err, const void* data, size_t len) {
                auto rat = RadioTechnology::UNKNOWN;
                if (err == RadioError::NONE && data && len >= sizeof(int)) {
                    rat = static_cast<RadioTechnology>(*static_cast<const int*>(data));
                }
                if (auto resp = getResponse()) {
                    resp->getVoiceRadioTechnologyResponse(makeResp(serial, err), rat);
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::getCellInfoList(int32_t serial) {
    XmmRadioBridge::instance().submitVoid(
            kReqGetCellInfoList, [this, serial](RadioError err, const void* data, size_t len) {
                std::vector<network::CellInfo> out;
                if (err == RadioError::NONE && data && len >= sizeof(RECON_RIL_CellInfo_v12)) {
                    size_t count = len / sizeof(RECON_RIL_CellInfo_v12);
                    const auto* src = static_cast<const RECON_RIL_CellInfo_v12*>(data);
                    for (size_t i = 0; i < count; ++i) {
                        network::CellInfo ci{};
                        ci.registered = (src[i].registered != 0);
                        ci.connectionStatus = ci.registered
                                                      ? network::CellConnectionStatus::PRIMARY_SERVING
                                                      : network::CellConnectionStatus::NONE;
                        if (src[i].cellInfoType == RECON_RIL_CELL_INFO_TYPE_GSM) {
                            network::CellInfoGsm g{};
                            if (src[i].CellInfo.gsm.cellIdentityGsm.mcc >= 0 &&
                                src[i].CellInfo.gsm.cellIdentityGsm.mcc != INT_MAX) {
                                char b[8];
                                snprintf(b, sizeof(b), "%03d",
                                         src[i].CellInfo.gsm.cellIdentityGsm.mcc);
                                g.cellIdentityGsm.mcc = b;
                            }
                            if (src[i].CellInfo.gsm.cellIdentityGsm.mnc >= 0 &&
                                src[i].CellInfo.gsm.cellIdentityGsm.mnc != INT_MAX) {
                                char b[8];
                                snprintf(b, sizeof(b), "%02d",
                                         src[i].CellInfo.gsm.cellIdentityGsm.mnc);
                                g.cellIdentityGsm.mnc = b;
                            }
                            g.cellIdentityGsm.lac = src[i].CellInfo.gsm.cellIdentityGsm.lac;
                            g.cellIdentityGsm.cid = src[i].CellInfo.gsm.cellIdentityGsm.cid;
                            g.cellIdentityGsm.arfcn = src[i].CellInfo.gsm.cellIdentityGsm.arfcn;
                            g.cellIdentityGsm.bsic =
                                    static_cast<int8_t>(src[i].CellInfo.gsm.cellIdentityGsm.bsic);
                            g.signalStrengthGsm.signalStrength =
                                    src[i].CellInfo.gsm.signalStrengthGsm.signalStrength;
                            g.signalStrengthGsm.bitErrorRate =
                                    src[i].CellInfo.gsm.signalStrengthGsm.bitErrorRate;
                            g.signalStrengthGsm.timingAdvance =
                                    src[i].CellInfo.gsm.signalStrengthGsm.timingAdvance;
                            ci.ratSpecificInfo.set<network::CellInfoRatSpecificInfo::Tag::gsm>(
                                    std::move(g));
                            out.push_back(std::move(ci));
                        } else if (src[i].cellInfoType == RECON_RIL_CELL_INFO_TYPE_WCDMA) {
                            network::CellInfoWcdma w{};
                            if (src[i].CellInfo.wcdma.cellIdentityWcdma.mcc >= 0 &&
                                src[i].CellInfo.wcdma.cellIdentityWcdma.mcc != INT_MAX) {
                                char b[8];
                                snprintf(b, sizeof(b), "%03d",
                                         src[i].CellInfo.wcdma.cellIdentityWcdma.mcc);
                                w.cellIdentityWcdma.mcc = b;
                            }
                            if (src[i].CellInfo.wcdma.cellIdentityWcdma.mnc >= 0 &&
                                src[i].CellInfo.wcdma.cellIdentityWcdma.mnc != INT_MAX) {
                                char b[8];
                                snprintf(b, sizeof(b), "%02d",
                                         src[i].CellInfo.wcdma.cellIdentityWcdma.mnc);
                                w.cellIdentityWcdma.mnc = b;
                            }
                            w.cellIdentityWcdma.lac = src[i].CellInfo.wcdma.cellIdentityWcdma.lac;
                            w.cellIdentityWcdma.cid = src[i].CellInfo.wcdma.cellIdentityWcdma.cid;
                            w.cellIdentityWcdma.psc = src[i].CellInfo.wcdma.cellIdentityWcdma.psc;
                            w.cellIdentityWcdma.uarfcn =
                                    src[i].CellInfo.wcdma.cellIdentityWcdma.uarfcn;
                            w.signalStrengthWcdma.signalStrength =
                                    src[i].CellInfo.wcdma.signalStrengthWcdma.signalStrength;
                            w.signalStrengthWcdma.bitErrorRate =
                                    src[i].CellInfo.wcdma.signalStrengthWcdma.bitErrorRate;
                            w.signalStrengthWcdma.rscp = 255;
                            w.signalStrengthWcdma.ecno = 255;
                            ci.ratSpecificInfo.set<network::CellInfoRatSpecificInfo::Tag::wcdma>(
                                    std::move(w));
                            out.push_back(std::move(ci));
                        }
                    }
                }
                if (auto resp = getResponse()) {
                    resp->getCellInfoListResponse(makeResp(serial, err), out);
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::getNetworkSelectionMode(int32_t serial) {
    XmmRadioBridge::instance().submitVoid(
            kReqQueryNetworkSelectionMode,
            [this, serial](RadioError err, const void* data, size_t len) {
                bool manual = false;
                if (err == RadioError::NONE && data && len >= sizeof(int)) {
                    manual = (*static_cast<const int*>(data) == 1);
                }
                if (auto resp = getResponse()) {
                    resp->getNetworkSelectionModeResponse(makeResp(serial, err), manual);
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::setNetworkSelectionModeAutomatic(int32_t serial) {
    XmmRadioBridge::instance().submitVoid(
            kReqSetNetworkSelectionAuto,
            [this, serial](RadioError err, const void* /*data*/, size_t /*len*/) {
                if (auto resp = getResponse()) {
                    resp->setNetworkSelectionModeAutomaticResponse(makeResp(serial, err));
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::setNetworkSelectionModeManual(int32_t serial,
                                                          const std::string& operatorNumeric,
                                                          AccessNetwork /*ran*/) {
    XmmRadioBridge::instance().submit(
            kReqSetNetworkSelectionManual, operatorNumeric.c_str(), operatorNumeric.size() + 1,
            [this, serial](RadioError err, const void* /*data*/, size_t /*len*/) {
                if (auto resp = getResponse()) {
                    resp->setNetworkSelectionModeManualResponse(makeResp(serial, err));
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::getAvailableNetworks(int32_t serial) {
    XmmRadioBridge::instance().submitVoid(
            kReqAvailableNetworks, [this, serial](RadioError err, const void* data, size_t len) {
                std::vector<network::OperatorInfo> out;
                if (err == RadioError::NONE && data && len >= 4 * sizeof(const char*)) {
                    size_t entries = len / (4 * sizeof(const char*));
                    auto* strs = static_cast<const char* const*>(data);
                    out.reserve(entries);
                    for (size_t i = 0; i < entries; ++i) {
                        network::OperatorInfo op{};
                        if (strs[i * 4 + 0]) op.alphaLong = strs[i * 4 + 0];
                        if (strs[i * 4 + 1]) op.alphaShort = strs[i * 4 + 1];
                        if (strs[i * 4 + 2]) op.operatorNumeric = strs[i * 4 + 2];
                        const char* st = strs[i * 4 + 3];
                        if (st && strcmp(st, "available") == 0)
                            op.status = network::OperatorInfo::STATUS_AVAILABLE;
                        else if (st && strcmp(st, "current") == 0)
                            op.status = network::OperatorInfo::STATUS_CURRENT;
                        else if (st && strcmp(st, "forbidden") == 0)
                            op.status = network::OperatorInfo::STATUS_FORBIDDEN;
                        else
                            op.status = network::OperatorInfo::STATUS_UNKNOWN;
                        out.push_back(std::move(op));
                    }
                }
                if (auto resp = getResponse()) {
                    resp->getAvailableNetworksResponse(makeResp(serial, err), out);
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::getAvailableBandModes(int32_t serial) {
    XmmRadioBridge::instance().submitVoid(
            kReqQueryAvailableBandMode,
            [this, serial](RadioError err, const void* data, size_t len) {
                std::vector<network::RadioBandMode> modes;
                if (err == RadioError::NONE && data && len >= sizeof(int)) {
                    modes.push_back(
                            static_cast<network::RadioBandMode>(*static_cast<const int*>(data)));
                }
                if (auto resp = getResponse()) {
                    resp->getAvailableBandModesResponse(makeResp(serial, err), modes);
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::setBandMode(int32_t serial, network::RadioBandMode mode) {
    int m = static_cast<int>(mode);
    XmmRadioBridge::instance().submit(
            kReqSetBandMode, &m, sizeof(m),
            [this, serial](RadioError err, const void* /*data*/, size_t /*len*/) {
                if (auto resp = getResponse()) {
                    resp->setBandModeResponse(makeResp(serial, err));
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::getAllowedNetworkTypesBitmap(int32_t serial) {
    XmmRadioBridge::instance().submitVoid(
            kReqGetPreferredNetworkType,
            [this, serial](RadioError err, const void* data, size_t len) {
                int32_t bitmap = kRafGsm | kRafWcdma;
                if (err == RadioError::NONE && data && len >= sizeof(int)) {
                    int pref = *static_cast<const int*>(data);
                    mLastPrefNetType.store(pref);
                    bitmap = legacyPrefNetTypeToRaf(pref);
                }
                if (auto resp = getResponse()) {
                    resp->getAllowedNetworkTypesBitmapResponse(makeResp(serial, err), bitmap);
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::setAllowedNetworkTypesBitmap(int32_t serial,
                                                         int32_t networkTypeBitmap) {
    int pref = rafToLegacyPrefNetType(networkTypeBitmap);
    int prev = mLastPrefNetType.exchange(pref);
    if (auto resp = getResponse()) {
        resp->setAllowedNetworkTypesBitmapResponse(makeResp(serial, RadioError::NONE));
    }
    if (prev == pref) {
        return ScopedAStatus::ok();
    }
    XmmRadioBridge::instance().submit(
            kReqSetPreferredNetworkType, &pref, sizeof(pref),
            [this, pref](RadioError err, const void* /*data*/, size_t /*len*/) {
                if (err != RadioError::NONE) {
                    LOG(WARNING) << "setAllowedNetworkTypesBitmap(pref=" << pref
                                 << ") modem error=" << static_cast<int>(err);
                    mLastPrefNetType.store(-1);
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::setBarringPassword(int32_t serial, const std::string& facility,
                                               const std::string& oldPassword,
                                               const std::string& newPassword) {
    const char* args[3] = {facility.c_str(), oldPassword.c_str(), newPassword.c_str()};
    XmmRadioBridge::instance().submit(
            kReqChangeBarringPwd, args, sizeof(args),
            [this, serial](RadioError err, const void* /*data*/, size_t /*len*/) {
                if (auto resp = getResponse()) {
                    resp->setBarringPasswordResponse(makeResp(serial, err));
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::supplyNetworkDepersonalization(int32_t serial,
                                                           const std::string& netPin) {
    const char* args[1] = {netPin.c_str()};
    XmmRadioBridge::instance().submit(
            kReqNetworkDeperso, args, sizeof(args),
            [this, serial](RadioError err, const void* data, size_t len) {
                int retries = (data && len >= sizeof(int)) ? *static_cast<const int*>(data) : -1;
                if (auto resp = getResponse()) {
                    resp->supplyNetworkDepersonalizationResponse(makeResp(serial, err), retries);
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::setIndicationFilter(int32_t serial, int32_t indicationFilter) {
    XmmRadioBridge::instance().submit(
            kReqSetUnsolRespFilter, &indicationFilter, sizeof(indicationFilter),
            [this, serial](RadioError err, const void* /*data*/, size_t /*len*/) {
                if (auto resp = getResponse()) {
                    resp->setIndicationFilterResponse(makeResp(serial, err));
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::setCellInfoListRate(int32_t serial, int32_t rate) {
    XmmRadioBridge::instance().submit(
            kReqSetCellInfoListRate, &rate, sizeof(rate),
            [this, serial](RadioError err, const void* /*data*/, size_t /*len*/) {
                if (auto resp = getResponse()) {
                    resp->setCellInfoListRateResponse(makeResp(serial, err));
                }
            });
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::setLocationUpdates(int32_t serial, bool /*enable*/) {
    if (auto resp = getResponse()) resp->setLocationUpdatesResponse(makeResp(serial));
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::setSuppServiceNotifications(int32_t serial, bool /*enable*/) {
    if (auto resp = getResponse()) resp->setSuppServiceNotificationsResponse(makeResp(serial));
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::setSignalStrengthReportingCriteria(
        int32_t serial, const std::vector<network::SignalThresholdInfo>& /*infos*/) {
    if (auto resp = getResponse()) resp->setSignalStrengthReportingCriteriaResponse(makeResp(serial));
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::setLinkCapacityReportingCriteria(
        int32_t serial, int32_t, int32_t, int32_t, const std::vector<int32_t>&,
        const std::vector<int32_t>&, AccessNetwork) {
    if (auto resp = getResponse()) resp->setLinkCapacityReportingCriteriaResponse(makeResp(serial));
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::getUsageSetting(int32_t serial) {
    network::UsageSetting s;
    {
        std::lock_guard<std::mutex> lock(mLock);
        s = mUsageSetting;
    }
    if (auto resp = getResponse()) resp->getUsageSettingResponse(makeResp(serial), s);
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::setUsageSetting(int32_t serial, network::UsageSetting usageSetting) {
    {
        std::lock_guard<std::mutex> lock(mLock);
        mUsageSetting = usageSetting;
    }
    if (auto resp = getResponse()) resp->setUsageSettingResponse(makeResp(serial));
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::getBarringInfo(int32_t serial) {
    if (auto resp = getResponse()) {
        resp->getBarringInfoResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), {}, {});
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::getImsRegistrationState(int32_t serial) {
    if (auto resp = getResponse()) {
        resp->getImsRegistrationStateResponse(makeResp(serial), false,
                                              RadioTechnologyFamily::THREE_GPP);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::getCdmaRoamingPreference(int32_t serial) {
    if (auto resp = getResponse()) {
        resp->getCdmaRoamingPreferenceResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED),
                                               network::CdmaRoamingType::HOME_NETWORK);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::setCdmaRoamingPreference(int32_t serial, network::CdmaRoamingType) {
    if (auto resp = getResponse()) {
        resp->setCdmaRoamingPreferenceResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::getSystemSelectionChannels(int32_t serial) {
    if (auto resp = getResponse()) {
        resp->getSystemSelectionChannelsResponse(
                makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), {});
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::setSystemSelectionChannels(
        int32_t serial, bool, const std::vector<network::RadioAccessSpecifier>&) {
    if (auto resp = getResponse()) {
        resp->setSystemSelectionChannelsResponse(
                makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::startNetworkScan(int32_t serial,
                                             const network::NetworkScanRequest& request) {
    bool gsm = request.specifiers.empty();
    bool umts = gsm;
    for (const auto& specifier : request.specifiers) {
        gsm |= specifier.accessNetwork == AccessNetwork::GERAN;
        umts |= specifier.accessNetwork == AccessNetwork::UTRAN;
    }
    RadioError err = RadioError::NONE;
    if (request.type != network::NetworkScanRequest::SCAN_TYPE_ONE_SHOT) {
        err = RadioError::REQUEST_NOT_SUPPORTED;
    } else if (!gsm && !umts) {
        err = RadioError::INVALID_ARGUMENTS;
    } else if (mScanRunning.exchange(true)) {
        err = RadioError::DEVICE_IN_USE;
    }
    if (auto resp = getResponse()) {
        resp->startNetworkScanResponse(makeResp(serial, err));
    }
    if (err != RadioError::NONE) return ScopedAStatus::ok();

    mScanReported = true;
    XmmRadioBridge::instance().submitVoid(
            kReqNetworkScan, [this, gsm, umts, plmns = request.mccMncs](
                                     RadioError err, const void* data, size_t len) {
                network::NetworkScanResult result{};
                result.status = network::NetworkScanResult::SCAN_STATUS_COMPLETE;
                result.error = err;
                size_t count = err == RadioError::NONE && data ? len / sizeof(ril_scan_entry) : 0;
                const auto* entries = static_cast<const ril_scan_entry*>(data);
                for (size_t i = 0; i < count; ++i) {
                    const ril_scan_entry& entry = entries[i];
                    const std::string plmn = entry.numeric;
                    const bool isUmts =
                            entry.technology == static_cast<int>(RadioTechnology::UMTS);
                    if (plmn.size() < 5 || !(isUmts ? umts : gsm)) continue;
                    if (!plmns.empty() &&
                        std::find(plmns.begin(), plmns.end(), plmn) == plmns.end()) {
                        continue;
                    }
                    result.networkInfos.push_back(
                            makeScanCell(plmn, entry.status, isUmts));
                }
                mScanRunning = false;
                if (!mScanReported.exchange(false)) return;
                if (auto ind = getIndication()) {
                    ind->networkScanResult(RadioIndicationType::UNSOLICITED, result);
                }
            });
    return ScopedAStatus::ok();
}

network::CellInfo RadioNetwork::makeScanCell(const std::string& plmn, int status, bool umts) {
    network::OperatorInfo names{};
    names.operatorNumeric = plmn;
    names.status = status;
    {
        std::lock_guard<std::mutex> lock(mLock);
        if (plmn == mCachedPlmn) {
            names.alphaLong = mCachedOpLong;
            names.alphaShort = mCachedOpShort;
        }
    }
    network::CellInfo cell{};
    cell.registered = status == network::OperatorInfo::STATUS_CURRENT;
    cell.connectionStatus = cell.registered ? network::CellConnectionStatus::PRIMARY_SERVING
                                            : network::CellConnectionStatus::NONE;
    if (umts) {
        network::CellInfoWcdma wcdma{};
        auto& id = wcdma.cellIdentityWcdma;
        id.mcc = plmn.substr(0, 3);
        id.mnc = plmn.substr(3);
        id.lac = id.cid = id.psc = id.uarfcn = INT_MAX;
        id.operatorNames = names;
        wcdma.signalStrengthWcdma.signalStrength = 99;
        wcdma.signalStrengthWcdma.bitErrorRate = 99;
        wcdma.signalStrengthWcdma.rscp = INT_MAX;
        wcdma.signalStrengthWcdma.ecno = INT_MAX;
        cell.ratSpecificInfo.set<network::CellInfoRatSpecificInfo::Tag::wcdma>(std::move(wcdma));
    } else {
        network::CellInfoGsm gsm{};
        auto& id = gsm.cellIdentityGsm;
        id.mcc = plmn.substr(0, 3);
        id.mnc = plmn.substr(3);
        id.lac = id.cid = id.arfcn = INT_MAX;
        id.bsic = static_cast<int8_t>(0xFF);
        id.operatorNames = names;
        gsm.signalStrengthGsm.signalStrength = 99;
        gsm.signalStrengthGsm.bitErrorRate = 99;
        gsm.signalStrengthGsm.timingAdvance = INT_MAX;
        cell.ratSpecificInfo.set<network::CellInfoRatSpecificInfo::Tag::gsm>(std::move(gsm));
    }
    return cell;
}

ScopedAStatus RadioNetwork::stopNetworkScan(int32_t serial) {
    /* The modem cannot abort a PLMN search; its result is dropped instead. */
    mScanReported = false;
    if (auto resp = getResponse()) {
        resp->stopNetworkScanResponse(makeResp(serial));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::isNrDualConnectivityEnabled(int32_t serial) {
    if (auto resp = getResponse()) {
        resp->isNrDualConnectivityEnabledResponse(
                makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), false);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::setNrDualConnectivityState(int32_t serial,
                                                       network::NrDualConnectivityState) {
    if (auto resp = getResponse()) {
        resp->setNrDualConnectivityStateResponse(
                makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::setEmergencyMode(int32_t serial, network::EmergencyMode) {
    if (auto resp = getResponse()) {
        resp->setEmergencyModeResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), {});
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::triggerEmergencyNetworkScan(
        int32_t serial, const network::EmergencyNetworkScanTrigger&) {
    if (auto resp = getResponse()) {
        resp->triggerEmergencyNetworkScanResponse(
                makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::cancelEmergencyNetworkScan(int32_t serial, bool) {
    if (auto resp = getResponse()) {
        resp->cancelEmergencyNetworkScanResponse(
                makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::exitEmergencyMode(int32_t serial) {
    if (auto resp = getResponse()) {
        resp->exitEmergencyModeResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::isN1ModeEnabled(int32_t serial) {
    if (auto resp = getResponse()) {
        resp->isN1ModeEnabledResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), false);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::setN1ModeEnabled(int32_t serial, bool) {
    if (auto resp = getResponse()) {
        resp->setN1ModeEnabledResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::setNullCipherAndIntegrityEnabled(int32_t serial, bool) {
    if (auto resp = getResponse()) {
        resp->setNullCipherAndIntegrityEnabledResponse(
                makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::isNullCipherAndIntegrityEnabled(int32_t serial) {
    if (auto resp = getResponse()) {
        resp->isNullCipherAndIntegrityEnabledResponse(
                makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), false);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::isCellularIdentifierTransparencyEnabled(int32_t serial) {
    if (auto resp = getResponse()) {
        resp->isCellularIdentifierTransparencyEnabledResponse(
                makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), false);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::setCellularIdentifierTransparencyEnabled(int32_t serial, bool) {
    if (auto resp = getResponse()) {
        resp->setCellularIdentifierTransparencyEnabledResponse(
                makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::setSecurityAlgorithmsUpdatedEnabled(int32_t serial, bool) {
    if (auto resp = getResponse()) {
        resp->setSecurityAlgorithmsUpdatedEnabledResponse(
                makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::isSecurityAlgorithmsUpdatedEnabled(int32_t serial) {
    if (auto resp = getResponse()) {
        resp->isSecurityAlgorithmsUpdatedEnabledResponse(
                makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), false);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::setSatellitePlmn(int32_t serial, const std::vector<std::string>&,
                                             const std::vector<std::string>&) {
    if (auto resp = getResponse()) {
        resp->setSatellitePlmnResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::setSatelliteEnabledForCarrier(int32_t serial, bool) {
    if (auto resp = getResponse()) {
        resp->setSatelliteEnabledForCarrierResponse(
                makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::isSatelliteEnabledForCarrier(int32_t serial) {
    if (auto resp = getResponse()) {
        resp->isSatelliteEnabledForCarrierResponse(
                makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), false);
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::getSupportedNetworkAlertCategories(int32_t serial) {
    if (auto resp = getResponse()) {
        resp->getSupportedNetworkAlertCategoriesResponse(
                makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED), {});
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::setSatelliteNetworkInfo(int32_t serial,
                                                    const network::SatelliteNetworkInfo&) {
    if (auto resp = getResponse()) {
        resp->setSatelliteNetworkInfoResponse(makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::enablePrioritizedNetworkScan(
        int32_t serial, const network::PrioritizedNetworkScanRequest&) {
    if (auto resp = getResponse()) {
        resp->enablePrioritizedNetworkScanResponse(
                makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

ScopedAStatus RadioNetwork::disablePrioritizedNetworkScan(int32_t serial) {
    if (auto resp = getResponse()) {
        resp->disablePrioritizedNetworkScanResponse(
                makeResp(serial, RadioError::REQUEST_NOT_SUPPORTED));
    }
    return ScopedAStatus::ok();
}

}  // namespace aidl::android::hardware::radio::xmm6262
