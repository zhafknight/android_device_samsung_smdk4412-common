/*
 * Copyright (C) 2025  Levi Marvin (LIU, YUANCHEN) <levimarvin@icloud.com>
 *
 * Authors:
 *      Levi Marvin (LIU, YUANCHEN) <levimarvin@icloud.com>
 */

#include "gralloc_gbm_mesa.h"
#include "gbm_mesa_loader.h"

#define LOG_TAG "libgralloc_gm"

#include <assert.h>
#include <errno.h>
#include <error.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <syscall.h>

// #include <mutex>
#include <mutex>
#include <unordered_map>

#include <linux/dma-buf.h>
#include <linux/dma-heap.h>
#include <sys/ioctl.h>
#include <sys/mman.h>

#include <cutils/log.h>
#include <cutils/properties.h>
#include <hardware/gralloc.h>
#include <sync/sync.h>

#include "log.h"

// We store the BO with a K,V map [buffer_handle_t, struct gbm_bo] named gbm_bo_handle_map.
static std::unordered_map<buffer_handle_t, struct gbm_bo *> gbm_bo_handle_map;
static std::mutex gbm_bo_map_mutex;
static std::mutex gbm_bo_lock_mutex;
static std::mutex gbm_dev_mutex;

/* CPU-only BLOB buffers live in cached system memory, not in GPU BOs */
struct heap_buf {
    size_t size;
    void *addr;
    int lock_count;
    uint64_t sync_flags;
};
static std::unordered_map<buffer_handle_t, heap_buf> heap_buf_map;
static std::mutex heap_buf_mutex;

static size_t gralloc_blob_size(const struct gralloc_handle_t *hnd) {
    return ALIGN((size_t)hnd->width * hnd->height, 4096);
}

static int gralloc_heap_alloc(size_t size) {
    static int heap_fd = -1;
    struct dma_heap_allocation_data data = {};

    if (heap_fd < 0)
        heap_fd = open("/dev/dma_heap/system", O_RDONLY | O_CLOEXEC);
    if (heap_fd < 0)
        return -errno;

    data.len = size;
    data.fd_flags = O_RDWR | O_CLOEXEC;
    if (ioctl(heap_fd, DMA_HEAP_IOCTL_ALLOC, &data) < 0)
        return -errno;

    return data.fd;
}

static heap_buf *gralloc_heap_buf(buffer_handle_t handle) {
    auto it = heap_buf_map.find(handle);
    return it != heap_buf_map.end() ? &it->second : nullptr;
}

size_t gralloc_gm_get_allocation_size(buffer_handle_t handle) {
    {
        std::lock_guard<std::mutex> lock(heap_buf_mutex);
        if (heap_buf *hb = gralloc_heap_buf(handle))
            return hb->size;
    }
    struct gbm_bo *bo = gralloc_get_gbm_bo_from_handle(handle);
    return bo ? (size_t)gbm_priv_ops.gbm_bo_get_stride(bo) *
                gbm_priv_ops.gbm_bo_get_height(bo) : 0;
}


static int _gbm_dev_fd = -1;
static struct gbm_device* _gbm_dev = nullptr;

int gralloc_gbm_device_init() {
    int fd = -1;
    char device_path[PROPERTY_VALUE_MAX];
    struct gbm_device *dev = nullptr;

    if (!setup_gbm_priv_ops()) {
        log_e("Failed to initialize GBM function pointers!");
        return -EINVAL;
    }

    __redirect_standard_outputs();

    property_get(GRALLOC_DEFAULT_DEVICE_PROP, device_path, GRALLOC_DEFAULT_DEVICE_PATH);

    fd = open(device_path, O_RDWR | O_CLOEXEC); //TODO: Shall we add O_CLOEXEC?
    if (fd < 0) {
        log_e("Failed to open device %s, err=%d", device_path, errno);
        return -EINVAL;
    }
    log_v("opened device %s, fd=%d", device_path, fd);

    if (gralloc_gbm_device_create(fd, &dev)) {
        log_e("Failed to initialize the gralloc_gm because cannot create GBM device!");
        return -EINVAL;
    }

    log_i("The GBM device has been initialized, fd=%d, dev_fd=%d", fd, _gbm_dev_fd);

    // we shouldn't close the fd.
    return _gbm_dev_fd;
}

