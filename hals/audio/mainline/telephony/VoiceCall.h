/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <sys/socket.h>
#include <sys/un.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <aidl/android/hardware/audio/core/BnTelephony.h>
#include <android-base/file.h>
#include <android-base/logging.h>
#include <android-base/properties.h>
#include <android-base/unique_fd.h>

#include "alsa/AlsaPcm.h"
#include "bluetooth/BtSco.h"
#include "routing/DeviceInventory.h"
#include "routing/RoutingController.h"

namespace aidl::android::hardware::audio::core::mainline::telephony {

// UCM modifiers that connect the modem's audio interface to the codec.
inline constexpr const char* kVoiceCallModifier = "Voice Call";
inline constexpr const char* kVoiceCallBtModifier = "Voice Call Bluetooth";
// Diagnostic only. SCO setup may precede both RINGTONE and IN_CALL.
inline constexpr const char* kVoiceScoRateProp = "vendor.audio.voice.sco_rate";

// Client of the radio HAL's sound control socket (OEM_FUNC_SOUND requests).
class ModemSoundClient {
  public:
    enum AudioPath : uint8_t {
        kPathHeadset = 0x02,
        kPathBluetooth = 0x04,
        kPathSpeaker = 0x06,
        kPathHeadphones = 0x07,
        kPathBluetoothNoNr = 0x08,
    };
    enum SoundType : uint8_t {
        kTypeSpeaker = 0x11,
        kTypeHeadset = 0x31,
        kTypeBluetooth = 0x41,
    };

    bool Connect() {
        static constexpr char kName[] = "Multiclient";
        ::android::base::unique_fd fd(socket(AF_LOCAL, SOCK_STREAM | SOCK_CLOEXEC, 0));
        sockaddr_un addr{};
        addr.sun_family = AF_LOCAL;
        memcpy(addr.sun_path + 1, kName, sizeof(kName) - 1);
        const socklen_t length = offsetof(sockaddr_un, sun_path) + sizeof(kName);
        if (fd < 0 || connect(fd, reinterpret_cast<sockaddr*>(&addr), length) < 0) {
            PLOG(ERROR) << "Can not reach the radio HAL";
            return false;
        }
        fd_ = std::move(fd);
        return true;
    }
    int fd() const { return fd_.get(); }
    void Shutdown() {
        if (fd_ >= 0) shutdown(fd_, SHUT_RDWR);
    }
    void Close() { fd_.reset(); }

    int32_t SetVolume(SoundType type, uint8_t level) { return Send(0x03, {type, level}); }
    int32_t SetPath(AudioPath path) { return Send(0x05, {path, 0}); }
    int32_t SetClock(bool on) { return Send(0x0a, {static_cast<uint8_t>(on)}); }
    int32_t SetMute(bool mute) { return Send(0x0b, {static_cast<uint8_t>(mute)}); }

  private:
    int32_t Send(uint8_t command, const std::vector<uint8_t>& args) {
        if (fd_ < 0) return 0;
        const uint32_t raw_size = 4 + args.size();
        const uint32_t record = 12 + ((raw_size + 3) & ~3u);
        std::vector<uint8_t> out(4 + record);
        out[2] = record >> 8;
        out[3] = record;
        const int32_t token = ++token_;
        const int32_t header[] = {59 /*RIL_REQUEST_OEM_HOOK_RAW*/, token,
                                  static_cast<int32_t>(raw_size)};
        memcpy(&out[4], header, sizeof(header));
        out[16] = 0x08;
        out[17] = command;
        out[19] = raw_size;
        std::copy(args.begin(), args.end(), out.begin() + 20);
        if (send(fd_, out.data(), out.size(), MSG_NOSIGNAL) != static_cast<ssize_t>(out.size())) {
            PLOG(ERROR) << "Sound command " << static_cast<int>(command) << " failed";
            return 0;
        }
        return token;
    }

