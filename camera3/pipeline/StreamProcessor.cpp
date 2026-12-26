#define LOG_TAG "Smdk4x12StreamProcessor"

#include "StreamProcessor.h"
#include "M2mDevice.h"
#include "V4L2Node.h"

#include <log/log.h>

#include <hardware/gralloc.h>
#include <linux/videodev2.h>
#include <system/graphics.h>
#include <ui/GraphicBufferMapper.h>
#include <ui/Rect.h>

#include <algorithm>
#include <cerrno>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <thread>
#include <utility>

namespace smdk4x12 {
namespace {

constexpr int kM2mTimeoutMs = 500;
constexpr const char *kPreviewNodes[] = {"fimc.2.m2m", "fimc.1.m2m"};
constexpr const char *kVideoNodes[] = {"fimc.3.m2m", "fimc.1.m2m"};

uint32_t destinationFourcc(uint32_t halFormat) {
  switch (halFormat) {
  case HAL_PIXEL_FORMAT_YCrCb_420_SP:
    return V4L2_PIX_FMT_NV21;
  case HAL_PIXEL_FORMAT_YCbCr_420_888:
    return V4L2_PIX_FMT_NV12;
  default:
    return 0;
  }
}

uint8_t sampleLuma(const Frame &frame, uint32_t x, uint32_t y) {
  const size_t line = frame.bytesPerLine ? frame.bytesPerLine : frame.width;
  switch (frame.format) {
  case V4L2_PIX_FMT_NV12:
  case V4L2_PIX_FMT_NV21:
    return frame.data[y * line + x];
  case V4L2_PIX_FMT_UYVY:
    return frame.data[y * line + (x & ~1U) * 2 + (x & 1U ? 3 : 1)];
  case V4L2_PIX_FMT_YUYV:
    return frame.data[y * line + x * 2];
  default:
    return 0;
  }
}

void sampleChroma(const Frame &frame, uint32_t x, uint32_t y, uint8_t *u,
                  uint8_t *v) {
  x &= ~1U;
  y &= ~1U;
  const size_t line = frame.bytesPerLine ? frame.bytesPerLine : frame.width;
  switch (frame.format) {
  case V4L2_PIX_FMT_NV12:
  case V4L2_PIX_FMT_NV21: {
    const uint8_t *c = frame.data + line * frame.height + (y / 2) * line + x;
    *u = frame.format == V4L2_PIX_FMT_NV12 ? c[0] : c[1];
    *v = frame.format == V4L2_PIX_FMT_NV12 ? c[1] : c[0];
    return;
  }
  case V4L2_PIX_FMT_UYVY: {
    const uint8_t *p = frame.data + y * line + x * 2;
    *u = p[0];
    *v = p[2];
    return;
  }
  case V4L2_PIX_FMT_YUYV: {
    const uint8_t *p = frame.data + y * line + x * 2;
    *u = p[1];
    *v = p[3];
    return;
  }
  default:
    *u = *v = 128;
  }
}

size_t frameBytes(const Frame &frame) {
  const size_t line = frame.bytesPerLine ? frame.bytesPerLine : frame.width;
  switch (frame.format) {
  case V4L2_PIX_FMT_NV12:
  case V4L2_PIX_FMT_NV21:
    return line * frame.height * 3 / 2;
  case V4L2_PIX_FMT_UYVY:
  case V4L2_PIX_FMT_YUYV:
    return line * frame.height;
  default:
    return 0;
  }
}

} // namespace

struct StreamProcessor::Lane {
  struct Completion {
    explicit Completion(size_t count) : results(count), remaining(count) {}
    void finish(size_t index, int status) {
      std::lock_guard<std::mutex> guard(lock);
      results[index] = status;
      if (--remaining == 0)
        changed.notify_one();
    }
    std::vector<int> wait() {
      std::unique_lock<std::mutex> guard(lock);
      changed.wait(guard, [this] { return remaining == 0; });
      return std::move(results);
    }
    std::mutex lock;
    std::condition_variable changed;
    std::vector<int> results;
    size_t remaining;
  };

