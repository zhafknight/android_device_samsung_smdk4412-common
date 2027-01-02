/*
 * SPDX-FileCopyrightText: The LineageOS Project
 * SPDX-License-Identifier: Apache-2.0
 */

#define LOG_TAG "android.hardware.bluetooth.service.exynos4"

#include <aidl/android/hardware/bluetooth/BnBluetoothHci.h>
#include <aidl/android/hardware/bluetooth/IBluetoothHciCallbacks.h>
#include <aidl/android/hardware/bluetooth/Status.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <log/log.h>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "ScoI2s.h"
#include "async_fd_watcher.h"
#include "h4_protocol.h"
#include "net_bluetooth_mgmt.h"

namespace {

using ::aidl::android::hardware::bluetooth::BnBluetoothHci;
using ::aidl::android::hardware::bluetooth::IBluetoothHciCallbacks;
using ::aidl::android::hardware::bluetooth::Status;
using ::aidl::android::hardware::bluetooth::exynos4::NetBluetoothMgmt;
using ::android::hardware::bluetooth::async::AsyncFdWatcher;
using ::android::hardware::bluetooth::hci::H4Protocol;
using ::android::hardware::bluetooth::hci::PacketType;

constexpr uint16_t kOpSetupSyncConn = 0x0428;
constexpr uint16_t kOpAcceptSyncConn = 0x0429;
constexpr uint16_t kOpEnhancedSetupSyncConn = 0x043D;
constexpr uint16_t kOpEnhancedAcceptSyncConn = 0x043E;
constexpr uint16_t kOpBrcmWriteScoPcmIntParam = 0xFC1C;
constexpr uint16_t kOpBrcmWriteI2sPcmIntParam = 0xFC6D;
constexpr uint16_t kOpBrcmEnableWbs = 0xFC7E;

constexpr uint8_t kEvtDisconnectionComplete = 0x05;
constexpr uint8_t kEvtCommandComplete = 0x0E;
constexpr uint8_t kEvtSyncConnComplete = 0x2C;

constexpr uint16_t kAirCodingMask = 0x0003;
constexpr uint16_t kAirCodingTransparent = 0x0003;
constexpr uint8_t kCodingFormatTransparent = 0x03;
constexpr uint8_t kCodingFormatMsbc = 0x05;
constexpr uint16_t kInvalidHandle = 0xFFFF;
constexpr auto kVscTimeout = std::chrono::milliseconds(500);

uint16_t ReadLe16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

// Linux HCI_CHANNEL_USER Bluetooth AIDL HAL with Broadcom hardware SCO I2S
// slave and WBS (mSBC 16 kHz) / NBS (CVSD 8 kHz) VSC injection.
class BrcmBluetoothHci final : public BnBluetoothHci {
  public:
    BrcmBluetoothHci()
        : death_recipient_(AIBinder_DeathRecipient_new(&OnClientDied)) {}

    ~BrcmBluetoothHci() override { close(); }

