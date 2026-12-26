/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <sys/socket.h>
#include <sys/un.h>

#include <algorithm>
#include <cerrno>
#include <cmath>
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
#include <android-base/unique_fd.h>

#include "alsa/AlsaPcm.h"
#include "routing/DeviceInventory.h"
#include "routing/RoutingController.h"

namespace aidl::android::hardware::audio::core::mainline::telephony {

// UCM modifier that connects the modem's audio interface to the codec.
inline constexpr const char* kVoiceCallModifier = "Voice Call";

// Client of the radio HAL's sound control socket (OEM_FUNC_SOUND requests).
class ModemSoundClient {
  public:
    enum AudioPath : uint8_t { kPathHeadset = 0x02, kPathSpeaker = 0x06, kPathHeadphones = 0x07 };
    enum SoundType : uint8_t { kTypeSpeaker = 0x11, kTypeHeadset = 0x31 };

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

    void SetVolume(SoundType type, uint8_t level) { Send(0x03, {type, level}); }
    void SetPath(AudioPath path) { Send(0x05, {path, 0}); }
    void SetClock(bool on) { Send(0x0a, {static_cast<uint8_t>(on)}); }
    void SetMute(bool mute) { Send(0x0b, {static_cast<uint8_t>(mute)}); }

  private:
    void Send(uint8_t command, const std::vector<uint8_t>& args) {
        if (fd_ < 0) return;
        const uint32_t raw_size = 4 + args.size();
        const uint32_t record = 12 + ((raw_size + 3) & ~3u);
        std::vector<uint8_t> out(4 + record);
        out[2] = record >> 8;
        out[3] = record;
        const int32_t header[] = {59 /*RIL_REQUEST_OEM_HOOK_RAW*/, ++token_,
                                  static_cast<int32_t>(raw_size)};
        memcpy(&out[4], header, sizeof(header));
        out[16] = 0x08;
        out[17] = command;
        out[19] = raw_size;
        std::copy(args.begin(), args.end(), out.begin() + 20);
        if (send(fd_, out.data(), out.size(), MSG_NOSIGNAL) != static_cast<ssize_t>(out.size())) {
            PLOG(ERROR) << "Sound command " << static_cast<int>(command) << " failed";
        }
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
                                             std::shared_ptr<routing::RoutingController> routing) {
        ucm::UcmManager* ucm = inventory->UcmForCard(inventory->primary_card());
        if (ucm == nullptr) return nullptr;
        const auto pcm = ucm->GetValue(std::string("PlaybackPCM/") + kVoiceCallModifier);
        if (!pcm.has_value()) return nullptr;
        return std::make_shared<VoiceCall>(std::move(inventory), std::move(routing), ucm, *pcm);
    }

    VoiceCall(std::shared_ptr<routing::DeviceInventory> inventory,
              std::shared_ptr<routing::RoutingController> routing, ucm::UcmManager* ucm,
              std::string pcm_name)
        : inventory_(std::move(inventory)),
          routing_(std::move(routing)),
          ucm_(ucm),
          pcm_name_(std::move(pcm_name)) {}
    ~VoiceCall() { SetInCall(false); }

    void SetInCall(bool in_call) {
        std::lock_guard mode_guard(mode_lock_);
        if (in_call == in_call_) return;
        if (in_call) {
            std::lock_guard guard(lock_);
            in_call_ = true;
            wideband_ = false;
            if (modem_.Connect()) reader_ = std::thread([this, fd = modem_.fd()] { Read(fd); });
            Route();
            ucm_->EnableModifier(kVoiceCallModifier);
            StartLink();
            SendVolume();
            modem_.SetMute(mic_muted_);
        } else {
            {
                std::lock_guard guard(lock_);
                in_call_ = false;
                StopLink();
                ucm_->DisableModifier(kVoiceCallModifier);
                ReleaseRoute();
                modem_.Shutdown();
            }
            if (reader_.joinable()) reader_.join();
            modem_.Close();
        }
        LOG(INFO) << "Voice call " << (in_call ? "started" : "ended");
    }