// The GBM (DRI backend) supported formats can be found at gbm_dri_visuals_table[]
// in <mesa_dir>/src/gbm/backends/dri/gbm_dri.c
// The DRI supported formats can be found at dri2_format_table[]
// in <mesa_dir>/src/gallium/frontends/dri/dri_helpers.c
uint32_t gralloc_gm_android_format_to_gbm_format(uint32_t android_format)
{
    uint32_t fmt;

    /* The order of color format should be reversed 
       while converting Android format to GBM format */
    switch (android_format) {
    case HAL_PIXEL_FORMAT_RGBA_8888:
        fmt = GBM_FORMAT_ABGR8888; // not GBM_FORMAT_RGBA8888
        break;
    case HAL_PIXEL_FORMAT_RGBX_8888:
        fmt = GBM_FORMAT_XBGR8888; // not GBM_FORMAT_RGBX8888
        break;
    case HAL_PIXEL_FORMAT_RGB_888:
        fmt = GBM_FORMAT_BGR888; // not GBM_FORMAT_RGB888
        break;
    case HAL_PIXEL_FORMAT_RGB_565:
        fmt = GBM_FORMAT_RGB565;
        break;
    case HAL_PIXEL_FORMAT_BGRA_8888:
        fmt = GBM_FORMAT_ARGB8888; // not GBM_FORMAT_BGRA8888
        break;
    case HAL_PIXEL_FORMAT_RAW16:
        fmt = GBM_FORMAT_R16;
        break;
    case HAL_PIXEL_FORMAT_YV12:
    case HAL_PIXEL_FORMAT_YCbCr_420_888:
    case HAL_PIXEL_FORMAT_YCrCb_420_SP:
        /* Planar/semi-planar YUV420 backed by a single linear GR88 buffer */
        fmt = GBM_FORMAT_GR88;
        break;
    case HAL_PIXEL_FORMAT_Y8:
        fmt = GBM_FORMAT_R8;
        break;
    case HAL_PIXEL_FORMAT_Y16:
        fmt = GBM_FORMAT_R16;
        break;
    case HAL_PIXEL_FORMAT_RGBA_FP16:
        fmt = GBM_FORMAT_ABGR16161616F;
        break;
    case HAL_PIXEL_FORMAT_RGBA_1010102:
        fmt = GBM_FORMAT_ABGR2101010; // not GBM_FORMAT_RGBA1010102
        break;
    case HAL_PIXEL_FORMAT_YCbCr_422_SP:
        fmt = GBM_FORMAT_YUV422;
        break;
    case HAL_PIXEL_FORMAT_YCBCR_P010:
        fmt = __gbm_fourcc_code('P', '0', '1', '0');
        break;
    /*
     * Choose GBM_FORMAT_R8 because <system/graphics.h> requires the buffers
     * with a format HAL_PIXEL_FORMAT_BLOB have a height of 1, and width
     * equal to their size in bytes.
     */
    case HAL_PIXEL_FORMAT_BLOB:
        fmt = GBM_FORMAT_R8;
        break;
    case HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED:
        return __gbm_fourcc_code('9','9','9','8');
        break;
    default:
        fmt = 0;
        log_e("Unknown android format '%d', failed to convert!", android_format);
        break;
    }

    log_v("convert android format '%d' to '%d'", android_format, fmt);
    return fmt;
}

unsigned int gralloc_gm_get_gbm_flags_from_android_usage(int usage, int android_format)
{
    unsigned int flags = 0;
    uint32_t gbm_format = gralloc_gm_android_format_to_gbm_format(android_format);

    if (usage & (GRALLOC_USAGE_SW_READ_OFTEN | GRALLOC_USAGE_SW_WRITE_OFTEN))
        flags |= GBM_BO_USE_LINEAR;
    if (android_format == HAL_PIXEL_FORMAT_YV12 ||
        android_format == HAL_PIXEL_FORMAT_YCbCr_420_888 ||
        android_format == HAL_PIXEL_FORMAT_YCrCb_420_SP)
        flags |= GBM_BO_USE_LINEAR;
    if (usage & GRALLOC_USAGE_CURSOR) {
        switch (gbm_format) {
            case GBM_FORMAT_ARGB8888:
                flags |= GBM_BO_USE_CURSOR;
                break;
            default:
                log_w("The GBM_BO_USE_CURSOR is required but using unsupported format (%d).", android_format);
                break;
        }
    }
    if (usage & (GRALLOC_USAGE_HW_RENDER | GRALLOC_USAGE_HW_TEXTURE))
        flags |= GBM_BO_USE_RENDERING;
    if (usage & GRALLOC_USAGE_HW_FB)
        flags |= GBM_BO_USE_SCANOUT;
    if (usage & GRALLOC_USAGE_HW_COMPOSER) {
        flags |= GBM_BO_USE_RENDERING;
        if (gbm_format == GBM_FORMAT_XRGB8888 || gbm_format == GBM_FORMAT_XBGR8888 ||
            gbm_format == GBM_FORMAT_ARGB8888 || gbm_format == GBM_FORMAT_ABGR8888) {
            flags |= GBM_BO_USE_SCANOUT;
        }
    }
    if (usage & GRALLOC_USAGE_HW_RENDER)
        flags |= GBM_BO_USE_RENDERING;
    if (usage & GRALLOC_USAGE_PROTECTED)
        flags |= GBM_BO_USE_PROTECTED;

    return flags;
}

