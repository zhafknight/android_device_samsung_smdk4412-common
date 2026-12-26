#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include <cutils/native_handle.h>

namespace smdk4x12 {

int xioctl(int fd, unsigned long request, void *argument);

// Finds a node by QUERYCAP identity (e.g. "fimc.1.m2m").
int openNodeByName(const std::string &name, int flags);
int openSubdevByEntity(const char *prefix);
int setMediaLink(const char *source, uint16_t sourcePad, const char *sink,
                 uint16_t sinkPad, bool enable);
int setSubdevFps(const char *entity, uint32_t pad, int fps);
int setSubdevFormat(const char *entity, uint32_t pad, uint32_t width,
                    uint32_t height, uint32_t code);

struct GraphicBuffer {
  int fd = -1;
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t format = 0;
  uint32_t stride = 0;
  size_t size = 0;
};

bool describeBuffer(buffer_handle_t handle, GraphicBuffer *out);

} // namespace smdk4x12