    ::android::base::unique_fd fd_;
    int32_t token_ = 0;
};

// Connects the modem to the codec for the duration of a circuit switched
// call. The voice data never passes through the CPU: the call PCM is only
// opened to configure and power the codec side of the link.
class VoiceCall {
  public:
    // Returns nullptr when the primary card can not carry voice calls.
    static std::shared_ptr<VoiceCall> Create(std::shared_ptr<routing::DeviceInventory> inventory,
                                             std::shared_ptr<routing::RoutingController> routing,
                                             std::shared_ptr<bluetooth::BtSco> bt_sco = nullptr) {
        ucm::UcmManager* ucm = inventory->UcmForCard(inventory->primary_card());
        if (ucm == nullptr) return nullptr;
        const auto pcm = ucm->GetValue(std::string("PlaybackPCM/") + kVoiceCallModifier);
        if (!pcm.has_value()) return nullptr;
        std::string bt_pcm =
                ucm->GetValue(std::string("PlaybackPCM/") + bluetooth::kBtScoModifier).value_or("");
        const bool has_bt_modifier =
                ucm->GetValue(std::string("PlaybackPCM/") + kVoiceCallBtModifier).has_value();
        auto call = std::make_shared<VoiceCall>(std::move(inventory), std::move(routing),
                                                std::move(bt_sco), ucm, *pcm, std::move(bt_pcm),
                                                has_bt_modifier);
        if (call->bt_sco_ != nullptr) {
            std::weak_ptr<VoiceCall> weak_call = call;
            call->bt_sco_->SetConfigCallback([weak_call](bool wideband, bool nrec) {
                if (auto self = weak_call.lock()) self->OnBtScoConfigChanged(wideband, nrec);
            });
        }
        return call;
    }

    VoiceCall(std::shared_ptr<routing::DeviceInventory> inventory,
              std::shared_ptr<routing::RoutingController> routing,
              std::shared_ptr<bluetooth::BtSco> bt_sco, ucm::UcmManager* ucm, std::string pcm_name,
              std::string bt_pcm_name, bool has_bt_modifier)
        : inventory_(std::move(inventory)),
          routing_(std::move(routing)),
          bt_sco_(std::move(bt_sco)),
          ucm_(ucm),
          pcm_name_(std::move(pcm_name)),
          bt_pcm_name_(std::move(bt_pcm_name)),
          has_bt_modifier_(has_bt_modifier),
          has_modem_(::samsung::exynos4::HasVoiceModem()) {
        ::android::base::SetProperty(kVoiceScoRateProp, "");
    }
    ~VoiceCall() { SetAudioMode(::aidl::android::media::audio::common::AudioMode::NORMAL); }

    void SetAudioMode(::aidl::android::media::audio::common::AudioMode mode) {
        using AudioMode = ::aidl::android::media::audio::common::AudioMode;
        std::lock_guard mode_guard(mode_lock_);
        const bool want_in_call = mode == AudioMode::IN_CALL;
        const bool want_ringing = has_modem_ && mode == AudioMode::RINGTONE;

        if (want_in_call) {
            if (!in_call_) {
                if (bt_sco_ != nullptr) {
                    bt_sco_->SetInCall(true);
                }
                {
                    std::lock_guard guard(lock_);
                    ringing_ = false;
                    in_call_ = true;
                    wideband_ = false;
                    clock_synced_ = false;
                    clock_retry_pending_ = false;
                    clock_retries_ = 0;
                    clock_token_ = 0;
                    if (bt_sco_ != nullptr) {
                        bt_wideband_ = bt_sco_->wideband();
                        bt_nrec_ = bt_sco_->nrec_enabled();
                        if (output_ == nullptr && bt_sco_->sco_enabled()) {
                            output_ = FindByRole(routing::DeviceRole::kBtScoHeadset);
                        }
                    }
                    PublishScoRateLocked();
                    if (modem_.Connect()) {
                        reader_ = std::thread([this, fd = modem_.fd()] { Read(fd); });
                        clock_worker_ = std::thread([this] { ClockWorker(); });
                    }
                    Route();
                    StartLink();
                    SendVolume();
                    modem_.SetMute(mic_muted_);
                }
                LOG(INFO) << "Voice call started";
            }
            return;
        }

        if (in_call_) {
            {
                std::lock_guard guard(lock_);
                in_call_ = false;
                ringing_ = want_ringing;
                clock_retry_pending_ = false;
                clock_token_ = 0;
                clock_cv_.notify_all();
                PublishScoRateLocked();
                StopLink();
                DisableModifier();
                ReleaseRoute();
                modem_.Shutdown();
            }
            if (clock_worker_.joinable()) clock_worker_.join();
            if (reader_.joinable()) reader_.join();
            modem_.Close();
            if (bt_sco_ != nullptr) {
                bt_sco_->SetInCall(false);
            }
            LOG(INFO) << "Voice call ended";
            return;
        }

        bool changed = false;
        {
            std::lock_guard guard(lock_);
            if (ringing_ != want_ringing) {
                ringing_ = want_ringing;
                PublishScoRateLocked();
                changed = true;
            }
        }
        if (changed) {
            LOG(INFO) << "Voice call ringing=" << want_ringing;
        }
    }