int gralloc_gm_get_bpp_from_gbm_format(int gbm_format) {
    int bpp;

    switch (gbm_format) {
        case GBM_FORMAT_C8:
        case GBM_FORMAT_R8:
        case GBM_FORMAT_RGB332:
        case GBM_FORMAT_BGR233:
            bpp = 8; break;
        case GBM_FORMAT_YUV420: // Planar/semi-planar YUV420 formats
        case GBM_FORMAT_NV12:
        case GBM_FORMAT_NV21:
        case GBM_FORMAT_YVU420:
            bpp = 12; break;
        case GBM_FORMAT_XRGB4444:
        case GBM_FORMAT_XBGR4444:
        case GBM_FORMAT_RGBX4444:
        case GBM_FORMAT_BGRX4444:
        case GBM_FORMAT_ARGB4444:
        case GBM_FORMAT_ABGR4444:
        case GBM_FORMAT_RGBA4444:
        case GBM_FORMAT_BGRA4444:
        case GBM_FORMAT_XRGB1555:
        case GBM_FORMAT_XBGR1555:
        case GBM_FORMAT_RGBX5551:
        case GBM_FORMAT_BGRX5551:
        case GBM_FORMAT_ARGB1555:
        case GBM_FORMAT_ABGR1555:
        case GBM_FORMAT_RGBA5551:
        case GBM_FORMAT_BGRA5551:
        case GBM_FORMAT_RGB565:
        case GBM_FORMAT_BGR565:
            bpp = 16; break;
        case GBM_FORMAT_YUYV:
        case GBM_FORMAT_YVYU:
        case GBM_FORMAT_UYVY:
        case GBM_FORMAT_VYUY:
        case GBM_FORMAT_YUV422: // Packed YUV422, e.g., UYVY
            bpp = 16; break;
        case GBM_FORMAT_R16:
        case GBM_FORMAT_GR88:
            bpp = 16; break;
        case GBM_FORMAT_RGB888:
        case GBM_FORMAT_BGR888:
            bpp = 24; break;
        case GBM_FORMAT_YUV444:
            bpp = 24; break;
        case GBM_FORMAT_XRGB8888:
        case GBM_FORMAT_XBGR8888:
        case GBM_FORMAT_RGBX8888:
        case GBM_FORMAT_BGRX8888:
        case GBM_FORMAT_ARGB8888:
        case GBM_FORMAT_ABGR8888:
        case GBM_FORMAT_RGBA8888:
        case GBM_FORMAT_BGRA8888:
        case GBM_FORMAT_XRGB2101010:
        case GBM_FORMAT_XBGR2101010:
        case GBM_FORMAT_ARGB2101010:
        case GBM_FORMAT_ABGR2101010:
            bpp = 32; break;
        case GBM_FORMAT_RG1616:
            bpp = 32; break;
        case GBM_FORMAT_XBGR16161616:
        case GBM_FORMAT_ABGR16161616:
            bpp = 64; break;
        case GBM_FORMAT_XBGR16161616F:
        case GBM_FORMAT_ABGR16161616F:
            bpp = 64; break;
        default:
            bpp = 0; break;
    }
    
    if (bpp == 0) {
        log_e("Unsupported or compressed GBM pixel format (%d)! "
            "Return bpp=0, and this will cause the 'stride' to be zero.", gbm_format);
    }
    
    log_v("set bpp to %d for format %d", bpp, gbm_format);

    return bpp;
}

int gralloc_gm_get_bytes_per_pixel_from_gbm_format(int gbm_format) {
    int bpp = gralloc_gm_get_bpp_from_gbm_format(gbm_format);
    return (bpp > 0) ? (bpp + 7)/8 : 4; // default: 4 bytes
}

int gralloc_gm_get_bytes_per_pixel_from_android_format(int android_format) {
    int gbm_format = gralloc_gm_android_format_to_gbm_format(android_format);
    return gralloc_gm_get_bytes_per_pixel_from_gbm_format(gbm_format);
}

uint32_t gralloc_gm_android_caculate_pixel_stride(uint32_t android_format, uint32_t stride) {
    switch (android_format) {
    case HAL_PIXEL_FORMAT_YV12:
    case HAL_PIXEL_FORMAT_YCbCr_420_888:
    case HAL_PIXEL_FORMAT_YCrCb_420_SP:
    case HAL_PIXEL_FORMAT_YCbCr_422_SP:
    case HAL_PIXEL_FORMAT_BLOB:
        return stride;
    case HAL_PIXEL_FORMAT_RGB_888:
        return stride / 3;
    case HAL_PIXEL_FORMAT_Y16:
    case HAL_PIXEL_FORMAT_RAW16:
        return stride / 2;
    }
    int bytes_per_pixel = gralloc_gm_get_bytes_per_pixel_from_android_format(android_format);
    return DIV_ROUND_UP(stride, bytes_per_pixel);
}

