#include "V4L2Node.h"

#include <linux/media.h>
#include <linux/v4l2-subdev.h>
#include <linux/videodev2.h>
#include <sys/sysmacros.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <algorithm>
#include <cstring>
#include <vector>

#include <drm/gralloc_handle.h>

namespace smdk4x12 {

int xioctl(int fd, unsigned long req, void *arg) {
  int r;
  do {
    r = ioctl(fd, req, arg);
  } while (r < 0 && errno == EINTR);
  return r;
}

namespace {

struct Entity {
  std::string name;
  dev_t device;
};

std::vector<Entity> mediaEntities() {
  std::vector<Entity> entities;
  for (int index = 0; index < 4; ++index) {
    const std::string path = "/dev/media" + std::to_string(index);
    const int media = ::open(path.c_str(), O_RDWR | O_CLOEXEC);
    if (media < 0)
      continue;
    media_entity_desc entity{};
    entity.id = MEDIA_ENT_ID_FLAG_NEXT;
    while (xioctl(media, MEDIA_IOC_ENUM_ENTITIES, &entity) == 0) {
      if (entity.dev.major)
        entities.push_back(
            {entity.name, static_cast<dev_t>(makedev(entity.dev.major, entity.dev.minor))});
      entity.id |= MEDIA_ENT_ID_FLAG_NEXT;
    }
    ::close(media);
  }
  return entities;
}

int openByDevice(const char *prefix, dev_t device, int flags) {
  for (int index = 0; index < 64; ++index) {
    const std::string node = prefix + std::to_string(index);
    struct stat st{};
    if (stat(node.c_str(), &st) || st.st_rdev != device)
      continue;
    const int fd = ::open(node.c_str(), flags | O_CLOEXEC);
    return fd < 0 ? -errno : fd;
  }
  return -ENODEV;
}

} // namespace

static std::string readSysfsName(int index) {
  char buf[64] = {};
  const std::string path =
      "/sys/class/video4linux/video" + std::to_string(index) + "/name";
  const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
  if (fd < 0)
    return {};
  const ssize_t n = ::read(fd, buf, sizeof(buf) - 1);
  ::close(fd);
  std::string out(buf, n > 0 ? n : 0);
  while (!out.empty() && (out.back() == '\n' || out.back() == ' '))
    out.pop_back();
  return out;
}

int openNodeByName(const std::string &name, int flags) {
  const auto entities = mediaEntities();
  for (const auto &entity : entities)
    if (entity.name == name)
      return openByDevice("/dev/video", entity.device, flags);

  // Nodes outside the camera media graph (s5p-jpeg, MFC, G2D): match by card.
  for (int index = 0; index < 64; ++index) {
    const std::string path = "/dev/video" + std::to_string(index);
    struct stat st{};
    if (stat(path.c_str(), &st))
      continue;
    if (std::any_of(entities.begin(), entities.end(),
                    [&](const Entity &e) { return e.device == st.st_rdev; }))
      continue;
    if (readSysfsName(index) == name)
      return ::open(path.c_str(), flags | O_CLOEXEC);
    const int fd = ::open(path.c_str(), flags | O_CLOEXEC);
    if (fd < 0)
      continue;
    v4l2_capability caps{};
    if (xioctl(fd, VIDIOC_QUERYCAP, &caps) == 0 &&
        name == reinterpret_cast<const char *>(caps.card))
      return fd;
    ::close(fd);
  }
  return -ENODEV;
}

int openSubdevByEntity(const char *prefix) {
  const size_t length = strlen(prefix);
  for (const auto &entity : mediaEntities())
    if (!entity.name.compare(0, length, prefix))
      return openByDevice("/dev/v4l-subdev", entity.device, O_RDWR);
  return -ENODEV;
}

int setMediaLink(const char *source, uint16_t sourcePad, const char *sink,
                 uint16_t sinkPad, bool enable) {
  for (int index = 0; index < 4; ++index) {
    const std::string path = "/dev/media" + std::to_string(index);
    const int media = ::open(path.c_str(), O_RDWR | O_CLOEXEC);
    if (media < 0)
      continue;
    uint32_t sourceId = 0, sinkId = 0;
    media_entity_desc entity{};
    entity.id = MEDIA_ENT_ID_FLAG_NEXT;
    while (xioctl(media, MEDIA_IOC_ENUM_ENTITIES, &entity) == 0) {
      if (!strcmp(entity.name, source))
        sourceId = entity.id;
      else if (!strcmp(entity.name, sink))
        sinkId = entity.id;
      entity.id |= MEDIA_ENT_ID_FLAG_NEXT;
    }
    if (!sourceId || !sinkId) {
      ::close(media);
      continue;
    }

    entity = {};
    entity.id = sourceId;
    if (xioctl(media, MEDIA_IOC_ENUM_ENTITIES, &entity) < 0) {
      const int error = -errno;
      ::close(media);
      return error;
    }
    std::vector<media_pad_desc> pads(entity.pads);
    std::vector<media_link_desc> links(entity.links);
    media_links_enum query{};
    query.entity = sourceId;
    query.pads = pads.data();
    query.links = links.data();
    if (xioctl(media, MEDIA_IOC_ENUM_LINKS, &query) < 0) {
      const int error = -errno;
      ::close(media);
      return error;
    }
    for (auto &link : links) {
      if (link.source.index != sourcePad || link.sink.entity != sinkId ||
          link.sink.index != sinkPad)
        continue;
      if (link.flags & MEDIA_LNK_FL_IMMUTABLE) {
        ::close(media);
        return 0;
      }
      link.flags = enable ? MEDIA_LNK_FL_ENABLED : 0;
      const int status = xioctl(media, MEDIA_IOC_SETUP_LINK, &link) < 0 ? -errno : 0;
      ::close(media);
      return status;
    }
    ::close(media);
    return -ENOENT;
  }
  return -ENODEV;
}

int setSubdevFormat(const char *entity, uint32_t pad, uint32_t width,
                    uint32_t height, uint32_t code) {
  const int fd = openSubdevByEntity(entity);
  if (fd < 0)
    return fd;
  v4l2_subdev_format format{};
  format.which = V4L2_SUBDEV_FORMAT_ACTIVE;
  format.pad = pad;
  format.format.width = width;
  format.format.height = height;
  format.format.code = code;
  format.format.field = V4L2_FIELD_NONE;
  int status = xioctl(fd, VIDIOC_SUBDEV_S_FMT, &format) < 0 ? -errno : 0;
  ::close(fd);
  if (!status && (format.format.width != width || format.format.height != height ||
                  format.format.code != code))
    status = -ERANGE;
  return status;
}

int setSubdevFps(const char *entity, uint32_t pad, int fps) {
  const int fd = openSubdevByEntity(entity);
  if (fd < 0)
    return fd;
  v4l2_subdev_frame_interval interval{};
  interval.which = V4L2_SUBDEV_FORMAT_ACTIVE;
  interval.pad = pad;
  interval.interval.numerator = fps ? 1 : 0;
  interval.interval.denominator = fps;
  const int status =
      xioctl(fd, VIDIOC_SUBDEV_S_FRAME_INTERVAL, &interval) < 0 ? -errno : 0;
  ::close(fd);
  return status;
}

bool describeBuffer(buffer_handle_t handle, GraphicBuffer *out) {
  if (!handle || handle->numFds < 1)
    return false;
  const gralloc_handle_t *h = gralloc_handle(handle);
  if (h->magic != GRALLOC_HANDLE_MAGIC)
    return false;
  out->fd = h->prime_fd;
  out->width = h->width;
  out->height = h->height;
  out->format = h->format;
  out->stride = h->stride;
  const off_t end = lseek(h->prime_fd, 0, SEEK_END);
  out->size = end > 0 ? static_cast<size_t>(end) : 0;
  lseek(h->prime_fd, 0, SEEK_SET);
  return out->fd >= 0;
}

} // namespace smdk4x12