    void SetOutput(const ::aidl::android::media::audio::common::AudioDevice& device) {
        std::lock_guard guard(lock_);
        const routing::Endpoint* endpoint = inventory_->FindByDevice(device);
        if (endpoint == nullptr || endpoint->card != ucm_->card_index()) endpoint = nullptr;
        if (endpoint == output_) return;
        const bool was_bt = IsBtOutput(active_output_);
        output_ = endpoint;
        if (!in_call_) return;
        const bool now_bt = IsBtOutput(output_);
        if (was_bt != now_bt) {
            StopLink();
            Route();
            PublishScoRateLocked();
            StartLink();
        } else {
            Route();
        }
        SendVolume();
    }

    void OnBtScoConfigChanged(bool wideband, bool nrec) {
        std::lock_guard guard(lock_);
        const bool nrec_changed = bt_nrec_ != nrec;
        bt_wideband_ = wideband;
        bt_nrec_ = nrec;
        if (!in_call_ || !IsBtOutput(active_output_)) return;
        if (nrec_changed) SendBtAudioPathLocked();
    }

    void SetVolume(float volume) {
        std::lock_guard guard(lock_);
        volume_ = volume;
        if (in_call_) SendVolume();
    }

    void SetMicMute(bool mute) {
        std::lock_guard guard(lock_);
        mic_muted_ = mute;
        if (in_call_) modem_.SetMute(mute);
    }

    std::string Dump() const {
        std::lock_guard guard(lock_);
        std::string text = "VoiceCall: pcm=" + pcm_name_ + " has_modem=" +
                           std::to_string(has_modem_) + " ringing=" + std::to_string(ringing_) +
                           " in_call=" + std::to_string(in_call_);
        if (in_call_) {
            text += std::string(" output=\"") + (active_output_ ? active_output_->name : "none") +
                    "\" input=\"" + (active_input_ ? active_input_->name : "none") +
                    "\" modifier=\"" + active_modifier_ +
                    "\" wideband=" + std::to_string(wideband_) +
                    " bt_wideband=" + std::to_string(bt_wideband_) +
                    " rate=" + std::to_string(LinkRateHzLocked(IsBtOutput(active_output_))) +
                    " clock_synced=" + std::to_string(clock_synced_) +
                    " link=" + (downlink_ && uplink_ ? "up" : "down") +
                    " bt_link=" + (bt_downlink_ && bt_uplink_ ? "up" : "down") +
                    " modem=" + (modem_.fd() >= 0 ? "connected" : "unreachable");
        }
        return text + " volume=" + std::to_string(volume_) + "\n";
    }

  private:
    static bool IsBtOutput(const routing::Endpoint* endpoint) {
        return endpoint != nullptr && routing::IsBtScoRole(endpoint->role);
    }

    const routing::Endpoint* FindByRole(routing::DeviceRole role) const {
        for (const auto& endpoint : inventory_->endpoints()) {
            if (endpoint.role == role && endpoint.card == ucm_->card_index()) return &endpoint;
        }
        return nullptr;
    }

    void SetModifier(const std::string& modifier) {
        if (active_modifier_ == modifier) return;
        DisableModifier();
        if (!modifier.empty()) {
            if (ucm_->EnableModifier(modifier) < 0) {
                LOG(ERROR) << "Failed to enable call route " << modifier;
                return;
            }
            active_modifier_ = modifier;
        }
    }