int gralloc_gbm_device_create(int fd, struct gbm_device **dev) {
    if (!dev) {
        log_e("Invalid pointer to receive GBM device!");
        return -EINVAL;
    }

    std::lock_guard<std::mutex> lock(gbm_dev_mutex);

    if ((_gbm_dev_fd > 0) && _gbm_dev) {
        *dev = _gbm_dev;
        log_v("reusing existed GBM device.");
        return 0;
    }

    if (fd < 0) {
        log_e("Invalid fd to create GBM device, fd=%d", fd);
        return -EINVAL;
    }

    _gbm_dev = gbm_priv_ops.gbm_create_device(fd);
    if (!_gbm_dev) {
        log_e("Failed to create GBM device, fd=%d", fd);
        _gbm_dev_fd = -1;
        return -EINVAL;
    }

    _gbm_dev_fd = gbm_priv_ops.gbm_device_get_fd(_gbm_dev);
    log_i("Created the GBM device with backend '%s'.", gbm_priv_ops.gbm_device_get_backend_name(_gbm_dev));

    *dev = _gbm_dev;
    return 0;
}

bool gralloc_is_format_supported() {
    // TODO: Finish the pixel format checking.

    return true;
}

/*
 * Formats lima cannot sample or render are CPU/codec/camera only, as on the
 * stock Exynos gralloc: back them with a linear R8 BO of the right byte size.
 */
static bool gralloc_raw_layout(int android_format, uint32_t width, uint32_t height,
                               uint32_t *bo_w, uint32_t *bo_h) {
    switch (android_format) {
    case HAL_PIXEL_FORMAT_RGB_888:
        *bo_w = ALIGN(width, 64) * 3;
        *bo_h = height;
        return true;
    case HAL_PIXEL_FORMAT_Y16:
    case HAL_PIXEL_FORMAT_RAW16:
        *bo_w = ALIGN(width, 32) * 2;
        *bo_h = height;
        return true;
    case HAL_PIXEL_FORMAT_YCbCr_422_SP:
        *bo_w = ALIGN(width, 64);
        *bo_h = height * 2;
        return true;
    }
    return false;
}

bool gralloc_is_desc_support(const struct gralloc_buffer_desc* desc) {
    uint32_t max_texture_size = gralloc_get_max_texture_2d_size();
    uint32_t w = desc->width, h = desc->height;

    if (!gralloc_is_format_supported())
        return false;

    if (desc->android_format == HAL_PIXEL_FORMAT_BLOB)
        return desc->width > 0 && desc->height == 1;

    gralloc_raw_layout(desc->android_format, desc->width, desc->height, &w, &h);
    return w <= max_texture_size && h <= max_texture_size;
}