  struct Work {
    Frame frame;
    camera3_stream_buffer_t *output = nullptr;
    CropRegion crop;
    Completion *completion = nullptr;
    size_t index = 0;
  };

  template <size_t N>
  Lane(StreamProcessor *owner, const char *const (&nodes)[N])
      : owner(owner), worker([this] { run(); }) {
    for (const char *node : nodes) {
      auto device = std::make_unique<M2mDevice>(node);
      if (!device->setControl(V4L2_CID_ROTATE, 0)) {
        m2m = std::move(device);
        ALOGI("%s output lane ready", node);
        break;
      }
    }
    if (!m2m)
      ALOGW("no FIMC mem2mem node available, using CPU conversion");
  }

  ~Lane() {
    {
      std::lock_guard<std::mutex> guard(lock);
      stopping = true;
    }
    changed.notify_one();
    if (worker.joinable())
      worker.join();
  }

  void submit(const Frame &frame, camera3_stream_buffer_t *output,
              const CropRegion &crop, Completion *completion, size_t index) {
    {
      std::lock_guard<std::mutex> guard(lock);
      if (stopping) {
        completion->finish(index, -ECANCELED);
        return;
      }
      queue.push_back(Work{.frame = frame,
                           .output = output,
                           .crop = crop,
                           .completion = completion,
                           .index = index});
    }
    changed.notify_one();
  }

  void run() {
    for (;;) {
      Work work;
      {
        std::unique_lock<std::mutex> guard(lock);
        changed.wait(guard, [this] { return stopping || !queue.empty(); });
        if (queue.empty())
          return;
        work = std::move(queue.front());
        queue.pop_front();
      }
      work.completion->finish(
          work.index,
          owner->writeOnLane(work.frame, work.output, work.crop, this));
    }
  }