    void DisableModifier() {
        if (active_modifier_.empty()) return;
        ucm_->DisableModifier(active_modifier_);
        active_modifier_.clear();
    }

    unsigned int LinkRateHzLocked(bool bt) const {
        return bt ? ::samsung::exynos4::ScoI2sRate(bt_wideband_) : (wideband_ ? 16000u : 8000u);
    }

    void PublishScoRateLocked() {
        const char* value = "";
        if (in_call_) {
            const bool bt = IsBtOutput(active_output_ != nullptr ? active_output_ : output_);
            value = LinkRateHzLocked(bt) == 16000u ? "16000" : "8000";
        } else if (ringing_) {
            value = "8000";
        }
        if (!::android::base::SetProperty(kVoiceScoRateProp, value)) {
            LOG(WARNING) << "Failed to set " << kVoiceScoRateProp << " to '" << value << "'";
        }
    }

    void SendBtAudioPathLocked() {
        // Use the standard XMM6262 Bluetooth paths for the 8 kHz bus.
        const auto path = bt_nrec_ ? ModemSoundClient::kPathBluetooth
                                   : ModemSoundClient::kPathBluetoothNoNr;
        LOG(INFO) << "Voice call BT path=" << static_cast<int>(path)
                  << " headset_wb=" << bt_wideband_ << " I2S=" << LinkRateHzLocked(true);
        modem_.SetPath(path);
    }

    void SendCurrentAudioPathLocked() {
        if (IsBtOutput(active_output_)) {
            SendBtAudioPathLocked();
            return;
        }
        ModemSoundClient::AudioPath path = ModemSoundClient::kPathSpeaker;
        if (active_output_ != nullptr && active_output_->role == routing::DeviceRole::kHeadset) {
            path = ModemSoundClient::kPathHeadset;
        } else if (active_output_ != nullptr &&
                   active_output_->role == routing::DeviceRole::kHeadphones) {
            path = ModemSoundClient::kPathHeadphones;
        }
        modem_.SetPath(path);
    }

    void Route() {
        const routing::Endpoint* output =
                output_ != nullptr ? output_ : FindByRole(routing::DeviceRole::kSpeaker);
        const bool bt = IsBtOutput(output);
        const routing::Endpoint* input = nullptr;
        if (!bt) {
            if (output != nullptr && output->role == routing::DeviceRole::kHeadset) {
                input = FindByRole(routing::DeviceRole::kHeadsetMic);
            }
            if (input == nullptr) input = FindByRole(routing::DeviceRole::kMic);
        }
        if (output != nullptr) routing_->Acquire(*output);
        if (input != nullptr) routing_->Acquire(*input);
        ReleaseRoute();
        active_output_ = output;
        active_input_ = input;

        SetModifier((bt && has_bt_modifier_) ? kVoiceCallBtModifier : kVoiceCallModifier);
        SendCurrentAudioPathLocked();
    }

    void ReleaseRoute() {
        if (active_output_ != nullptr) routing_->Release(*active_output_);
        if (active_input_ != nullptr) routing_->Release(*active_input_);
        active_output_ = active_input_ = nullptr;
    }

    void OpenPcmsLocked() {
        const bool bt = IsBtOutput(active_output_);
        const unsigned int rate = LinkRateHzLocked(bt);
        const alsa::PcmConfig config{.format = SND_PCM_FORMAT_S16_LE,
                                     .channels = 2,
                                     .rate = rate,
                                     .period_frames = 1024,
                                     .buffer_frames = 2048};
        downlink_ = alsa::Pcm::OpenStrict(pcm_name_, SND_PCM_STREAM_PLAYBACK, config, nullptr);
        uplink_ = alsa::Pcm::OpenStrict(pcm_name_, SND_PCM_STREAM_CAPTURE, config, nullptr);
        if (bt && !bt_pcm_name_.empty()) {
            bt_downlink_ =
                    alsa::Pcm::OpenStrict(bt_pcm_name_, SND_PCM_STREAM_PLAYBACK, config, nullptr);
            bt_uplink_ =
                    alsa::Pcm::OpenStrict(bt_pcm_name_, SND_PCM_STREAM_CAPTURE, config, nullptr);
        }
        if (!downlink_ || !uplink_ || (bt && (!bt_downlink_ || !bt_uplink_))) {
            LOG(ERROR) << "Incomplete voice link at " << rate << " Hz, BT=" << bt;
            ClosePcmsLocked();
        }
    }

