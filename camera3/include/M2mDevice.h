#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace smdk4x12 {

struct M2mRect {
  uint32_t left = 0;
  uint32_t top = 0;
  uint32_t width = 0;
  uint32_t height = 0;
  bool operator==(const M2mRect &) const = default;
};

struct M2mFormat {
  uint32_t fourcc = 0;
  uint32_t width = 0;
  uint32_t height = 0;
  M2mRect rect; // crop on the source, compose on the destination
  uint32_t sizeImage = 0; // compressed formats only
  bool operator==(const M2mFormat &) const = default;
};

// Single-buffer mem2mem job runner for FIMC and s5p-jpeg.
class M2mDevice {
public:
  explicit M2mDevice(std::string name);
  ~M2mDevice();

  M2mDevice(const M2mDevice &) = delete;
  M2mDevice &operator=(const M2mDevice &) = delete;

  int configure(const M2mFormat &src, const M2mFormat &dst, bool dstMmap);
  int setControl(uint32_t id, int value);

  // dstFd < 0 uses the driver-allocated destination buffer.
  int run(int srcFd, size_t srcLength, size_t srcUsed, int dstFd,
          size_t dstLength, size_t *dstUsed, int timeoutMs);

  const void *dstData() const { return dstMap_; }
  size_t dstCapacity() const { return dstMapLength_; }
  bool isOpen() const { return fd_ >= 0; }
  void close();

private:
  int openLocked();
  void teardown();
  int queue(uint32_t type, uint32_t memory, int fd, size_t length,
            size_t used);
  int dequeue(uint32_t type, uint32_t memory, size_t *used);

  std::string name_;
  int fd_ = -1;
  bool mplane_ = false;
  bool configured_ = false;
  bool streaming_ = false;
  bool dstMmap_ = false;
  M2mFormat src_{};
  M2mFormat dst_{};
  void *dstMap_ = nullptr;
  size_t dstMapLength_ = 0;
};

} // namespace smdk4x12
