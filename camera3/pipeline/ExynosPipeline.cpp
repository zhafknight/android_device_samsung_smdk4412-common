#define LOG_TAG "Smdk4x12Pipeline"

#include "ExynosPipeline.h"
#include "V4L2Node.h"

#include <log/log.h>

#include <fcntl.h>
#include <linux/v4l2-subdev.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>

namespace smdk4x12 {
namespace {

constexpr int kCaptureBufferCount = 4;
constexpr int kDequeueTimeoutMs = 2000;
constexpr uint32_t kCaptureType = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
constexpr const char *kCaptureNode = "fimc.0.capture";
constexpr const char *kFrontCaptureNode = "fimc.1.capture";
constexpr const char *kRearSensor = "isx012";
constexpr const char *kFrontSensor = "S5K6A3";
constexpr const char *kCsis = "s5p-mipi-csis.1";
constexpr const char *kLite = "FIMC-LITE.1";
constexpr const char *kIsp = "FIMC-IS-ISP";
constexpr const char *kFimc = "FIMC.1";
constexpr const char *kConfModeNode =
    "/sys/devices/platform/soc/soc:camera@11800000/subdev_conf_mode";
constexpr uint32_t kIspMarginWidth = 16;
constexpr uint32_t kIspMarginHeight = 12;

void setConfMode(bool subdev) {
  const int fd = ::open(kConfModeNode, O_WRONLY | O_CLOEXEC);
  if (fd < 0) {
    ALOGE("%s: %s", kConfModeNode, strerror(errno));
    return;
  }
  const char *mode = subdev ? "sub-dev" : "vid-dev";
  if (::write(fd, mode, strlen(mode)) < 0)
    ALOGE("set %s: %s", mode, strerror(errno));
  ::close(fd);
}

int setupFrontLinks() {
  struct Link {
    const char *source;
    uint16_t sourcePad;
    const char *sink;
    uint16_t sinkPad;
    bool enable;
  };
  const Link links[] = {
      {kCsis, 1, kFimc, 0, false},
      {kCsis, 1, "FIMC-LITE.0", 0, false},
      {kCsis, 1, kLite, 0, true},
      {kLite, 2, kIsp, 0, true},
      {kIsp, 1, "FIMC.0", 1, false},
      {kIsp, 1, kFimc, 1, true},
  };
  for (const auto &link : links) {
    const int status = setMediaLink(link.source, link.sourcePad, link.sink,
                                    link.sinkPad, link.enable);
    if (status && link.enable) {
      ALOGE("link %s:%u -> %s:%u: %s", link.source, link.sourcePad, link.sink,
            link.sinkPad, strerror(-status));
      return status;
    }
  }
  return 0;
}

int configureFrontChain(uint32_t width, uint32_t height, int fps) {
  uint32_t sensorWidth = 1280 + kIspMarginWidth;
  uint32_t sensorHeight = 960 + kIspMarginHeight;
  if (width * 9 == height * 16) {
    sensorHeight = 720 + kIspMarginHeight;
  } else if (width == height) {
    sensorWidth = 1392 + kIspMarginWidth;
    sensorHeight = 1392 + kIspMarginHeight;
  }
  const uint32_t ispWidth = sensorWidth - kIspMarginWidth;
  const uint32_t ispHeight = sensorHeight - kIspMarginHeight;

  struct Step {
    const char *entity;
    uint32_t pad;
    uint32_t width;
    uint32_t height;
    uint32_t code;
  };
  const Step steps[] = {
      {kFrontSensor, 0, sensorWidth, sensorHeight, MEDIA_BUS_FMT_SGRBG10_1X10},
      {kCsis, 0, sensorWidth, sensorHeight, MEDIA_BUS_FMT_SGRBG10_1X10},
      {kCsis, 1, sensorWidth, sensorHeight, MEDIA_BUS_FMT_SGRBG10_1X10},
      {kLite, 0, sensorWidth, sensorHeight, MEDIA_BUS_FMT_SGRBG10_1X10},
      {kLite, 2, sensorWidth, sensorHeight, MEDIA_BUS_FMT_SGRBG10_1X10},
      {kIsp, 0, sensorWidth, sensorHeight, MEDIA_BUS_FMT_SGRBG10_1X10},
      {kFimc, 1, ispWidth, ispHeight, MEDIA_BUS_FMT_YUV10_1X30},
  };
  for (const auto &step : steps) {
    const int status = setSubdevFormat(step.entity, step.pad, step.width,
                                       step.height, step.code);
    if (status) {
      ALOGE("%s pad %u %ux%u: %s", step.entity, step.pad, step.width,
            step.height, strerror(-status));
      return status;
    }
  }
  const int status = setSubdevFps(kIsp, 0, fps);
  if (status)
    ALOGW("%s %d fps: %s", kIsp, fps, strerror(-status));
  return 0;
}

int64_t monotonicNs() {
  timespec time{};
  clock_gettime(CLOCK_MONOTONIC, &time);
  return static_cast<int64_t>(time.tv_sec) * 1000000000LL + time.tv_nsec;
}

} // namespace

ExynosPipeline::ExynosPipeline() = default;

ExynosPipeline::~ExynosPipeline() { close(); }

int ExynosPipeline::openControls(int cameraId) {
  if (cameraId != 0 && cameraId != 1)
    return -ENODEV;
  std::lock_guard<std::mutex> guard(lock_);
  if (sensorFd_ >= 0)
    return 0;
  sensorFd_ = openSubdevByEntity(cameraId ? kIsp : kRearSensor);
  if (sensorFd_ < 0) {
    ALOGW("sensor subdev unavailable (%s), using capture node controls",
          strerror(-sensorFd_));
    sensorFd_ = -1;
  }
  return 0;
}

int ExynosPipeline::open(int cameraId, bool fimcIs) {
  close();
  setConfMode(fimcIs);
  if (fimcIs) {
    const int status = setupFrontLinks();
    if (status) {
      setConfMode(false);
      return status;
    }
  }

  int status = openControls(cameraId);
  if (status)
    return status;

  std::lock_guard<std::mutex> guard(lock_);
  const char *node = fimcIs ? kFrontCaptureNode : kCaptureNode;
  fd_ = openNodeByName(node, O_RDWR | O_NONBLOCK);
  if (fd_ < 0) {
    const int error = fd_;
    fd_ = -1;
    ALOGE("cannot open %s: %s", node, strerror(-error));
    return error;
  }
  abortFd_ = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
  if (abortFd_ < 0) {
    const int error = -errno;
    ::close(fd_);
    fd_ = -1;
    return error;
  }
  int input = 0;
  (void)xioctl(fd_, VIDIOC_S_INPUT, &input);
  cameraId_ = cameraId;
  fimcIs_ = fimcIs;
  return 0;
}

int ExynosPipeline::controlFdLocked() const {
  return sensorFd_ >= 0 ? sensorFd_ : fd_;
}

int ExynosPipeline::setControl(uint32_t id, int value) {
  std::lock_guard<std::mutex> guard(lock_);
  const int fd = controlFdLocked();
  if (fd < 0)
    return -ENODEV;
  v4l2_control control{.id = id, .value = value};
  return xioctl(fd, VIDIOC_S_CTRL, &control) < 0 ? -errno : 0;
}

int ExynosPipeline::getControl(uint32_t id, int *value) {
  std::lock_guard<std::mutex> guard(lock_);
  const int fd = controlFdLocked();
  if (fd < 0)
    return -ENODEV;
  v4l2_control control{.id = id, .value = 0};
  if (xioctl(fd, VIDIOC_G_CTRL, &control) < 0)
    return -errno;
  if (value)
    *value = control.value;
  return 0;
}

bool ExynosPipeline::dmabufSupported() const {
  std::lock_guard<std::mutex> guard(lock_);
  return dmabufSupported_;
}

int ExynosPipeline::configure(uint32_t width, uint32_t height, uint32_t format,
                              int fps) {
  stop();
  std::lock_guard<std::mutex> guard(lock_);
  if (fd_ < 0 || !width || !height || fps < 0)
    return -EINVAL;

  if (fimcIs_) {
    const int status = configureFrontChain(width, height, fps);
    if (status)
      return status;
  } else if (sensorFd_ >= 0) {
    v4l2_subdev_frame_interval interval{};
    interval.pad = 0;
    interval.which = V4L2_SUBDEV_FORMAT_ACTIVE;
    interval.interval.numerator = fps ? 1 : 0;
    interval.interval.denominator = fps;
    if (xioctl(sensorFd_, VIDIOC_SUBDEV_S_FRAME_INTERVAL, &interval) < 0)
      ALOGW("sensor frame interval %d fps: %s", fps, strerror(errno));
  }

  v4l2_format fmt{};
  fmt.type = kCaptureType;
  fmt.fmt.pix_mp.width = width;
  fmt.fmt.pix_mp.height = height;
  fmt.fmt.pix_mp.pixelformat = format;
  fmt.fmt.pix_mp.field = V4L2_FIELD_NONE;
  fmt.fmt.pix_mp.num_planes = 1;
  if (xioctl(fd_, VIDIOC_S_FMT, &fmt) < 0) {
    const int error = -errno;
    ALOGE("capture S_FMT %ux%u %.4s failed: %s", width, height,
          reinterpret_cast<const char *>(&format), strerror(-error));
    return error;
  }
  if (fmt.fmt.pix_mp.width != width || fmt.fmt.pix_mp.height != height ||
      fmt.fmt.pix_mp.pixelformat != format) {
    ALOGE("capture format %ux%u %.4s adjusted to %ux%u %.4s", width, height,
          reinterpret_cast<const char *>(&format), fmt.fmt.pix_mp.width,
          fmt.fmt.pix_mp.height,
          reinterpret_cast<const char *>(&fmt.fmt.pix_mp.pixelformat));
    return -EINVAL;
  }
  bytesPerLine_ = fmt.fmt.pix_mp.plane_fmt[0].bytesperline;

  v4l2_requestbuffers request{};
  request.type = kCaptureType;
  request.memory = V4L2_MEMORY_MMAP;
  request.count = kCaptureBufferCount;
  if (xioctl(fd_, VIDIOC_REQBUFS, &request) < 0 || !request.count) {
    const int error = request.count ? -errno : -ENOMEM;
    ALOGE("capture REQBUFS failed: %s", strerror(-error));
    return error;
  }

  buffers_.resize(request.count);
  dmabufSupported_ = true;
  for (uint32_t index = 0; index < request.count; ++index) {
    v4l2_plane plane{};
    v4l2_buffer buffer{};
    buffer.type = kCaptureType;
    buffer.memory = V4L2_MEMORY_MMAP;
    buffer.index = index;
    buffer.m.planes = &plane;
    buffer.length = 1;
    if (xioctl(fd_, VIDIOC_QUERYBUF, &buffer) < 0) {
      const int error = -errno;
      releaseBuffersLocked();
      return error;
    }
    void *pointer = mmap(nullptr, plane.length, PROT_READ | PROT_WRITE,
                         MAP_SHARED, fd_, plane.m.mem_offset);
    if (pointer == MAP_FAILED) {
      const int error = -errno;
      releaseBuffersLocked();
      return error;
    }
    buffers_[index].ptr = pointer;
    buffers_[index].length = plane.length;

    v4l2_exportbuffer exported{};
    exported.type = kCaptureType;
    exported.index = index;
    exported.plane = 0;
    exported.flags = O_CLOEXEC | O_RDWR;
    if (xioctl(fd_, VIDIOC_EXPBUF, &exported) == 0)
      buffers_[index].dmabufFd = exported.fd;
    else
      dmabufSupported_ = false;

    if (xioctl(fd_, VIDIOC_QBUF, &buffer) < 0) {
      const int error = -errno;
      releaseBuffersLocked();
      return error;
    }
  }

  width_ = fmt.fmt.pix_mp.width;
  height_ = fmt.fmt.pix_mp.height;
  format_ = fmt.fmt.pix_mp.pixelformat;
  uint64_t abortValue;
  while (::read(abortFd_, &abortValue, sizeof(abortValue)) ==
         sizeof(abortValue)) {
  }
  ALOGI("capture %ux%u %.4s, %zu buffers, dmabuf %s", width_, height_,
        reinterpret_cast<const char *>(&format_), buffers_.size(),
        dmabufSupported_ ? "yes" : "no");
  return 0;
}

int ExynosPipeline::start() {
  std::lock_guard<std::mutex> guard(lock_);
  if (fd_ < 0 || buffers_.empty())
    return -ENODEV;
  if (streaming_)
    return 0;
  v4l2_buf_type type = static_cast<v4l2_buf_type>(kCaptureType);
  if (xioctl(fd_, VIDIOC_STREAMON, &type) < 0) {
    const int error = -errno;
    ALOGE("capture STREAMON failed: %s", strerror(-error));
    return error;
  }
  streaming_ = true;
  return 0;
}

int ExynosPipeline::dequeue(Frame *frame) {
  if (!frame)
    return -EINVAL;
  int videoFd;
  int abortFd;
  {
    std::lock_guard<std::mutex> guard(lock_);
    if (!streaming_)
      return -ENODEV;
    videoFd = fd_;
    abortFd = abortFd_;
  }
  pollfd descriptors[2] = {
      {.fd = videoFd, .events = POLLIN | POLLERR, .revents = 0},
      {.fd = abortFd, .events = POLLIN, .revents = 0},
  };
  int result;
  do {
    result = poll(descriptors, 2, kDequeueTimeoutMs);
  } while (result < 0 && errno == EINTR);
  if (result == 0)
    return -ETIMEDOUT;
  if (result < 0)
    return -errno;
  if (descriptors[1].revents & POLLIN)
    return -ECANCELED;
  if (descriptors[0].revents & POLLERR)
    return -EIO;

  std::lock_guard<std::mutex> guard(lock_);
  if (!streaming_ || fd_ != videoFd)
    return -ECANCELED;
  v4l2_plane plane{};
  v4l2_buffer buffer{};
  buffer.type = kCaptureType;
  buffer.memory = V4L2_MEMORY_MMAP;
  buffer.m.planes = &plane;
  buffer.length = 1;
  if (xioctl(fd_, VIDIOC_DQBUF, &buffer) < 0)
    return -errno;
  if (buffer.index >= buffers_.size())
    return -EIO;

  auto &mapped = buffers_[buffer.index];
  frame->data = static_cast<uint8_t *>(mapped.ptr);
  frame->size = plane.bytesused ? std::min<size_t>(plane.bytesused, mapped.length)
                                : mapped.length;
  frame->width = width_;
  frame->height = height_;
  frame->format = format_;
  frame->bytesPerLine = bytesPerLine_;
  frame->dmabufFd = mapped.dmabufFd;
  frame->bufferLength = mapped.length;
  frame->index = static_cast<int>(buffer.index);
  frame->timestampNs =
      buffer.timestamp.tv_sec || buffer.timestamp.tv_usec
          ? static_cast<int64_t>(buffer.timestamp.tv_sec) * 1000000000LL +
                static_cast<int64_t>(buffer.timestamp.tv_usec) * 1000LL
          : monotonicNs();
  return 0;
}

int ExynosPipeline::requeue(const Frame &frame) {
  std::lock_guard<std::mutex> guard(lock_);
  if (!streaming_ || frame.index < 0 ||
      static_cast<size_t>(frame.index) >= buffers_.size())
    return -EINVAL;
  v4l2_plane plane{};
  v4l2_buffer buffer{};
  buffer.type = kCaptureType;
  buffer.memory = V4L2_MEMORY_MMAP;
  buffer.index = static_cast<uint32_t>(frame.index);
  buffer.m.planes = &plane;
  buffer.length = 1;
  return xioctl(fd_, VIDIOC_QBUF, &buffer) < 0 ? -errno : 0;
}

void ExynosPipeline::requestAbort() {
  std::lock_guard<std::mutex> guard(lock_);
  if (abortFd_ < 0)
    return;
  const uint64_t value = 1;
  if (::write(abortFd_, &value, sizeof(value)) < 0 && errno != EAGAIN)
    ALOGW("eventfd abort failed: %s", strerror(errno));
}

void ExynosPipeline::clearAbort() {
  std::lock_guard<std::mutex> guard(lock_);
  if (abortFd_ < 0)
    return;
  uint64_t value;
  while (::read(abortFd_, &value, sizeof(value)) == sizeof(value)) {
  }
}

void ExynosPipeline::releaseBuffersLocked() {
  for (auto &buffer : buffers_) {
    if (buffer.ptr && buffer.ptr != MAP_FAILED)
      munmap(buffer.ptr, buffer.length);
    if (buffer.dmabufFd >= 0)
      ::close(buffer.dmabufFd);
  }
  buffers_.clear();
  dmabufSupported_ = false;
}

int ExynosPipeline::stop() {
  std::lock_guard<std::mutex> guard(lock_);
  if (fd_ < 0)
    return 0;
  if (streaming_) {
    v4l2_buf_type type = static_cast<v4l2_buf_type>(kCaptureType);
    if (xioctl(fd_, VIDIOC_STREAMOFF, &type) < 0)
      ALOGW("capture STREAMOFF failed: %s", strerror(errno));
    streaming_ = false;
  }
  releaseBuffersLocked();
  v4l2_requestbuffers request{};
  request.type = kCaptureType;
  request.memory = V4L2_MEMORY_MMAP;
  request.count = 0;
  (void)xioctl(fd_, VIDIOC_REQBUFS, &request);
  return 0;
}

void ExynosPipeline::close() {
  requestAbort();
  stop();
  std::lock_guard<std::mutex> guard(lock_);
  if (fd_ >= 0)
    ::close(fd_);
  if (abortFd_ >= 0)
    ::close(abortFd_);
  if (sensorFd_ >= 0)
    ::close(sensorFd_);
  fd_ = -1;
  abortFd_ = -1;
  sensorFd_ = -1;
  cameraId_ = -1;
  width_ = height_ = format_ = 0;
  if (fimcIs_)
    setConfMode(false);
  fimcIs_ = false;
}

} // namespace smdk4x12
