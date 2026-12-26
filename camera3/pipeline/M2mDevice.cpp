#define LOG_TAG "Smdk4x12M2m"

#include "M2mDevice.h"
#include "V4L2Node.h"

#include <log/log.h>

#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <sys/mman.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <utility>

namespace smdk4x12 {

M2mDevice::M2mDevice(std::string name) : name_(std::move(name)) {}

M2mDevice::~M2mDevice() { close(); }

int M2mDevice::openLocked() {
  if (fd_ >= 0)
    return 0;
  fd_ = openNodeByName(name_, O_RDWR | O_NONBLOCK);
  if (fd_ < 0) {
    const int error = fd_;
    fd_ = -1;
    return error;
  }
  v4l2_capability caps{};
  if (xioctl(fd_, VIDIOC_QUERYCAP, &caps) < 0) {
    const int error = -errno;
    ::close(fd_);
    fd_ = -1;
    return error;
  }
  const uint32_t c = caps.capabilities & V4L2_CAP_DEVICE_CAPS
                         ? caps.device_caps
                         : caps.capabilities;
  mplane_ = c & V4L2_CAP_VIDEO_M2M_MPLANE;
  return 0;
}

void M2mDevice::teardown() {
  if (fd_ < 0)
    return;
  const uint32_t out = mplane_ ? V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE
                               : V4L2_BUF_TYPE_VIDEO_OUTPUT;
  const uint32_t cap = mplane_ ? V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE
                               : V4L2_BUF_TYPE_VIDEO_CAPTURE;
  if (streaming_) {
    uint32_t type = out;
    xioctl(fd_, VIDIOC_STREAMOFF, &type);
    type = cap;
    xioctl(fd_, VIDIOC_STREAMOFF, &type);
    streaming_ = false;
  }
  if (dstMap_) {
    munmap(dstMap_, dstMapLength_);
    dstMap_ = nullptr;
    dstMapLength_ = 0;
  }
  v4l2_requestbuffers req{};
  req.count = 0;
  req.type = out;
  req.memory = V4L2_MEMORY_DMABUF;
  xioctl(fd_, VIDIOC_REQBUFS, &req);
  req.type = cap;
  req.memory = dstMmap_ ? V4L2_MEMORY_MMAP : V4L2_MEMORY_DMABUF;
  xioctl(fd_, VIDIOC_REQBUFS, &req);
  configured_ = false;
}

void M2mDevice::close() {
  teardown();
  if (fd_ >= 0)
    ::close(fd_);
  fd_ = -1;
}

int M2mDevice::setControl(uint32_t id, int value) {
  int status = openLocked();
  if (status)
    return status;
  v4l2_control control{.id = id, .value = value};
  return xioctl(fd_, VIDIOC_S_CTRL, &control) < 0 ? -errno : 0;
}

int M2mDevice::configure(const M2mFormat &src, const M2mFormat &dst,
                         bool dstMmap) {
  int status = openLocked();
  if (status)
    return status;
  if (configured_ && src == src_ && dst == dst_ && dstMmap == dstMmap_)
    return 0;

  teardown();
  dstMmap_ = dstMmap;

  const uint32_t out = mplane_ ? V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE
                               : V4L2_BUF_TYPE_VIDEO_OUTPUT;
  const uint32_t cap = mplane_ ? V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE
                               : V4L2_BUF_TYPE_VIDEO_CAPTURE;

  auto setFormat = [&](uint32_t type, const M2mFormat &f) -> int {
    v4l2_format fmt{};
    fmt.type = type;
    if (mplane_) {
      fmt.fmt.pix_mp.width = f.width;
      fmt.fmt.pix_mp.height = f.height;
      fmt.fmt.pix_mp.pixelformat = f.fourcc;
      fmt.fmt.pix_mp.field = V4L2_FIELD_NONE;
      fmt.fmt.pix_mp.num_planes = 1;
      fmt.fmt.pix_mp.plane_fmt[0].sizeimage = f.sizeImage;
    } else {
      fmt.fmt.pix.width = f.width;
      fmt.fmt.pix.height = f.height;
      fmt.fmt.pix.pixelformat = f.fourcc;
      fmt.fmt.pix.field = V4L2_FIELD_NONE;
      fmt.fmt.pix.sizeimage = f.sizeImage;
    }
    if (xioctl(fd_, VIDIOC_S_FMT, &fmt) < 0)
      return -errno;
    const uint32_t w = mplane_ ? fmt.fmt.pix_mp.width : fmt.fmt.pix.width;
    const uint32_t h = mplane_ ? fmt.fmt.pix_mp.height : fmt.fmt.pix.height;
    if (f.fourcc != V4L2_PIX_FMT_JPEG && (w != f.width || h != f.height)) {
      ALOGW("%s: %ux%u adjusted to %ux%u", name_.c_str(), f.width, f.height,
            w, h);
      return -EINVAL;
    }
    return 0;
  };

  status = setFormat(out, src);
  if (!status)
    status = setFormat(cap, dst);
  if (status) {
    ALOGE("%s: S_FMT failed: %s", name_.c_str(), strerror(-status));
    return status;
  }

  if (src.rect.width && (src.rect.width != src.width ||
                         src.rect.height != src.height || src.rect.left ||
                         src.rect.top)) {
    v4l2_selection sel{};
    sel.type = V4L2_BUF_TYPE_VIDEO_OUTPUT;
    sel.target = V4L2_SEL_TGT_CROP;
    sel.r = {static_cast<int32_t>(src.rect.left),
             static_cast<int32_t>(src.rect.top), src.rect.width,
             src.rect.height};
    if (xioctl(fd_, VIDIOC_S_SELECTION, &sel) < 0)
      ALOGW("%s: source crop failed: %s", name_.c_str(), strerror(errno));
  }
  if (dst.rect.width && (dst.rect.width != dst.width ||
                         dst.rect.height != dst.height || dst.rect.left ||
                         dst.rect.top)) {
    v4l2_selection sel{};
    sel.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    sel.target = V4L2_SEL_TGT_COMPOSE;
    sel.r = {static_cast<int32_t>(dst.rect.left),
             static_cast<int32_t>(dst.rect.top), dst.rect.width,
             dst.rect.height};
    if (xioctl(fd_, VIDIOC_S_SELECTION, &sel) < 0) {
      const int error = -errno;
      ALOGE("%s: compose failed: %s", name_.c_str(), strerror(-error));
      return error;
    }
  }

  v4l2_requestbuffers req{};
  req.count = 1;
  req.type = out;
  req.memory = V4L2_MEMORY_DMABUF;
  if (xioctl(fd_, VIDIOC_REQBUFS, &req) < 0)
    return -errno;
  req = {};
  req.count = 1;
  req.type = cap;
  req.memory = dstMmap ? V4L2_MEMORY_MMAP : V4L2_MEMORY_DMABUF;
  if (xioctl(fd_, VIDIOC_REQBUFS, &req) < 0)
    return -errno;

  if (dstMmap) {
    v4l2_plane plane{};
    v4l2_buffer buf{};
    buf.type = cap;
    buf.memory = V4L2_MEMORY_MMAP;
    buf.index = 0;
    if (mplane_) {
      buf.m.planes = &plane;
      buf.length = 1;
    }
    if (xioctl(fd_, VIDIOC_QUERYBUF, &buf) < 0)
      return -errno;
    dstMapLength_ = mplane_ ? plane.length : buf.length;
    const off_t offset = mplane_ ? plane.m.mem_offset : buf.m.offset;
    void *map = mmap(nullptr, dstMapLength_, PROT_READ, MAP_SHARED, fd_, offset);
    if (map == MAP_FAILED) {
      dstMapLength_ = 0;
      return -errno;
    }
    dstMap_ = map;
  }

  uint32_t type = out;
  if (xioctl(fd_, VIDIOC_STREAMON, &type) < 0)
    return -errno;
  type = cap;
  if (xioctl(fd_, VIDIOC_STREAMON, &type) < 0)
    return -errno;
  streaming_ = true;

  src_ = src;
  dst_ = dst;
  configured_ = true;
  return 0;
}

int M2mDevice::queue(uint32_t type, uint32_t memory, int fd, size_t length,
                     size_t used) {
  v4l2_plane plane{};
  v4l2_buffer buf{};
  buf.type = type;
  buf.memory = memory;
  buf.index = 0;
  if (mplane_) {
    plane.length = length;
    plane.bytesused = used;
    if (memory == V4L2_MEMORY_DMABUF)
      plane.m.fd = fd;
    buf.m.planes = &plane;
    buf.length = 1;
  } else {
    buf.length = length;
    buf.bytesused = used;
    if (memory == V4L2_MEMORY_DMABUF)
      buf.m.fd = fd;
  }
  return xioctl(fd_, VIDIOC_QBUF, &buf) < 0 ? -errno : 0;
}

int M2mDevice::dequeue(uint32_t type, uint32_t memory, size_t *used) {
  v4l2_plane plane{};
  v4l2_buffer buf{};
  buf.type = type;
  buf.memory = memory;
  if (mplane_) {
    buf.m.planes = &plane;
    buf.length = 1;
  }
  if (xioctl(fd_, VIDIOC_DQBUF, &buf) < 0)
    return -errno;
  if (used)
    *used = mplane_ ? plane.bytesused : buf.bytesused;
  return (buf.flags & V4L2_BUF_FLAG_ERROR) ? -EIO : 0;
}

int M2mDevice::run(int srcFd, size_t srcLength, size_t srcUsed, int dstFd,
                   size_t dstLength, size_t *dstUsed, int timeoutMs) {
  if (!configured_)
    return -EINVAL;
  const uint32_t out = mplane_ ? V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE
                               : V4L2_BUF_TYPE_VIDEO_OUTPUT;
  const uint32_t cap = mplane_ ? V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE
                               : V4L2_BUF_TYPE_VIDEO_CAPTURE;
  const uint32_t dstMemory = dstMmap_ ? V4L2_MEMORY_MMAP : V4L2_MEMORY_DMABUF;
  if (dstMmap_)
    dstLength = dstMapLength_;

  int status = queue(out, V4L2_MEMORY_DMABUF, srcFd, srcLength, srcUsed);
  if (!status)
    status = queue(cap, dstMemory, dstFd, dstLength, 0);
  if (status) {
    ALOGE("%s: QBUF failed: %s", name_.c_str(), strerror(-status));
    teardown();
    return status;
  }

  pollfd pfd{.fd = fd_, .events = POLLIN | POLLOUT | POLLERR, .revents = 0};
  int ready;
  do {
    ready = poll(&pfd, 1, timeoutMs);
  } while (ready < 0 && errno == EINTR);
  if (ready <= 0 || (pfd.revents & POLLERR)) {
    ALOGE("%s: job %s", name_.c_str(), ready == 0 ? "timed out" : "failed");
    teardown();
    return ready == 0 ? -ETIMEDOUT : -EIO;
  }

  size_t used = 0;
  status = dequeue(cap, dstMemory, &used);
  const int srcStatus = dequeue(out, V4L2_MEMORY_DMABUF, nullptr);
  if (status || srcStatus) {
    teardown();
    return status ? status : srcStatus;
  }
  if (dstUsed)
    *dstUsed = used;
  return 0;
}

} // namespace smdk4x12