int32_t gralloc_allocate(const struct gralloc_buffer_desc *desc, int32_t *out_stride, native_handle_t **out_handle) {
    int ret = 0;
    size_t num_planes;
    size_t num_fds;
    size_t num_ints;
    struct gbm_bo *bo = nullptr;
    struct gbm_device *dev;
    native_handle_t *_handle = nullptr;
    gralloc_handle_t *handle = nullptr;

    if (!gralloc_is_desc_support(desc)) {
        log_e("Unsupported gralloc_buffer_desc, abort.");
        return -EINVAL;
    }

    ret = gralloc_gbm_device_create(_gbm_dev_fd, &dev);
    if (!dev) {
        log_e("Invalid GBM device, abort.");
        return ret;
    }

    // TODO: Does Android using GBM format directly?
    _handle = gralloc_handle_create(desc->width, desc->height, desc->android_format, desc->android_usage);
    if (!_handle) {
        log_e("Failed to create native handle, abort.");
        return -EINVAL;
    }
    buffer_handle_t buffer_handle = _handle;
    if (!buffer_handle) {
        log_e("Failed to convert native_handle_t to buffer_handle_t, abort.");
        return -EINVAL;
    }
    handle = gralloc_handle(buffer_handle);
    if (!handle) {
        log_e("Failed to create gralloc_handle_t from buffer_handle_t, abort.");
        return -EINVAL;
    }

    if (handle->format == HAL_PIXEL_FORMAT_BLOB) {
        size_t size = gralloc_blob_size(handle);
        int fd = gralloc_heap_alloc(size);

        if (fd < 0) {
            log_e("dma-heap alloc of %zu bytes failed: %d", size, fd);
            native_handle_delete(_handle);
            return fd;
        }
        handle->prime_fd = fd;
        handle->stride = handle->width;
        {
            std::lock_guard<std::mutex> lock(heap_buf_mutex);
            heap_buf_map[buffer_handle] = { size, nullptr, 0, 0 };
        }
        *out_stride = handle->stride;
        *out_handle = _handle;
        return 0;
    }

    int format = gralloc_gm_android_format_to_gbm_format(handle->format);
    int flags = gralloc_gm_get_gbm_flags_from_android_usage(handle->usage, handle->format);
    int width, height;
    uint32_t raw_w, raw_h;
    bool raw = gralloc_raw_layout(handle->format, handle->width, handle->height,
                                  &raw_w, &raw_h);

    width = handle->width;
    height = handle->height;
    if (raw) {
        format = GBM_FORMAT_R8;
        flags = GBM_BO_USE_LINEAR;
        width = raw_w;
        height = raw_h;
    }
    if (flags & GBM_BO_USE_CURSOR) {
        width = ALIGN(MAX(handle->width, 64), 16);
        height = ALIGN(MAX(handle->height, 64), 16);
    }

    /*
     * For YV12, we request GR88, so halve the width since we're getting
     * 16bpp. Then increase the height by 1.5 for the U and V planes.
     */
    if (handle->format == HAL_PIXEL_FORMAT_YV12 ||
        handle->format == HAL_PIXEL_FORMAT_YCbCr_420_888 ||
        handle->format == HAL_PIXEL_FORMAT_YCrCb_420_SP) {
        width = ALIGN(handle->width, 32) / 2;
        height += ALIGN(handle->height, 2) / 2;
    }

    log_v("trying to create BO, size=%dx%d, fmt(gbm)=%d, usage=%x",
          handle->width, handle->height, format, flags);
    bo = gbm_priv_ops.gbm_bo_create(dev, width, height, format,
               flags);
    if (!bo && (flags & GBM_BO_USE_SCANOUT)) {
        flags &= ~GBM_BO_USE_SCANOUT;
        bo = gbm_priv_ops.gbm_bo_create(dev, width, height, format, flags);
    }
    if (!bo) {
        log_e("Failed to create BO, size=%dx%d, fmt=%d, usage=%x",
              handle->width, handle->height, handle->format, flags);
        native_handle_delete(_handle);
        return -errno;
    }

    handle->prime_fd = gbm_priv_ops.gbm_bo_get_fd(bo);
	handle->stride = gbm_priv_ops.gbm_bo_get_stride(bo);
    if (raw && handle->stride != raw_w &&
             handle->format != HAL_PIXEL_FORMAT_YCbCr_422_SP) {
        log_e("unexpected stride %d for raw format %d", handle->stride, handle->format);
        gbm_priv_ops.gbm_bo_destroy(bo);
        native_handle_delete(_handle);
        return -EINVAL;
    }
#ifdef GBM_BO_IMPORT_FD_MODIFIER
    handle->modifier = gbm_priv_ops.gbm_bo_get_modifier(bo);
#endif

    {
        std::lock_guard<std::mutex> lock(gbm_bo_map_mutex);
        gbm_bo_handle_map.emplace(buffer_handle, bo);
    }

    *out_stride = handle->stride;
    *out_handle = _handle;

    log_v("allocated buffer: prime_fd=%d, width=%d, height=%d, handle->stride=%d, format=%d",
        handle->prime_fd, handle->width, handle->height, handle->stride, format);

    // Don't call gbm_device_destroy(dev) in gralloc_allocate().
    return 0;
}

struct gbm_bo *gralloc_get_gbm_bo_from_handle(buffer_handle_t handle) {
    std::lock_guard<std::mutex> lock(gbm_bo_map_mutex);
    auto it = gbm_bo_handle_map.find(handle);
    return (it != gbm_bo_handle_map.end()) ? it->second : nullptr;
}

void gralloc_gbm_destroy_user_data(struct gbm_bo *bo, void *data) {
    bo_data_t *bo_data = (bo_data_t *)data;
    delete bo_data;

    (void)bo;
}

static int gralloc_gbm_map(buffer_handle_t handle, int enable_write, void **addr) {
    int err = 0;
    int flags = GBM_BO_TRANSFER_READ;
    struct gbm_bo *bo = gralloc_get_gbm_bo_from_handle(handle);
    bo_data_t *bo_data = (bo_data_t *)gbm_priv_ops.gbm_bo_get_user_data(bo);
    uint32_t stride;

    if (bo_data->map_data) {
        *addr = bo_data->map_addr;
        return 0;
    }

    if (enable_write)
        flags |= GBM_BO_TRANSFER_WRITE;

    *addr = gbm_priv_ops.gbm_bo_map(bo, 0, 0, gbm_priv_ops.gbm_bo_get_width(bo),
                       gbm_priv_ops.gbm_bo_get_height(bo),
                       flags, &stride, &bo_data->map_data);
    log_v("mapped bo %p at %p", bo, *addr);
    if (*addr == NULL)
        return -ENOMEM;
    bo_data->map_addr = *addr;

    assert(stride == gbm_priv_ops.gbm_bo_get_stride(bo));

    return err;
}