  StreamProcessor *owner;
  std::unique_ptr<M2mDevice> m2m;
  std::mutex lock;
  std::condition_variable changed;
  std::deque<Work> queue;
  bool stopping = false;
  std::thread worker;
};

StreamProcessor::StreamProcessor() = default;

StreamProcessor::~StreamProcessor() { reset(); }

void StreamProcessor::reset() {
  std::unique_ptr<Lane> preview;
  std::unique_ptr<Lane> video;
  std::lock_guard<std::mutex> guard(lanesLock_);
  preview = std::move(previewLane_);
  video = std::move(videoLane_);
}

int StreamProcessor::write(const Frame &frame, camera3_stream_buffer_t *output,
                           const CropRegion &crop) {
  const auto results = writeMany(frame, {output}, crop);
  return results.empty() ? -EINVAL : results.front();
}

std::vector<int> StreamProcessor::writeMany(
    const Frame &frame, const std::vector<camera3_stream_buffer_t *> &outputs,
    const CropRegion &crop) {
  Lane::Completion completion(outputs.size());
  {
    std::lock_guard<std::mutex> guard(lanesLock_);
    for (size_t index = 0; index < outputs.size(); ++index) {
      auto *output = outputs[index];
      const bool video =
          output && output->stream &&
          (output->stream->usage & GRALLOC_USAGE_HW_VIDEO_ENCODER) != 0;
      auto &lane = video ? videoLane_ : previewLane_;
      if (!lane)
        lane = video ? std::make_unique<Lane>(this, kVideoNodes)
                     : std::make_unique<Lane>(this, kPreviewNodes);
      lane->submit(frame, output, crop, &completion, index);
    }
  }
  return completion.wait();
}

int StreamProcessor::writeOnLane(const Frame &frame,
                                 camera3_stream_buffer_t *output,
                                 const CropRegion &crop, Lane *lane) {
  if (!frame.data || !output || !output->stream || !output->buffer ||
      !*output->buffer)
    return -EINVAL;
  const size_t needed = frameBytes(frame);
  if (!needed || !frame.width || !frame.height || needed > frame.size)
    return -ENODATA;
  if (!crop.width || !crop.height || crop.left >= frame.width ||
      crop.top >= frame.height || crop.width > frame.width - crop.left ||
      crop.height > frame.height - crop.top)
    return -EINVAL;

  if (lane->m2m && frame.dmabufFd >= 0) {
    const int status = writeWithM2m(frame, output, crop, lane);
    if (!status)
      return 0;
    ALOGW("FIMC conversion failed (%d), using CPU", status);
  }
  return writeWithCpu(frame, output, crop);
}

int StreamProcessor::writeWithM2m(const Frame &frame,
                                  camera3_stream_buffer_t *output,
                                  const CropRegion &crop, Lane *lane) {
  GraphicBuffer target;
  if (!describeBuffer(*output->buffer, &target))
    return -EINVAL;
  const uint32_t fourcc = destinationFourcc(target.format);
  if (!fourcc || !target.stride)
    return -EINVAL;

  const uint32_t width = output->stream->width;
  const uint32_t height = output->stream->height;
  const M2mFormat src{.fourcc = frame.format,
                      .width = frame.width,
                      .height = frame.height,
                      .rect = {crop.left, crop.top, crop.width, crop.height}};
  const M2mFormat dst{.fourcc = fourcc,
                      .width = target.stride,
                      .height = target.height,
                      .rect = {0, 0, width, height}};
  int status = lane->m2m->configure(src, dst, false);
  if (status)
    return status;
  return lane->m2m->run(frame.dmabufFd, frame.bufferLength, frame.size,
                        target.fd, target.size, nullptr, kM2mTimeoutMs);
}

int StreamProcessor::writeWithCpu(const Frame &frame,
                                  camera3_stream_buffer_t *output,
                                  const CropRegion &crop) {
  const uint32_t width = output->stream->width;
  const uint32_t height = output->stream->height;
  android_ycbcr ycbcr{};
  const auto status = android::GraphicBufferMapper::get().lockYCbCr(
      *output->buffer, GRALLOC_USAGE_SW_WRITE_OFTEN,
      android::Rect(width, height), &ycbcr);
  if (status != android::NO_ERROR || !ycbcr.y || !ycbcr.cb || !ycbcr.cr)
    return -EIO;

  auto *y = static_cast<uint8_t *>(ycbcr.y);
  auto *cb = static_cast<uint8_t *>(ycbcr.cb);
  auto *cr = static_cast<uint8_t *>(ycbcr.cr);
  for (uint32_t row = 0; row < height; ++row) {
    const uint32_t sy = crop.top + static_cast<uint64_t>(row) * crop.height / height;
    uint8_t *line = y + static_cast<size_t>(row) * ycbcr.ystride;
    for (uint32_t col = 0; col < width; ++col)
      line[col] = sampleLuma(
          frame, crop.left + static_cast<uint64_t>(col) * crop.width / width, sy);
  }
  for (uint32_t row = 0; row < height / 2; ++row) {
    const uint32_t sy =
        crop.top + static_cast<uint64_t>(row * 2) * crop.height / height;
    for (uint32_t col = 0; col < width / 2; ++col) {
      const uint32_t sx =
          crop.left + static_cast<uint64_t>(col * 2) * crop.width / width;
      uint8_t u;
      uint8_t v;
      sampleChroma(frame, sx, sy, &u, &v);
      const size_t offset = static_cast<size_t>(row) * ycbcr.cstride +
                            static_cast<size_t>(col) * ycbcr.chroma_step;
      cb[offset] = u;
      cr[offset] = v;
    }
  }
  android::GraphicBufferMapper::get().unlock(*output->buffer);
  return 0;
}

} // namespace smdk4x12