    void ClosePcmsLocked() {
        bt_downlink_.reset();
        bt_uplink_.reset();
        downlink_.reset();
        uplink_.reset();
    }

    void StartLink() {
        clock_synced_ = false;
        clock_retry_pending_ = false;
        clock_retries_ = 0;
        clock_token_ = modem_.SetClock(true);
        OpenPcmsLocked();
    }

    void StopLink() {
        clock_synced_ = false;
        clock_retry_pending_ = false;
        clock_token_ = 0;
        modem_.SetClock(false);
        ClosePcmsLocked();
    }

    void SendVolume() {
        ModemSoundClient::SoundType type = ModemSoundClient::kTypeHeadset;
        if (IsBtOutput(active_output_)) {
            type = ModemSoundClient::kTypeBluetooth;
        } else if (active_output_ == nullptr ||
                   active_output_->role == routing::DeviceRole::kSpeaker) {
            type = ModemSoundClient::kTypeSpeaker;
        }
        modem_.SetVolume(type,
                         static_cast<uint8_t>(std::lround(std::clamp(volume_, 0.0f, 1.0f) * 5)));
    }

    void SetWideband(bool wideband) {
        std::lock_guard guard(lock_);
        if (!in_call_ || wideband == wideband_) return;
        LOG(INFO) << "Voice call cellular network is " << (wideband ? "wideband" : "narrowband");
        wideband_ = wideband;
        PublishScoRateLocked();
        if (!IsBtOutput(active_output_)) {
            StopLink();
            StartLink();
        }
    }

    void ClockWorker() {
        std::unique_lock guard(lock_);
        while (in_call_) {
            if (!clock_retry_pending_) {
                clock_cv_.wait(guard, [this] { return !in_call_ || clock_retry_pending_; });
                continue;
            }
            if (clock_cv_.wait_for(guard, std::chrono::milliseconds(250),
                                   [this] { return !in_call_; })) {
                break;
            }
            if (!in_call_ || !clock_retry_pending_) continue;
            clock_retry_pending_ = false;
            clock_token_ = modem_.SetClock(true);
        }
    }

    void Read(int fd) {
        for (;;) {
            uint8_t prefix[4];
            if (!::android::base::ReadFully(fd, prefix, sizeof(prefix))) return;
            const size_t size = prefix[2] << 8 | prefix[3];
            if (prefix[0] != 0 || prefix[1] != 0 || size < 12 || size > 0x2000) return;
            std::vector<uint8_t> record(size);
            if (!::android::base::ReadFully(fd, record.data(), size)) return;
            int32_t header[3];
            memcpy(header, record.data(), sizeof(header));
            if (header[0] == 0) {
                std::lock_guard guard(lock_);
                if (!in_call_) continue;
                if (header[2] != 0) {
                    if (clock_token_ != 0 && header[1] == clock_token_) {
                        if (clock_retries_ == 0) {
                            LOG(INFO) << "Modem voice clock not active yet (err=" << header[2]
                                      << "), retrying until call is ACTIVE";
                        }
                        ++clock_retries_;
                        clock_retry_pending_ = true;
                        clock_cv_.notify_all();
                    } else {
                        LOG(WARNING) << "Sound command " << header[1]
                                     << " refused: " << header[2];
                    }
                } else if (clock_token_ != 0 && header[1] == clock_token_) {
                    clock_token_ = 0;
                    clock_retry_pending_ = false;
                    clock_synced_ = true;
                    LOG(INFO) << "Modem accepted voice clock (retries=" << clock_retries_
                              << "), retrying FLL2 on modem BCLK";
                    SendCurrentAudioPathLocked();
                    SendVolume();
                    modem_.SetMute(mic_muted_);
                    ClosePcmsLocked();
                    OpenPcmsLocked();
                }
            } else if (header[1] == 11017 /*RIL_UNSOL_WB_AMR_STATE*/ && size >= 16) {
                int32_t enabled;
                memcpy(&enabled, &record[12], sizeof(enabled));
                SetWideband(enabled != 0);
            }
        }
    }