static void gralloc_gbm_unmap(struct gbm_bo *bo) {
    bo_data_t *bo_data = (bo_data_t *)gbm_priv_ops.gbm_bo_get_user_data(bo);

    log_v("unmapped bo %p", bo);
    gbm_priv_ops.gbm_bo_unmap(bo, bo_data->map_data);
    bo_data->map_data = NULL;
    bo_data->map_addr = NULL;
}

int gralloc_gbm_bo_lock(buffer_handle_t handle,
                        int usage, int /*x*/, int /*y*/, int /*w*/, int /*h*/,
                        void **addr)
{
    struct gralloc_handle_t *gbm_handle = gralloc_handle(handle);
    struct gbm_bo *bo;
    bo_data_t *bo_data;

    {
        std::lock_guard<std::mutex> lock(heap_buf_mutex);
        if (heap_buf *hb = gralloc_heap_buf(handle)) {
            struct dma_buf_sync sync = {};

            if (!hb->addr) {
                hb->addr = mmap(nullptr, hb->size, PROT_READ | PROT_WRITE,
                                MAP_SHARED, gbm_handle->prime_fd, 0);
                if (hb->addr == MAP_FAILED) {
                    hb->addr = nullptr;
                    return -errno;
                }
            }
            if (!hb->lock_count) {
                hb->sync_flags = 0;
                if (usage & GRALLOC_USAGE_SW_READ_MASK)
                    hb->sync_flags |= DMA_BUF_SYNC_READ;
                if (usage & GRALLOC_USAGE_SW_WRITE_MASK)
                    hb->sync_flags |= DMA_BUF_SYNC_WRITE;
                if (hb->sync_flags) {
                    sync.flags = DMA_BUF_SYNC_START | hb->sync_flags;
                    ioctl(gbm_handle->prime_fd, DMA_BUF_IOCTL_SYNC, &sync);
                }
            }
            hb->lock_count++;
            *addr = hb->addr;
            return 0;
        }
    }

    bo = gralloc_get_gbm_bo_from_handle(handle);
    if (!bo)
        return -EINVAL;

    if ((gbm_handle->usage & usage) != (uint32_t)usage)
        log_v("lock usage x%X beyond alloc usage x%X", usage, gbm_handle->usage);

    std::lock_guard<std::mutex> bo_lock(gbm_bo_lock_mutex);
    bo_data = (bo_data_t *)gbm_priv_ops.gbm_bo_get_user_data(bo);
    if (!bo_data) {
        bo_data = new struct bo_data();
        gbm_priv_ops.gbm_bo_set_user_data(bo, bo_data, gralloc_gbm_destroy_user_data);
    }

    log_v("lock bo %p, cnt=%d, usage=%x, prime_fd=%d", bo, bo_data->lock_count, usage, gbm_handle->prime_fd);

    /* allow multiple locks with compatible usages */
    if (bo_data->lock_count && (bo_data->locked_for & usage) != usage)
        return -EINVAL;

    usage |= bo_data->locked_for;

    if (usage & (GRALLOC_USAGE_SW_WRITE_MASK |
             GRALLOC_USAGE_SW_READ_MASK)) {
        /* the driver is supposed to wait for the bo */
        int write = !!(usage & GRALLOC_USAGE_SW_WRITE_MASK);
        int err = gralloc_gbm_map(handle, write, addr);
        if (err)
            return err;
    }
    else {
        /* kernel handles the synchronization here */
    }

    bo_data->lock_count++;
    bo_data->locked_for |= usage;

    return 0;
}

int gralloc_gbm_bo_unlock(buffer_handle_t handle) {
    struct gbm_bo *bo;
    bo_data_t *bo_data;

    {
        std::lock_guard<std::mutex> lock(heap_buf_mutex);
        if (heap_buf *hb = gralloc_heap_buf(handle)) {
            if (hb->lock_count && !--hb->lock_count && hb->sync_flags) {
                struct dma_buf_sync sync = {};

                sync.flags = DMA_BUF_SYNC_END | hb->sync_flags;
                ioctl(gralloc_handle(handle)->prime_fd, DMA_BUF_IOCTL_SYNC, &sync);
            }
            return 0;
        }
    }

    bo = gralloc_get_gbm_bo_from_handle(handle);
    if (!bo)
        return -EINVAL;

    std::lock_guard<std::mutex> bo_lock(gbm_bo_lock_mutex);
    bo_data = (bo_data_t *)gbm_priv_ops.gbm_bo_get_user_data(bo);
    if (!bo_data || !bo_data->lock_count) {
        log_v("unlock on already unlocked BO");
        return 0;
    }

    if (--bo_data->lock_count)
        return 0;

    if (bo_data->locked_for & (GRALLOC_USAGE_SW_WRITE_MASK | GRALLOC_USAGE_SW_READ_MASK))
        gralloc_gbm_unmap(bo);
    bo_data->locked_for = 0;

    return 0;
}

