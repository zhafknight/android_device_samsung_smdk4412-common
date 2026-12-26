#define LOG_TAG "Smdk4x12Sensor"

#include "SensorController.h"
#include "ExynosCameraControls.h"
#include "ExynosPipeline.h"

#include <log/log.h>
#include <system/camera_metadata.h>

#include <algorithm>
#include <cerrno>

namespace smdk4x12 {
namespace {

// 100 us units; slower than ~1/16 s means the scene needs the LED.
constexpr int kAutoFlashExposure = 600;

} // namespace

SensorController::SensorController(int cameraId, ExynosPipeline *pipeline)
    : pipeline_(pipeline), profile_(sensorProfile(cameraId)) {}

int SensorController::setBestEffort(uint32_t id, int value) {
  if (!pipeline_)
    return -ENODEV;
  const int status = pipeline_->setControl(id, value);
  if (status == -EINVAL || status == -ENOTTY || status == -ERANGE) {
    ALOGV("%s: control 0x%x=%d not supported", profile_.name, id, value);
    return 0;
  }
  return status;
}

int SensorController::setCached(uint32_t id, int value) {
  const auto previous = controlCache_.find(id);
  if (previous != controlCache_.end() && previous->second == value)
    return 0;
  const int status = setBestEffort(id, value);
  if (!status)
    controlCache_[id] = value;
  return status;
}

void SensorController::resetControlCache() {
  controlCache_.clear();
  lastAndroidAfMode_ = 0xff;
  lock3a_ = 0;
}

void SensorController::setPreviewSize(uint32_t width, uint32_t height) {
  previewWidth_ = width;
  previewHeight_ = height;
}

int SensorController::mapAf(uint8_t value) {
  return value == ANDROID_CONTROL_AF_MODE_MACRO ? V4L2_AUTO_FOCUS_RANGE_MACRO
                                                : V4L2_AUTO_FOCUS_RANGE_NORMAL;
}

int SensorController::mapAwb(uint8_t value) {
  switch (value) {
  case ANDROID_CONTROL_AWB_MODE_INCANDESCENT:
    return V4L2_WHITE_BALANCE_INCANDESCENT;
  case ANDROID_CONTROL_AWB_MODE_FLUORESCENT:
    return V4L2_WHITE_BALANCE_FLUORESCENT;
  case ANDROID_CONTROL_AWB_MODE_DAYLIGHT:
    return V4L2_WHITE_BALANCE_DAYLIGHT;
  case ANDROID_CONTROL_AWB_MODE_CLOUDY_DAYLIGHT:
    return V4L2_WHITE_BALANCE_CLOUDY;
  default:
    return V4L2_WHITE_BALANCE_AUTO;
  }
}

int SensorController::mapScene(uint8_t value) {
  switch (value) {
  case ANDROID_CONTROL_SCENE_MODE_PORTRAIT:
    return V4L2_SCENE_MODE_PORTRAIT;
  case ANDROID_CONTROL_SCENE_MODE_LANDSCAPE:
    return V4L2_SCENE_MODE_LANDSCAPE;
  case ANDROID_CONTROL_SCENE_MODE_NIGHT:
  case ANDROID_CONTROL_SCENE_MODE_NIGHT_PORTRAIT:
    return V4L2_SCENE_MODE_NIGHT;
  case ANDROID_CONTROL_SCENE_MODE_SUNSET:
    return V4L2_SCENE_MODE_SUNSET;
  case ANDROID_CONTROL_SCENE_MODE_SPORTS:
  case ANDROID_CONTROL_SCENE_MODE_ACTION:
    return V4L2_SCENE_MODE_SPORTS;
  case ANDROID_CONTROL_SCENE_MODE_BEACH:
  case ANDROID_CONTROL_SCENE_MODE_SNOW:
    return V4L2_SCENE_MODE_BEACH_SNOW;
  case ANDROID_CONTROL_SCENE_MODE_FIREWORKS:
    return V4L2_SCENE_MODE_FIREWORKS;
  case ANDROID_CONTROL_SCENE_MODE_CANDLELIGHT:
    return V4L2_SCENE_MODE_CANDLE_LIGHT;
  case ANDROID_CONTROL_SCENE_MODE_PARTY:
    return V4L2_SCENE_MODE_PARTY_INDOOR;
  case ANDROID_CONTROL_SCENE_MODE_BARCODE:
    return V4L2_SCENE_MODE_TEXT;
  default:
    return V4L2_SCENE_MODE_NONE;
  }
}

int SensorController::mapEffect(uint8_t value) {
  switch (value) {
  case ANDROID_CONTROL_EFFECT_MODE_MONO:
    return V4L2_COLORFX_BW;
  case ANDROID_CONTROL_EFFECT_MODE_NEGATIVE:
    return V4L2_COLORFX_NEGATIVE;
  case ANDROID_CONTROL_EFFECT_MODE_SEPIA:
    return V4L2_COLORFX_SEPIA;
  case ANDROID_CONTROL_EFFECT_MODE_SOLARIZE:
    return V4L2_COLORFX_SOLARIZATION;
  case ANDROID_CONTROL_EFFECT_MODE_WHITEBOARD:
    return V4L2_COLORFX_SKETCH;
  default:
    return V4L2_COLORFX_NONE;
  }
}

int SensorController::apply(const CameraMetadata &settings) {
  if (!pipeline_)
    return -ENODEV;
  int firstError = 0;
  auto apply = [&](uint32_t id, int value) {
    const int status = setCached(id, value);
    if (status && !firstError)
      firstError = status;
  };

  auto entry = settings.find(ANDROID_CONTROL_AF_MODE);
  if (entry.count && !profile_.fixedFocus) {
    const uint8_t mode = entry.data.u8[0];
    apply(V4L2_CID_AUTO_FOCUS_RANGE, mapAf(mode));
    const bool continuous = mode == ANDROID_CONTROL_AF_MODE_CONTINUOUS_PICTURE ||
                            mode == ANDROID_CONTROL_AF_MODE_CONTINUOUS_VIDEO;
    if (continuous && mode != lastAndroidAfMode_)
      (void)setBestEffort(V4L2_CID_AUTO_FOCUS_START, 0);
    lastAndroidAfMode_ = mode;
  }

  entry = settings.find(ANDROID_CONTROL_AWB_MODE);
  if (entry.count)
    apply(V4L2_CID_AUTO_N_PRESET_WHITE_BALANCE, mapAwb(entry.data.u8[0]));

  entry = settings.find(ANDROID_CONTROL_SCENE_MODE);
  if (entry.count)
    apply(V4L2_CID_SCENE_MODE, mapScene(entry.data.u8[0]));

  entry = settings.find(ANDROID_CONTROL_EFFECT_MODE);
  if (entry.count)
    apply(V4L2_CID_COLORFX, mapEffect(entry.data.u8[0]));

  entry = settings.find(ANDROID_CONTROL_AE_ANTIBANDING_MODE);
  if (entry.count) {
    int frequency = V4L2_CID_POWER_LINE_FREQUENCY_AUTO;
    if (entry.data.u8[0] == ANDROID_CONTROL_AE_ANTIBANDING_MODE_50HZ)
      frequency = V4L2_CID_POWER_LINE_FREQUENCY_50HZ;
    else if (entry.data.u8[0] == ANDROID_CONTROL_AE_ANTIBANDING_MODE_60HZ)
      frequency = V4L2_CID_POWER_LINE_FREQUENCY_60HZ;
    else if (entry.data.u8[0] == ANDROID_CONTROL_AE_ANTIBANDING_MODE_OFF)
      frequency = V4L2_CID_POWER_LINE_FREQUENCY_DISABLED;
    apply(V4L2_CID_POWER_LINE_FREQUENCY, frequency);
  }

  entry = settings.find(ANDROID_CONTROL_AE_EXPOSURE_COMPENSATION);
  if (entry.count)
    apply(V4L2_CID_AUTO_EXPOSURE_BIAS, std::clamp(entry.data.i32[0], -4, 4) + 4);

  int lock = 0;
  entry = settings.find(ANDROID_CONTROL_AE_LOCK);
  if (entry.count && entry.data.u8[0] && profile_.aeLock)
    lock |= V4L2_LOCK_EXPOSURE;
  entry = settings.find(ANDROID_CONTROL_AWB_LOCK);
  if (entry.count && entry.data.u8[0] && profile_.awbLock)
    lock |= V4L2_LOCK_WHITE_BALANCE;
  if (lock != lock3a_) {
    apply(V4L2_CID_3A_LOCK, lock);
    lock3a_ = lock;
  }

  if (profile_.flash) {
    entry = settings.find(ANDROID_FLASH_MODE);
    const bool torch = entry.count && entry.data.u8[0] == ANDROID_FLASH_MODE_TORCH;
    apply(V4L2_CID_FLASH_LED_MODE,
          torch ? V4L2_FLASH_LED_MODE_TORCH : V4L2_FLASH_LED_MODE_NONE);
  }
  return firstError;
}

int SensorController::triggerAf(uint8_t trigger) {
  if (profile_.fixedFocus)
    return 0;
  if (trigger == ANDROID_CONTROL_AF_TRIGGER_CANCEL)
    return setBestEffort(V4L2_CID_AUTO_FOCUS_STOP, 0);
  if (trigger == ANDROID_CONTROL_AF_TRIGGER_START)
    return setBestEffort(V4L2_CID_AUTO_FOCUS_START, 0);
  return 0;
}

int SensorController::afStatus() {
  if (profile_.fixedFocus)
    return CAMERA_AF_STATUS_SUCCESS;
  int value = V4L2_AUTO_FOCUS_STATUS_BUSY;
  if (!pipeline_ || pipeline_->getControl(V4L2_CID_AUTO_FOCUS_STATUS, &value))
    return CAMERA_AF_STATUS_IN_PROGRESS;
  if (value & V4L2_AUTO_FOCUS_STATUS_REACHED)
    return CAMERA_AF_STATUS_SUCCESS;
  if (value & V4L2_AUTO_FOCUS_STATUS_FAILED)
    return CAMERA_AF_STATUS_FAIL;
  if (value & V4L2_AUTO_FOCUS_STATUS_BUSY)
    return CAMERA_AF_STATUS_IN_PROGRESS;
  return CAMERA_AF_STATUS_RESTART;
}

int SensorController::setTorch(bool enabled) {
  if (!profile_.flash)
    return -ENOSYS;
  controlCache_.erase(V4L2_CID_FLASH_LED_MODE);
  return setBestEffort(V4L2_CID_FLASH_LED_MODE, enabled
                                                    ? V4L2_FLASH_LED_MODE_TORCH
                                                    : V4L2_FLASH_LED_MODE_NONE);
}

bool SensorController::shouldFireCaptureFlash(const CameraMetadata &settings) {
  if (!profile_.flash)
    return false;
  auto entry = settings.find(ANDROID_FLASH_MODE);
  if (entry.count) {
    if (entry.data.u8[0] == ANDROID_FLASH_MODE_SINGLE)
      return true;
    if (entry.data.u8[0] == ANDROID_FLASH_MODE_TORCH)
      return false;
  }
  entry = settings.find(ANDROID_CONTROL_AE_MODE);
  if (!entry.count)
    return false;
  if (entry.data.u8[0] == ANDROID_CONTROL_AE_MODE_ON_ALWAYS_FLASH)
    return true;
  if (entry.data.u8[0] != ANDROID_CONTROL_AE_MODE_ON_AUTO_FLASH &&
      entry.data.u8[0] != ANDROID_CONTROL_AE_MODE_ON_AUTO_FLASH_REDEYE)
    return false;
  int exposure = 0;
  return pipeline_ &&
         !pipeline_->getControl(V4L2_CID_EXPOSURE_ABSOLUTE, &exposure) &&
         exposure >= kAutoFlashExposure;
}

int SensorController::setCaptureFlash(bool enabled) {
  if (!profile_.flash)
    return -ENOSYS;
  controlCache_.erase(V4L2_CID_FLASH_LED_MODE);
  if (!enabled)
    return setBestEffort(V4L2_CID_FLASH_LED_MODE, V4L2_FLASH_LED_MODE_NONE);
  const int status =
      setBestEffort(V4L2_CID_FLASH_LED_MODE, V4L2_FLASH_LED_MODE_FLASH);
  return status ? status : setBestEffort(V4L2_CID_FLASH_STROBE, 0);
}

} // namespace smdk4x12