    const std::shared_ptr<routing::DeviceInventory> inventory_;
    const std::shared_ptr<routing::RoutingController> routing_;
    const std::shared_ptr<bluetooth::BtSco> bt_sco_;
    ucm::UcmManager* const ucm_;
    const std::string pcm_name_;
    const std::string bt_pcm_name_;
    const bool has_bt_modifier_;
    const bool has_modem_;

    std::mutex mode_lock_;  // Serializes SetAudioMode(), taken before lock_.
    std::thread reader_;
    std::thread clock_worker_;
    std::condition_variable clock_cv_;
    mutable std::mutex lock_;
    ModemSoundClient modem_;
    bool ringing_ = false;
    bool in_call_ = false;
    bool wideband_ = false;
    bool bt_wideband_ = false;
    bool bt_nrec_ = true;
    bool clock_synced_ = false;
    bool clock_retry_pending_ = false;
    int clock_retries_ = 0;
    int32_t clock_token_ = 0;
    bool mic_muted_ = false;
    float volume_ = 1.0f;
    std::string active_modifier_;
    const routing::Endpoint* output_ = nullptr;  // nullptr: the speaker
    const routing::Endpoint* active_output_ = nullptr;
    const routing::Endpoint* active_input_ = nullptr;
    std::unique_ptr<alsa::Pcm> downlink_;
    std::unique_ptr<alsa::Pcm> uplink_;
    std::unique_ptr<alsa::Pcm> bt_downlink_;
    std::unique_ptr<alsa::Pcm> bt_uplink_;
};

class Telephony final : public BnTelephony {
  public:
    using AudioMode = ::aidl::android::media::audio::common::AudioMode;

    explicit Telephony(std::shared_ptr<VoiceCall> call) : call_(std::move(call)) {
        config_.voiceVolume = ::aidl::android::media::audio::common::Float{
                TelecomConfig::VOICE_VOLUME_MAX};
        config_.ttyMode = TelecomConfig::TtyMode::OFF;
        config_.isHacEnabled = ::aidl::android::media::audio::common::Boolean{false};
    }

  private:
    ndk::ScopedAStatus getSupportedAudioModes(std::vector<AudioMode>* _aidl_return) override {
        *_aidl_return = {AudioMode::NORMAL, AudioMode::RINGTONE, AudioMode::IN_CALL,
                         AudioMode::IN_COMMUNICATION};
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus switchAudioMode(AudioMode in_mode) override {
        switch (in_mode) {
            case AudioMode::NORMAL:
            case AudioMode::RINGTONE:
            case AudioMode::IN_CALL:
            case AudioMode::IN_COMMUNICATION:
                call_->SetAudioMode(in_mode);
                return ndk::ScopedAStatus::ok();
            case AudioMode::CALL_SCREEN:
                return ndk::ScopedAStatus::fromExceptionCode(EX_UNSUPPORTED_OPERATION);
            default:
                return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        }
    }

    ndk::ScopedAStatus setTelecomConfig(const TelecomConfig& in_config,
                                        TelecomConfig* _aidl_return) override {
        std::lock_guard guard(lock_);
        if (in_config.voiceVolume.has_value()) {
            const float volume = in_config.voiceVolume->value;
            if (!(volume >= TelecomConfig::VOICE_VOLUME_MIN &&
                  volume <= TelecomConfig::VOICE_VOLUME_MAX)) {
                return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
            }
            config_.voiceVolume = in_config.voiceVolume;
            call_->SetVolume(volume);
        }
        if (in_config.ttyMode != TelecomConfig::TtyMode::UNSPECIFIED) {
            config_.ttyMode = in_config.ttyMode;
        }
        if (in_config.isHacEnabled.has_value()) config_.isHacEnabled = in_config.isHacEnabled;
        *_aidl_return = config_;
        return ndk::ScopedAStatus::ok();
    }

    const std::shared_ptr<VoiceCall> call_;
    std::mutex lock_;
    TelecomConfig config_;
};

}  // namespace aidl::android::hardware::audio::core::mainline::telephony