int gralloc_gbm_bo_lock_ycbcr(buffer_handle_t handle,
                                int usage, int x, int y, int w, int h,
                                struct android_ycbcr *ycbcr) {
    struct gralloc_handle_t *hnd = gralloc_handle(handle);
    int ystride, cstride;
    void *addr = 0;
    int err;

    log_v("handle %p, hnd %p, usage 0x%x", handle, hnd, usage);

    err = gralloc_gbm_bo_lock(handle, usage, x, y, w, h, &addr);
    if (err)
        return err;

    memset(ycbcr->reserved, 0, sizeof(ycbcr->reserved));

    switch (hnd->format) {
    case HAL_PIXEL_FORMAT_YCbCr_420_888:
        ystride = cstride = hnd->stride;
        ycbcr->y = addr;
        ycbcr->cb = (unsigned char *)addr + ystride * hnd->height;
        ycbcr->cr = (unsigned char *)addr + ystride * hnd->height + 1;
        ycbcr->ystride = ystride;
        ycbcr->cstride = cstride;
        ycbcr->chroma_step = 2;
        break;
    case HAL_PIXEL_FORMAT_YCrCb_420_SP:
        ystride = cstride = hnd->stride;
        ycbcr->y = addr;
        ycbcr->cr = (unsigned char *)addr + ystride * hnd->height;
        ycbcr->cb = (unsigned char *)addr + ystride * hnd->height + 1;
        ycbcr->ystride = ystride;
        ycbcr->cstride = cstride;
        ycbcr->chroma_step = 2;
        break;
    case HAL_PIXEL_FORMAT_YV12:
        ystride = hnd->stride;
        cstride = ALIGN(ystride / 2, 16);
        ycbcr->y = addr;
        ycbcr->cr = (unsigned char *)addr + ystride * hnd->height;
        ycbcr->cb = (unsigned char *)addr + ystride * hnd->height + cstride * hnd->height / 2;
        ycbcr->ystride = ystride;
        ycbcr->cstride = cstride;
        ycbcr->chroma_step = 1;
        break;
    default:
        log_e("Can not lock buffer, invalid format: 0x%x", hnd->format);
        return -EINVAL;
    }

    return 0;
}

int gralloc_gbm_bo_lock_async(buffer_handle_t handle, int usage, int x, int y, int w, int h, void **addr, int fence_fd) {
    // Waiting for fence signal
    if (fence_fd >= 0) {
        int err = sync_wait(fence_fd, 3000);
        if (err < 0) return err;
        close(fence_fd);
    }
    return gralloc_gbm_bo_lock(handle, usage, x, y, w, h, addr);
}

int gralloc_gbm_bo_unlock_async(buffer_handle_t handle, int *fence_fd) {
    int ret = gralloc_gbm_bo_unlock(handle);
    if (ret != 0) {
        return ret;
    }
    
    if (fence_fd) {
        *fence_fd = -1;
    }
    return 0;
}

int gralloc_gbm_bo_lock_async_ycbcr(buffer_handle_t handle, int usage, int x, int y, int w, int h, struct android_ycbcr *ycbcr, int fence_fd) {
    // Waiting for fence signal
    if (fence_fd >= 0) {
        int err = sync_wait(fence_fd, 3000); // timeout: 3s
        if (err < 0) {
            log_e("sync_wait failed: %s", strerror(-err));
            return err;
        }
        close(fence_fd);
    }
    return gralloc_gbm_bo_lock_ycbcr(handle, usage, x, y, w, h, ycbcr);
}

