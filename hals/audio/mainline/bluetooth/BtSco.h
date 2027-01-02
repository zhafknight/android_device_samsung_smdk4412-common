/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <functional>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>

#include <aidl/android/hardware/audio/core/BnBluetooth.h>
#include <android-base/logging.h>

#include "../../../bluetooth/ScoI2s.h"
#include "alsa/AlsaPcm.h"
#include "routing/DeviceInventory.h"

namespace aidl::android::hardware::audio::core::mainline::bluetooth {

// UCM modifier that declares the codec's hardware Bluetooth SCO PCM (e.g. AIF3)
// and optional clock-provider PCM (e.g. AIF2 on WM1811).
inline constexpr const char* kBtScoModifier = "Bluetooth SCO";

// Manages the hardware Bluetooth SCO digital audio link (e.g. WM1811 AIF3 and
// its shared AIF2 clock source) outside circuit-switched cellular calls.
// During a cellular call VoiceCall takes exclusive ownership of the shared
// codec links so the modem can drive AIF2 directly.
class BtSco {
  public:
    using ConfigCallback = std::function<void(bool wideband, bool nrec_enabled)>;

    // Returns nullptr when the primary card has no hardware BT SCO PCM.
    static std::shared_ptr<BtSco> Create(std::shared_ptr<routing::DeviceInventory> inventory) {
        ucm::UcmManager* ucm = inventory->UcmForCard(inventory->primary_card());
        if (ucm == nullptr) return nullptr;
        const auto bt_pcm = ucm->GetValue(std::string("PlaybackPCM/") + kBtScoModifier);
        if (!bt_pcm.has_value()) return nullptr;
        std::string clock_pcm =
                ucm->GetValue(std::string("ClockPCM/") + kBtScoModifier).value_or("");
        if (clock_pcm.empty()) {
            clock_pcm = ucm->GetValue("PlaybackPCM/Voice Call").value_or("");
        }
        LOG(INFO) << "BtSco: hardware SCO link ready (bt_pcm=" << *bt_pcm
                  << ", clock_pcm=" << (clock_pcm.empty() ? "none" : clock_pcm) << ")";
        return std::make_shared<BtSco>(ucm, *bt_pcm, std::move(clock_pcm));
    }

    BtSco(ucm::UcmManager* ucm, std::string bt_pcm, std::string clock_pcm)
        : ucm_(ucm), bt_pcm_(std::move(bt_pcm)), clock_pcm_(std::move(clock_pcm)) {
        sco_config_.isEnabled = ::aidl::android::media::audio::common::Boolean{false};
        sco_config_.isNrecEnabled = ::aidl::android::media::audio::common::Boolean{true};
        sco_config_.mode = IBluetooth::ScoConfig::Mode::SCO;
        hfp_config_.isEnabled = ::aidl::android::media::audio::common::Boolean{false};
        hfp_config_.sampleRate = ::aidl::android::media::audio::common::Int{8000};
        hfp_config_.volume =
                ::aidl::android::media::audio::common::Float{IBluetooth::HfpConfig::VOLUME_MAX};
    }

    ~BtSco() {
        std::lock_guard guard(lock_);
        CloseLinkLocked();
    }

    void SetConfigCallback(ConfigCallback callback) {
        std::lock_guard guard(lock_);
        on_config_changed_ = std::move(callback);
    }

    bool sco_enabled() const {
        std::lock_guard guard(lock_);
        return sco_enabled_;
    }

    bool wideband() const {
        std::lock_guard guard(lock_);
        return wideband_;
    }

    bool nrec_enabled() const {
        std::lock_guard guard(lock_);
        return nrec_enabled_;
    }

