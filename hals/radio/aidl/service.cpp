#define LOG_TAG "radio-service.xmm6262"

#include "RadioConfig.h"
#include "RadioData.h"
#include "RadioMessaging.h"
#include "RadioModem.h"
#include "RadioNetwork.h"
#include "RadioSim.h"
#include "RadioVoice.h"
#include "XmmRadioBridge.h"

#include <android-base/logging.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <cstdlib>
#include <memory>
#include <string>

using aidl::android::hardware::radio::xmm6262::RadioConfig;
using aidl::android::hardware::radio::xmm6262::RadioData;
using aidl::android::hardware::radio::xmm6262::RadioMessaging;
using aidl::android::hardware::radio::xmm6262::RadioModem;
using aidl::android::hardware::radio::xmm6262::RadioNetwork;
using aidl::android::hardware::radio::xmm6262::RadioSim;
using aidl::android::hardware::radio::xmm6262::RadioVoice;
using aidl::android::hardware::radio::xmm6262::XmmRadioBridge;

namespace {

template <typename T>
std::shared_ptr<T> publishService(const std::string& instanceSuffix) {
    const std::string name = std::string(T::descriptor) + "/" + instanceSuffix;
    auto svc = ndk::SharedRefBase::make<T>();
    binder_status_t status = AServiceManager_addService(svc->asBinder().get(), name.c_str());
    CHECK_EQ(status, STATUS_OK) << "Failed to register " << name;
    LOG(INFO) << "Registered AIDL Radio HAL service: " << name;
    return svc;
}

}  // namespace

int main() {
    android::base::InitLogging(nullptr, android::base::LogdLogger(android::base::RADIO));
    android::base::SetDefaultTag("radio-service.xmm6262");
    android::base::SetMinimumLogSeverity(android::base::INFO);

    LOG(INFO) << "Starting standalone XMM6262 AIDL V5 Radio HAL service";

    ABinderProcess_setThreadPoolMaxThreadCount(4);
    ABinderProcess_startThreadPool();

    auto config = publishService<RadioConfig>("default");
    auto modem = publishService<RadioModem>("slot1");
    auto sim = publishService<RadioSim>("slot1");
    auto network = publishService<RadioNetwork>("slot1");
    auto voice = publishService<RadioVoice>("slot1");
    auto data = publishService<RadioData>("slot1");
    auto messaging = publishService<RadioMessaging>("slot1");

    auto& bridge = XmmRadioBridge::instance();
    bridge.setConfig(config);
    bridge.setModem(modem);
    bridge.setSim(sim);
    bridge.setNetwork(network);
    bridge.setVoice(voice);
    bridge.setData(data);
    bridge.setMessaging(messaging);

    if (!bridge.start()) {
        LOG(FATAL) << "Failed to start XMM6262 radio bridge";
    }

    ABinderProcess_joinThreadPool();
    return EXIT_FAILURE;
}