int gralloc_gm_buffer_import(buffer_handle_t buffer_handle) {
    struct gbm_bo *bo;
    struct gbm_device *dev = nullptr;
    struct gralloc_handle_t *handle = gralloc_handle(buffer_handle);
#ifdef GBM_BO_IMPORT_FD_MODIFIER
    struct gbm_import_fd_modifier_data data;
#else
    struct gbm_import_fd_data data;
#endif

    if (!buffer_handle || !handle) {
        log_e("Invalid buffer_handle_t or gralloc_handle_t.");
        return -EINVAL;
    }

    {
        std::lock_guard<std::mutex> lock(gbm_bo_map_mutex);
        if (gbm_bo_handle_map.count(buffer_handle)) {
            log_e("Duplicated buffer was requested to be imported.");
            return -EINVAL;
        }
    }

    gralloc_gbm_device_create(_gbm_dev_fd, &dev);
    if (!dev) {
        log_e("Invalid GBM device.");
        return -EINVAL;
    }

    if (handle->prime_fd < 0) {
        log_e("The input handle has an invalid prime_fd (%d)", handle->prime_fd);
        return -EINVAL;
    }

    if (handle->format == HAL_PIXEL_FORMAT_BLOB) {
        std::lock_guard<std::mutex> lock(heap_buf_mutex);
        heap_buf_map[buffer_handle] = { gralloc_blob_size(handle), nullptr, 0, 0 };
        return 0;
    }

    int format = gralloc_gm_android_format_to_gbm_format(handle->format);
    if (format == 0) {
        log_e("Unsupported format: %d", handle->format);
        return -EINVAL;
    }

    memset(&data, 0, sizeof(data));
    data.width = handle->width;
    data.height = handle->height;
    data.format = format;
    
    if (handle->usage & GRALLOC_USAGE_CURSOR) {
        data.width = ALIGN(MAX(handle->width, 64), 16);
        data.height = ALIGN(MAX(handle->height, 64), 16);
    }

    /* Adjust the width and height for a GBM GR88 YUV420 backing buffer */
    if (handle->format == HAL_PIXEL_FORMAT_YV12 ||
        handle->format == HAL_PIXEL_FORMAT_YCbCr_420_888 ||
        handle->format == HAL_PIXEL_FORMAT_YCrCb_420_SP) {
        data.width = ALIGN(handle->width, 32) / 2;
        data.height = handle->height + ALIGN(handle->height, 2) / 2;
    }

    uint32_t stride = handle->stride;
    uint32_t raw_w, raw_h;
    if (gralloc_raw_layout(handle->format, handle->width, handle->height, &raw_w, &raw_h)) {
        data.format = format = GBM_FORMAT_R8;
        data.width = raw_w;
        data.height = raw_h;
    }

#ifdef GBM_BO_IMPORT_FD_MODIFIER
    data.num_fds = 1;
    data.fds[0] = handle->prime_fd;
    data.strides[0] = stride;
    data.modifier = handle->modifier;
    bo = gbm_priv_ops.gbm_bo_import(dev, GBM_BO_IMPORT_FD_MODIFIER, &data, 0);
#else
    data.fd = handle->prime_fd;
    data.stride = stride;
    bo = gbm_priv_ops.gbm_bo_import(dev, GBM_BO_IMPORT_FD, &data, 0);
#endif

    if (!bo) {
        log_e("gbm_bo_import failed: %s (width=%d, height=%d, format=%d, stride=%d)",
              strerror(errno), data.width, data.height, format, 
              #ifdef GBM_BO_IMPORT_FD_MODIFIER
              data.strides[0]
              #else
              data.stride
              #endif
              );
        return -EINVAL;
    }

    {
        std::lock_guard<std::mutex> lock(gbm_bo_map_mutex);
        if (!gbm_bo_handle_map.emplace(buffer_handle, bo).second) {
            gbm_priv_ops.gbm_bo_destroy(bo);
            log_e("Duplicated buffer was requested to be imported.");
            return -EINVAL;
        }
    }

    log_v("imported buffer: bo %p, prime_fd=%d, width=%d, height=%d, handle->stride=%d, format=%d",
        bo, handle->prime_fd, handle->width, handle->height, handle->stride, format);

    return 0;

}

int gralloc_gm_buffer_free(buffer_handle_t handle) {
    {
        std::lock_guard<std::mutex> lock(heap_buf_mutex);
        if (heap_buf *hb = gralloc_heap_buf(handle)) {
            if (hb->addr)
                munmap(hb->addr, hb->size);
            heap_buf_map.erase(handle);
            return 0;
        }
    }

    auto hnd = gralloc_handle(handle);
    if (!hnd) {
        log_e("Failed to convert buffer_handle_t to gralloc_handle_t");
        return -EINVAL;
    }

    struct gbm_bo *bo;
    {
        std::lock_guard<std::mutex> lock(gbm_bo_map_mutex);
        auto it = gbm_bo_handle_map.find(handle);
        if (it == gbm_bo_handle_map.end()) {
            log_e("Failed to get BO from handle %p", handle);
            return -EINVAL;
        }
        bo = it->second;
        gbm_bo_handle_map.erase(it);
    }

    {
        std::lock_guard<std::mutex> lock(gbm_bo_lock_mutex);
        gbm_priv_ops.gbm_bo_destroy(bo);
    }

    log_v("freed buffer: prime_fd=%d, width=%d, height=%d, hnd->stride=%d",
        hnd->prime_fd, hnd->width, hnd->height, hnd->stride);

    return 0;
}

__attribute__((destructor)) void _cleanup_all() {
    _gbm_dev_fd = -1;
    if (_gbm_dev) {
        gbm_priv_ops.gbm_device_destroy(_gbm_dev);
        _gbm_dev = nullptr;
    }
}