    ndk::ScopedAStatus SetScoConfig(const IBluetooth::ScoConfig& in_config,
                                    IBluetooth::ScoConfig* out_config) {
        ConfigCallback cb;
        bool wideband = false;
        bool nrec = true;
        bool notify = false;
        {
            std::lock_guard guard(lock_);
            if (in_config.isEnabled.has_value()) {
                sco_config_.isEnabled = in_config.isEnabled;
                sco_enabled_ = in_config.isEnabled->value;
            }
            if (in_config.isNrecEnabled.has_value()) {
                sco_config_.isNrecEnabled = in_config.isNrecEnabled;
                if (nrec_enabled_ != in_config.isNrecEnabled->value) {
                    nrec_enabled_ = in_config.isNrecEnabled->value;
                    notify = true;
                }
            }
            if (in_config.mode != IBluetooth::ScoConfig::Mode::UNSPECIFIED) {
                if (in_config.mode == IBluetooth::ScoConfig::Mode::SCO_SWB) {
                    LOG(WARNING) << "BtSco: SWB requested, clamping to SCO_WB";
                }
                sco_config_.mode = in_config.mode;
                const bool wb = in_config.mode != IBluetooth::ScoConfig::Mode::SCO;
                if (wideband_ != wb) {
                    wideband_ = wb;
                    notify = true;
                }
            }
            if (in_config.debugName.has_value()) {
                sco_config_.debugName = in_config.debugName;
            }
            *out_config = sco_config_;
            LOG(INFO) << "BtSco::SetScoConfig: enabled=" << sco_enabled_
                      << " wb=" << wideband_ << " nrec=" << nrec_enabled_
                      << " in_call=" << in_call_
                      << " streams=" << active_streams_;
            UpdateLinkLocked();
            if (notify && on_config_changed_) {
                cb = on_config_changed_;
                wideband = wideband_;
                nrec = nrec_enabled_;
            }
        }
        if (cb) cb(wideband, nrec);
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus SetHfpConfig(const IBluetooth::HfpConfig& in_config,
                                    IBluetooth::HfpConfig* out_config) {
        if (in_config.sampleRate.has_value() && in_config.sampleRate->value <= 0) {
            return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        }
        if (in_config.volume.has_value() &&
            (in_config.volume->value < IBluetooth::HfpConfig::VOLUME_MIN ||
             in_config.volume->value > IBluetooth::HfpConfig::VOLUME_MAX)) {
            return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        }
        std::lock_guard guard(lock_);
        if (in_config.isEnabled.has_value()) hfp_config_.isEnabled = in_config.isEnabled;
        if (in_config.sampleRate.has_value()) hfp_config_.sampleRate = in_config.sampleRate;
        if (in_config.volume.has_value()) hfp_config_.volume = in_config.volume;
        *out_config = hfp_config_;
        return ndk::ScopedAStatus::ok();
    }

    void AcquireStream() {
        std::lock_guard guard(lock_);
        ++active_streams_;
        UpdateLinkLocked();
    }

    void ReleaseStream() {
        std::lock_guard guard(lock_);
        if (active_streams_ > 0) --active_streams_;
        UpdateLinkLocked();
    }

    // Called by VoiceCall outside its own lock before starting / after stopping
    // a circuit-switched call so shared AIF2/AIF3 PCMs never collide.
    void SetInCall(bool in_call) {
        std::lock_guard guard(lock_);
        if (in_call_ == in_call) return;
        in_call_ = in_call;
        UpdateLinkLocked();
    }

    std::string Dump() const {
        std::lock_guard guard(lock_);
        std::ostringstream os;
        os << "BtSco: bt_pcm=" << bt_pcm_
           << " clock_pcm=" << (clock_pcm_.empty() ? "none" : clock_pcm_)
           << " enabled=" << sco_enabled_ << " wideband=" << wideband_
           << " nrec=" << nrec_enabled_ << " streams=" << active_streams_
           << " in_call=" << in_call_
           << " link=" << (open_rate_ != 0 ? "up" : "down") << " rate=" << open_rate_ << "\n";
        return os.str();
    }

  private:
    void CloseLinkLocked() {
        bt_dl_.reset();
        bt_ul_.reset();
        clock_dl_.reset();
        clock_ul_.reset();
        if (modifier_enabled_) {
            ucm_->DisableModifier(kBtScoModifier);
            modifier_enabled_ = false;
        }
        open_rate_ = 0;
    }

    void UpdateLinkLocked() {
        const bool want_link = !in_call_ && (sco_enabled_ || active_streams_ > 0);
        const unsigned int want_rate = ::samsung::exynos4::ScoI2sRate(wideband_);

        if (!want_link) {
            if (open_rate_ != 0) {
                LOG(INFO) << "BtSco: stopping hardware SCO link";
                CloseLinkLocked();
            }
            return;
        }
        if (open_rate_ == want_rate) return;

        CloseLinkLocked();

        const alsa::PcmConfig config{.format = SND_PCM_FORMAT_S16_LE,
                                     .channels = 2,
                                     .rate = want_rate,
                                     .period_frames = 1024,
                                     .buffer_frames = 2048};
        LOG(INFO) << "BtSco: starting hardware SCO link at " << want_rate << " Hz";
        if (ucm_ != nullptr) {
            if (ucm_->EnableModifier(kBtScoModifier) < 0) {
                LOG(ERROR) << "BtSco: cannot set up the SCO clock";
                return;
            }
            modifier_enabled_ = true;
        }
        if (!clock_pcm_.empty()) {
            clock_dl_ = alsa::Pcm::OpenStrict(clock_pcm_, SND_PCM_STREAM_PLAYBACK, config, nullptr);
            clock_ul_ = alsa::Pcm::OpenStrict(clock_pcm_, SND_PCM_STREAM_CAPTURE, config, nullptr);
        }
        bt_dl_ = alsa::Pcm::OpenStrict(bt_pcm_, SND_PCM_STREAM_PLAYBACK, config, nullptr);
        bt_ul_ = alsa::Pcm::OpenStrict(bt_pcm_, SND_PCM_STREAM_CAPTURE, config, nullptr);
        if (bt_dl_ && bt_ul_ && (clock_pcm_.empty() || (clock_dl_ && clock_ul_))) {
            open_rate_ = want_rate;
        } else {
            LOG(ERROR) << "BtSco: failed to open hardware SCO PCM " << bt_pcm_;
            CloseLinkLocked();
        }
    }

    ucm::UcmManager* const ucm_;
    const std::string bt_pcm_;
    const std::string clock_pcm_;

    mutable std::mutex lock_;
    IBluetooth::ScoConfig sco_config_;
    IBluetooth::HfpConfig hfp_config_;
    bool sco_enabled_ = false;
    bool wideband_ = false;
    bool nrec_enabled_ = true;
    int active_streams_ = 0;
    bool in_call_ = false;
    bool modifier_enabled_ = false;
    unsigned int open_rate_ = 0;
    std::unique_ptr<alsa::Pcm> clock_dl_;
    std::unique_ptr<alsa::Pcm> clock_ul_;
    std::unique_ptr<alsa::Pcm> bt_dl_;
    std::unique_ptr<alsa::Pcm> bt_ul_;
    ConfigCallback on_config_changed_;
};

class Bluetooth final : public BnBluetooth {
  public:
    explicit Bluetooth(std::shared_ptr<BtSco> sco) : sco_(std::move(sco)) {}

  private:
    ndk::ScopedAStatus setScoConfig(const ScoConfig& in_config, ScoConfig* _aidl_return) override {
        return sco_->SetScoConfig(in_config, _aidl_return);
    }

    ndk::ScopedAStatus setHfpConfig(const HfpConfig& in_config, HfpConfig* _aidl_return) override {
        return sco_->SetHfpConfig(in_config, _aidl_return);
    }

    const std::shared_ptr<BtSco> sco_;
};

}  // namespace aidl::android::hardware::audio::core::mainline::bluetooth