    ndk::ScopedAStatus initialize(const std::shared_ptr<IBluetoothHciCallbacks>& cb) override {
        ALOGI(__func__);
        if (cb == nullptr) {
            return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
        }

        {
            std::lock_guard guard(state_lock_);
            if (state_ != HalState::kReady) {
                ALOGE("initialize: unexpected state %d", static_cast<int>(state_));
                cb->initializationComplete(Status::ALREADY_INITIALIZED);
                return ndk::ScopedAStatus::ok();
            }
            state_ = HalState::kInitializing;
        }

        management_ = std::make_unique<NetBluetoothMgmt>();
        fd_ = management_->openHci();
        if (fd_ < 0) {
            management_.reset();
            std::lock_guard guard(state_lock_);
            state_ = HalState::kReady;
            cb->initializationComplete(Status::UNABLE_TO_OPEN_INTERFACE);
            return ndk::ScopedAStatus::ok();
        }

        {
            std::lock_guard guard(vsc_lock_);
            pending_vsc_opcode_ = 0;
            vsc_done_ = false;
            pending_async_wbs_disable_ = false;
            sco_wbs_active_ = false;
            sco_handle_ = kInvalidHandle;
            closing_ = false;
        }

        cb_ = cb;
        AIBinder_linkToDeath(cb_->asBinder().get(), death_recipient_.get(), this);

        h4_ = std::make_shared<H4Protocol>(
                fd_,
                [](const std::vector<uint8_t>&) { LOG_ALWAYS_FATAL("Unexpected command!"); },
                [this](const std::vector<uint8_t>& pkt) { cb_->aclDataReceived(pkt); },
                [this](const std::vector<uint8_t>& pkt) { cb_->scoDataReceived(pkt); },
                [this](const std::vector<uint8_t>& pkt) { HandleEvent(pkt); },
                [this](const std::vector<uint8_t>& pkt) { cb_->isoDataReceived(pkt); },
                [this]() {
                    ALOGI("HCI socket device disconnected");
                    fd_watcher_.StopWatchingFileDescriptors();
                });
        fd_watcher_.WatchFdForNonBlockingReads(fd_, [this](int) { h4_->OnDataReady(); });

        {
            std::lock_guard guard(state_lock_);
            state_ = HalState::kOneClient;
        }
        ALOGI("initialization complete");
        cb_->initializationComplete(Status::SUCCESS);
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus close() override {
        ALOGI(__func__);
        {
            std::lock_guard guard(state_lock_);
            if (state_ != HalState::kOneClient) {
                ALOGI("Already closed");
                return ndk::ScopedAStatus::ok();
            }
            state_ = HalState::kClosing;
        }

        {
            std::lock_guard guard(vsc_lock_);
            closing_ = true;
            pending_vsc_opcode_ = 0;
            pending_async_wbs_disable_ = false;
            sco_wbs_active_ = false;
            sco_handle_ = kInvalidHandle;
        }
        vsc_cv_.notify_all();

        fd_watcher_.StopWatchingFileDescriptors();

        if (cb_ != nullptr) {
            AIBinder_unlinkToDeath(cb_->asBinder().get(), death_recipient_.get(), this);
        }
        if (management_ != nullptr) {
            management_->closeHci();
            management_.reset();
        }
        fd_ = -1;

        {
            std::lock_guard guard(state_lock_);
            h4_.reset();
            cb_.reset();
            state_ = HalState::kReady;
        }
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus sendHciCommand(const std::vector<uint8_t>& packet) override {
        if (packet.size() >= 3) {
            const uint16_t opcode = ReadLe16(packet.data());
            if (opcode == kOpSetupSyncConn && packet.size() >= 20) {
                const uint16_t handle = ReadLe16(&packet[3]) & 0x0FFF;
                const uint16_t voice_setting = ReadLe16(&packet[15]);
                const bool wbs = (voice_setting & kAirCodingMask) == kAirCodingTransparent;
                if (!IsActiveScoHandle(handle)) {
                    ConfigureScoI2s(wbs, voice_setting);
                }
            } else if (opcode == kOpAcceptSyncConn && packet.size() >= 24) {
                const uint16_t voice_setting = ReadLe16(&packet[19]);
                const bool wbs = (voice_setting & kAirCodingMask) == kAirCodingTransparent;
                ConfigureScoI2s(wbs, voice_setting);
            } else if (opcode == kOpEnhancedSetupSyncConn && packet.size() >= 62) {
                const uint16_t handle = ReadLe16(&packet[3]) & 0x0FFF;
                const uint8_t tx_fmt = packet[13];
                const bool wbs = tx_fmt == kCodingFormatTransparent || tx_fmt == kCodingFormatMsbc;
                if (!IsActiveScoHandle(handle)) {
                    ConfigureScoI2s(wbs, tx_fmt);
                }
            } else if (opcode == kOpEnhancedAcceptSyncConn && packet.size() >= 66) {
                const uint8_t tx_fmt = packet[17];
                const bool wbs = tx_fmt == kCodingFormatTransparent || tx_fmt == kCodingFormatMsbc;
                ConfigureScoI2s(wbs, tx_fmt);
            }
        }
        Send(PacketType::COMMAND, packet);
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus sendAclData(const std::vector<uint8_t>& packet) override {
        Send(PacketType::ACL_DATA, packet);
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus sendScoData(const std::vector<uint8_t>& packet) override {
        Send(PacketType::SCO_DATA, packet);
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus sendIsoData(const std::vector<uint8_t>& packet) override {
        Send(PacketType::ISO_DATA, packet);
        return ndk::ScopedAStatus::ok();
    }

  private:
    enum class HalState {
        kReady,
        kInitializing,
        kOneClient,
        kClosing,
    };

    static void OnClientDied(void* cookie) {
        ALOGW("Bluetooth client died, closing HCI");
        static_cast<BrcmBluetoothHci*>(cookie)->close();
    }

    bool Send(PacketType type, const std::vector<uint8_t>& packet) {
        if (packet.empty()) {
            ALOGE("Packet is empty");
            return false;
        }
        std::lock_guard guard(state_lock_);
        if (h4_ == nullptr) {
            ALOGW("Dropping packet while HCI is closed");
            return false;
        }
        h4_->Send(type, packet);
        return true;
    }

    bool IsActiveScoHandle(uint16_t handle) {
        std::lock_guard guard(vsc_lock_);
        return sco_handle_ != kInvalidHandle && sco_handle_ == handle;
    }

    bool SendInternalVsc(uint16_t opcode, const std::vector<uint8_t>& params, uint8_t* status_out) {
        std::vector<uint8_t> cmd;
        cmd.reserve(3 + params.size());
        cmd.push_back(static_cast<uint8_t>(opcode & 0xFF));
        cmd.push_back(static_cast<uint8_t>(opcode >> 8));
        cmd.push_back(static_cast<uint8_t>(params.size()));
        cmd.insert(cmd.end(), params.begin(), params.end());

        {
            std::unique_lock guard(vsc_lock_);
            if (pending_async_wbs_disable_) {
                vsc_cv_.wait_for(guard, kVscTimeout, [this] {
                    return !pending_async_wbs_disable_ || closing_;
                });
                pending_async_wbs_disable_ = false;
            }
            if (closing_) return false;
            pending_vsc_opcode_ = opcode;
            vsc_done_ = false;
            vsc_status_ = 0xFF;
        }

        if (!Send(PacketType::COMMAND, cmd)) {
            std::lock_guard guard(vsc_lock_);
            pending_vsc_opcode_ = 0;
            return false;
        }

        std::unique_lock guard(vsc_lock_);
        const bool completed =
                vsc_cv_.wait_for(guard, kVscTimeout, [this] { return vsc_done_ || closing_; });
        const bool ok = completed && vsc_done_ && !closing_;
        if (!ok) {
            pending_vsc_opcode_ = 0;
            ALOGW("BCM VSC 0x%04x timed out or aborted", opcode);
            return false;
        }
        if (status_out != nullptr) *status_out = vsc_status_;
        return true;
    }

    void ConfigureScoI2s(bool wbs, uint16_t air_param) {
        const unsigned int rate = samsung::exynos4::ScoI2sRate(wbs);
        const uint8_t sample_rate = rate == 16000 ? 0x01 : 0x00;
        const uint8_t clock_rate = rate == 16000 ? 0x02 : 0x01;  // 32 BCLKs per frame

        uint8_t st_wbs = 0xFF, st_pcm = 0xFF, st_i2s = 0xFF;
        // 1. Enable mSBC (codec 0x0002) for WBS or disable for CVSD NBS.
        bool wbs_ok = false;
        if (wbs) {
            wbs_ok = SendInternalVsc(kOpBrcmEnableWbs, {0x01, 0x02, 0x00}, &st_wbs);
        } else {
            wbs_ok = SendInternalVsc(kOpBrcmEnableWbs, {0x00}, &st_wbs);
        }
        if (wbs_ok && st_wbs == 0x00) {
            std::lock_guard guard(vsc_lock_);
            sco_wbs_active_ = wbs;
        }
        // Restore the PCM pin route after controller reset. Both clock and
        // sync are inputs. Program the matching I2S mode last.
        SendInternalVsc(kOpBrcmWriteScoPcmIntParam, {0x00, clock_rate, 0x00, 0x00, 0x00}, &st_pcm);
        SendInternalVsc(kOpBrcmWriteI2sPcmIntParam, {0x01, 0x00, sample_rate, clock_rate}, &st_i2s);

        ALOGI("Broadcom SCO air=%s I2S=%u BCLK=%u param=0x%04x wbs=0x%02x pcm=0x%02x i2s=0x%02x",
              wbs ? "mSBC" : "CVSD", rate, rate * 32, air_param, st_wbs, st_pcm, st_i2s);
    }

    void HandleEvent(const std::vector<uint8_t>& pkt) {
        bool send_wbs_disable = false;
        {
            std::lock_guard guard(vsc_lock_);
            if (pkt.size() >= 6 && pkt[0] == kEvtCommandComplete) {
                const uint16_t opcode = ReadLe16(&pkt[3]);
                if (pending_vsc_opcode_ != 0 && opcode == pending_vsc_opcode_) {
                    pending_vsc_opcode_ = 0;
                    vsc_status_ = pkt[5];
                    vsc_done_ = true;
                    vsc_cv_.notify_all();
                    return;
                }
                if (pending_async_wbs_disable_ && opcode == kOpBrcmEnableWbs) {
                    pending_async_wbs_disable_ = false;
                    vsc_cv_.notify_all();
                    ALOGI("Broadcom WBS disabled on SCO teardown (status=0x%02x)", pkt[5]);
                    return;
                }
            }
            if (pkt.size() >= 19 && pkt[0] == kEvtSyncConnComplete) {
                const uint8_t status = pkt[2];
                const uint16_t handle = ReadLe16(&pkt[3]) & 0x0FFF;
                const uint8_t link_type = pkt[11];
                const uint8_t air_mode = pkt[18];
                ALOGI("SCO SyncConnComplete: status=0x%02x handle=0x%04x type=%u air_mode=0x%02x",
                      status, handle, link_type, air_mode);
                if (status == 0x00) {
                    sco_handle_ = handle;
                } else if (sco_handle_ == kInvalidHandle && sco_wbs_active_ && !closing_ &&
                           !pending_async_wbs_disable_ && pending_vsc_opcode_ == 0) {
                    sco_wbs_active_ = false;
                    pending_async_wbs_disable_ = true;
                    send_wbs_disable = true;
                }
            } else if (pkt.size() >= 5 && pkt[0] == kEvtDisconnectionComplete) {
                const uint16_t handle = ReadLe16(&pkt[3]) & 0x0FFF;
                if (sco_handle_ != kInvalidHandle && handle == sco_handle_) {
                    ALOGI("SCO DisconnectionComplete: handle=0x%04x", handle);
                    sco_handle_ = kInvalidHandle;
                    if (sco_wbs_active_ && !closing_ && !pending_async_wbs_disable_ &&
                        pending_vsc_opcode_ == 0) {
                        sco_wbs_active_ = false;
                        pending_async_wbs_disable_ = true;
                        send_wbs_disable = true;
                    }
                }
            }
        }
        if (send_wbs_disable) {
            if (!Send(PacketType::COMMAND, {static_cast<uint8_t>(kOpBrcmEnableWbs & 0xFF),
                                            static_cast<uint8_t>(kOpBrcmEnableWbs >> 8), 0x01,
                                            0x00})) {
                std::lock_guard guard(vsc_lock_);
                pending_async_wbs_disable_ = false;
                vsc_cv_.notify_all();
            }
        }
        if (cb_ != nullptr) cb_->hciEventReceived(pkt);
    }

    ndk::ScopedAIBinder_DeathRecipient death_recipient_;
    std::mutex state_lock_;
    HalState state_{HalState::kReady};
    int fd_{-1};
    std::unique_ptr<NetBluetoothMgmt> management_;
    std::shared_ptr<IBluetoothHciCallbacks> cb_;
    std::shared_ptr<H4Protocol> h4_;
    AsyncFdWatcher fd_watcher_;

    std::mutex vsc_lock_;
    std::condition_variable vsc_cv_;
    uint16_t pending_vsc_opcode_ = 0;
    bool vsc_done_ = false;
    uint8_t vsc_status_ = 0xFF;
    bool pending_async_wbs_disable_ = false;
    bool sco_wbs_active_ = false;
    uint16_t sco_handle_ = kInvalidHandle;
    bool closing_ = false;
};

}  // namespace

int main() {
    ALOGI("Exynos4 Bluetooth HAL starting");
    if (!ABinderProcess_setThreadPoolMaxThreadCount(0)) {
        ALOGE("Failed to set thread pool max thread count");
        return 1;
    }

    auto hci = ndk::SharedRefBase::make<BrcmBluetoothHci>();
    const std::string instance = std::string(BrcmBluetoothHci::descriptor) + "/default";
    if (AServiceManager_addService(hci->asBinder().get(), instance.c_str()) != STATUS_OK) {
        ALOGE("Failed to register %s", instance.c_str());
        return 1;
    }

    ABinderProcess_joinThreadPool();
    return 0;
}