    void SetOutput(const ::aidl::android::media::audio::common::AudioDevice& device) {
        std::lock_guard guard(lock_);
        const routing::Endpoint* endpoint = inventory_->FindByDevice(device);
        if (endpoint == nullptr || endpoint->card != ucm_->card_index()) endpoint = nullptr;
        if (endpoint == output_) return;
        output_ = endpoint;
        if (!in_call_) return;
        Route();
        SendVolume();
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
        std::string text = "VoiceCall: pcm=" + pcm_name_ + " in_call=" + std::to_string(in_call_);
        if (in_call_) {
            text += std::string(" output=\"") + (active_output_ ? active_output_->name : "none") +
                    "\" input=\"" + (active_input_ ? active_input_->name : "none") +
                    "\" wideband=" + std::to_string(wideband_) +
                    " link=" + (downlink_ && uplink_ ? "up" : "down") +
                    " modem=" + (modem_.fd() >= 0 ? "connected" : "unreachable");
        }
        return text + " volume=" + std::to_string(volume_) + "\n";
    }

  private:
    const routing::Endpoint* FindByRole(routing::DeviceRole role) const {
        for (const auto& endpoint : inventory_->endpoints()) {
            if (endpoint.role == role && endpoint.card == ucm_->card_index()) return &endpoint;
        }
        return nullptr;
    }

    void Route() {
        const routing::Endpoint* output =
                output_ != nullptr ? output_ : FindByRole(routing::DeviceRole::kSpeaker);
        const routing::Endpoint* input = nullptr;
        if (output != nullptr && output->role == routing::DeviceRole::kHeadset) {
            input = FindByRole(routing::DeviceRole::kHeadsetMic);
        }
        if (input == nullptr) input = FindByRole(routing::DeviceRole::kMic);
        if (output != nullptr) routing_->Acquire(*output);
        if (input != nullptr) routing_->Acquire(*input);
        ReleaseRoute();
        active_output_ = output;
        active_input_ = input;

        ModemSoundClient::AudioPath path = ModemSoundClient::kPathSpeaker;
        if (output != nullptr && output->role == routing::DeviceRole::kHeadset) {
            path = ModemSoundClient::kPathHeadset;
        } else if (output != nullptr && output->role == routing::DeviceRole::kHeadphones) {
            path = ModemSoundClient::kPathHeadphones;
        }
        modem_.SetPath(path);
    }

    void ReleaseRoute() {
        if (active_output_ != nullptr) routing_->Release(*active_output_);
        if (active_input_ != nullptr) routing_->Release(*active_input_);
        active_output_ = active_input_ = nullptr;
    }

    void StartLink() {
        const alsa::PcmConfig config{.format = SND_PCM_FORMAT_S16_LE,
                                     .channels = 2,
                                     .rate = wideband_ ? 16000u : 8000u,
                                     .period_frames = 1024,
                                     .buffer_frames = 2048};
        // First, so that the codec can lock to the modem's bit clock.
        modem_.SetClock(true);
        downlink_ = alsa::Pcm::OpenStrict(pcm_name_, SND_PCM_STREAM_PLAYBACK, config, nullptr);
        uplink_ = alsa::Pcm::OpenStrict(pcm_name_, SND_PCM_STREAM_CAPTURE, config, nullptr);
    }

    void StopLink() {
        modem_.SetClock(false);
        downlink_.reset();
        uplink_.reset();
    }

    void SendVolume() {
        const bool speaker =
                active_output_ == nullptr || active_output_->role == routing::DeviceRole::kSpeaker;
        modem_.SetVolume(speaker ? ModemSoundClient::kTypeSpeaker : ModemSoundClient::kTypeHeadset,
                         static_cast<uint8_t>(std::lround(std::clamp(volume_, 0.0f, 1.0f) * 5)));
    }

    void SetWideband(bool wideband) {
        std::lock_guard guard(lock_);
        if (!in_call_ || wideband == wideband_) return;
        LOG(INFO) << "Voice call is " << (wideband ? "wideband" : "narrowband");
        StopLink();
        wideband_ = wideband;
        StartLink();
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
                if (header[2] != 0) {
                    LOG(WARNING) << "Sound command " << header[1] << " refused: " << header[2];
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
    ucm::UcmManager* const ucm_;
    const std::string pcm_name_;

    std::mutex mode_lock_;  // Serializes SetInCall(), taken before lock_.
    std::thread reader_;
    mutable std::mutex lock_;
    ModemSoundClient modem_;
    bool in_call_ = false;
    bool wideband_ = false;
    bool mic_muted_ = false;
    float volume_ = 1.0f;
    const routing::Endpoint* output_ = nullptr;  // nullptr: the speaker
    const routing::Endpoint* active_output_ = nullptr;
    const routing::Endpoint* active_input_ = nullptr;
    std::unique_ptr<alsa::Pcm> downlink_;
    std::unique_ptr<alsa::Pcm> uplink_;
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
                call_->SetInCall(in_mode == AudioMode::IN_CALL);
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
