#pragma once

#include <aidl/android/hardware/radio/RadioTechnology.h>
#include <aidl/android/hardware/radio/network/BnRadioNetwork.h>
#include <atomic>
#include <cstddef>
#include <memory>
#include <mutex>
#include <string>

namespace aidl::android::hardware::radio::xmm6262 {

using ::ndk::ScopedAStatus;

class RadioNetwork : public network::BnRadioNetwork {
  public:
    ScopedAStatus cancelEmergencyNetworkScan(int32_t serial, bool resetScan) override;
    ScopedAStatus disablePrioritizedNetworkScan(int32_t serial) override;
    ScopedAStatus enablePrioritizedNetworkScan(
            int32_t serial, const network::PrioritizedNetworkScanRequest& scanRequest) override;
    ScopedAStatus exitEmergencyMode(int32_t serial) override;
    ScopedAStatus getAllowedNetworkTypesBitmap(int32_t serial) override;
    ScopedAStatus getAvailableBandModes(int32_t serial) override;
    ScopedAStatus getAvailableNetworks(int32_t serial) override;
    ScopedAStatus getBarringInfo(int32_t serial) override;
    ScopedAStatus getCdmaRoamingPreference(int32_t serial) override;
    ScopedAStatus getCellInfoList(int32_t serial) override;
    ScopedAStatus getDataRegistrationState(int32_t serial) override;
    ScopedAStatus getImsRegistrationState(int32_t serial) override;
    ScopedAStatus getNetworkSelectionMode(int32_t serial) override;
    ScopedAStatus getOperator(int32_t serial) override;
    ScopedAStatus getSignalStrength(int32_t serial) override;
    ScopedAStatus getSupportedNetworkAlertCategories(int32_t serial) override;
    ScopedAStatus getSystemSelectionChannels(int32_t serial) override;
    ScopedAStatus getUsageSetting(int32_t serial) override;
    ScopedAStatus getVoiceRadioTechnology(int32_t serial) override;
    ScopedAStatus getVoiceRegistrationState(int32_t serial) override;
    ScopedAStatus isCellularIdentifierTransparencyEnabled(int32_t serial) override;
    ScopedAStatus isN1ModeEnabled(int32_t serial) override;
    ScopedAStatus isNrDualConnectivityEnabled(int32_t serial) override;
    ScopedAStatus isNullCipherAndIntegrityEnabled(int32_t serial) override;
    ScopedAStatus isSatelliteEnabledForCarrier(int32_t serial) override;
    ScopedAStatus isSecurityAlgorithmsUpdatedEnabled(int32_t serial) override;
    ScopedAStatus responseAcknowledgement() override;
    ScopedAStatus setAllowedNetworkTypesBitmap(int32_t serial, int32_t networkTypeBitmap) override;
    ScopedAStatus setBandMode(int32_t serial, network::RadioBandMode mode) override;
    ScopedAStatus setBarringPassword(int32_t serial, const std::string& facility,
                                     const std::string& oldPassword,
                                     const std::string& newPassword) override;
    ScopedAStatus setCdmaRoamingPreference(int32_t serial,
                                           network::CdmaRoamingType type) override;
    ScopedAStatus setCellInfoListRate(int32_t serial, int32_t rate) override;
    ScopedAStatus setCellularIdentifierTransparencyEnabled(int32_t serial, bool enabled) override;
    ScopedAStatus setEmergencyMode(int32_t serial, network::EmergencyMode emergencyMode) override;
    ScopedAStatus setIndicationFilter(int32_t serial, int32_t indicationFilter) override;
    ScopedAStatus setLinkCapacityReportingCriteria(
            int32_t serial, int32_t hysteresisMs, int32_t hysteresisDlKbps,
            int32_t hysteresisUlKbps, const std::vector<int32_t>& thresholdsDownlinkKbps,
            const std::vector<int32_t>& thresholdsUplinkKbps, AccessNetwork accessNetwork) override;
    ScopedAStatus setLocationUpdates(int32_t serial, bool enable) override;
    ScopedAStatus setN1ModeEnabled(int32_t serial, bool enable) override;
    ScopedAStatus setNetworkSelectionModeAutomatic(int32_t serial) override;
    ScopedAStatus setNetworkSelectionModeManual(int32_t serial, const std::string& operatorNumeric,
                                                AccessNetwork ran) override;
    ScopedAStatus setNrDualConnectivityState(int32_t serial,
                                             network::NrDualConnectivityState nrSt) override;
    ScopedAStatus setNullCipherAndIntegrityEnabled(int32_t serial, bool enabled) override;
    ScopedAStatus setResponseFunctions(
            const std::shared_ptr<network::IRadioNetworkResponse>& response,
            const std::shared_ptr<network::IRadioNetworkIndication>& indication) override;
    ScopedAStatus setSatelliteEnabledForCarrier(int32_t serial, bool satelliteEnabled) override;
    ScopedAStatus setSatelliteNetworkInfo(
            int32_t serial, const network::SatelliteNetworkInfo& satelliteNetworkInfo) override;
    ScopedAStatus setSatellitePlmn(int32_t serial,
                                   const std::vector<std::string>& carrierPlmnArray,
                                   const std::vector<std::string>& allSatellitePlmnArray) override;
    ScopedAStatus setSecurityAlgorithmsUpdatedEnabled(int32_t serial, bool enabled) override;
    ScopedAStatus setSignalStrengthReportingCriteria(
            int32_t serial,
            const std::vector<network::SignalThresholdInfo>& signalThresholdInfos) override;
    ScopedAStatus setSuppServiceNotifications(int32_t serial, bool enable) override;
    ScopedAStatus setSystemSelectionChannels(
            int32_t serial, bool specifyChannels,
            const std::vector<network::RadioAccessSpecifier>& specifiers) override;
    ScopedAStatus setUsageSetting(int32_t serial, network::UsageSetting usageSetting) override;
    ScopedAStatus startNetworkScan(int32_t serial,
                                   const network::NetworkScanRequest& request) override;
    ScopedAStatus stopNetworkScan(int32_t serial) override;
    ScopedAStatus supplyNetworkDepersonalization(int32_t serial,
                                                 const std::string& netPin) override;
    ScopedAStatus triggerEmergencyNetworkScan(
            int32_t serial, const network::EmergencyNetworkScanTrigger& scanTrigger) override;

    void notifyNetworkStateChanged();
    void notifySignalStrength(const void* data, size_t len);
    void notifyNitzTime(const void* data, size_t len);
    void notifyVoiceRadioTech(const void* data, size_t len);
    void notifySuppSvc(const void* data, size_t len);

  private:
    std::shared_ptr<network::IRadioNetworkResponse> getResponse() const;
    std::shared_ptr<network::IRadioNetworkIndication> getIndication() const;
    network::CellInfo makeScanCell(const std::string& plmn, int status, bool umts);
    network::RegStateResult parseRegState(const void* data, size_t len, bool isData);

    mutable std::mutex mLock;
    std::shared_ptr<network::IRadioNetworkResponse> mResponse;
    std::shared_ptr<network::IRadioNetworkIndication> mIndication;
    std::string mCachedPlmn;
    std::string mCachedOpLong;
    std::string mCachedOpShort;
    RadioTechnology mActiveRat = RadioTechnology::UNKNOWN;
    network::UsageSetting mUsageSetting = network::UsageSetting::VOICE_CENTRIC;
    std::atomic<int> mLastPrefNetType{-1};
    std::atomic<bool> mScanRunning{false};
    std::atomic<bool> mScanReported{false};
};

}  // namespace aidl::android::hardware::radio::xmm6262
