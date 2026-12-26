#include <stdio.h>
#include <string.h>

#include <ui/GraphicBuffer.h>

using namespace android;

struct Fmt { const char* name; PixelFormat fmt; uint32_t w, h; };
struct Use { const char* name; uint64_t usage; };

int main() {
    const Fmt fmts[] = {
        {"RGBA_8888", HAL_PIXEL_FORMAT_RGBA_8888, 1280, 736},
        {"RGBX_8888", HAL_PIXEL_FORMAT_RGBX_8888, 1280, 736},
        {"BGRA_8888", HAL_PIXEL_FORMAT_BGRA_8888, 1280, 736},
        {"RGB_565", HAL_PIXEL_FORMAT_RGB_565, 1280, 736},
        {"RGB_888", HAL_PIXEL_FORMAT_RGB_888, 1280, 736},
        {"BLOB", HAL_PIXEL_FORMAT_BLOB, 1 << 20, 1},
        {"YV12", HAL_PIXEL_FORMAT_YV12, 1280, 720},
        {"YCrCb_420_SP", HAL_PIXEL_FORMAT_YCrCb_420_SP, 1280, 720},
        {"YCbCr_420_888", HAL_PIXEL_FORMAT_YCbCr_420_888, 1280, 720},
        {"YCbCr_422_SP", HAL_PIXEL_FORMAT_YCbCr_422_SP, 1280, 720},
        {"Y8", HAL_PIXEL_FORMAT_Y8, 1280, 720},
        {"Y16", HAL_PIXEL_FORMAT_Y16, 1280, 720},
        {"RAW16", HAL_PIXEL_FORMAT_RAW16, 1280, 720},
        {"IMPL_DEFINED", HAL_PIXEL_FORMAT_IMPLEMENTATION_DEFINED, 1280, 720},
    };
    const Use uses[] = {
        {"cpu", GRALLOC_USAGE_SW_READ_OFTEN | GRALLOC_USAGE_SW_WRITE_OFTEN},
        {"tex", GRALLOC_USAGE_HW_TEXTURE},
        {"tex+cpu", GRALLOC_USAGE_HW_TEXTURE | GRALLOC_USAGE_SW_WRITE_OFTEN},
        {"render", GRALLOC_USAGE_HW_RENDER | GRALLOC_USAGE_HW_TEXTURE},
        {"hwc", GRALLOC_USAGE_HW_COMPOSER | GRALLOC_USAGE_HW_TEXTURE},
        {"vdec", (1ULL << 22) | GRALLOC_USAGE_HW_TEXTURE},
        {"venc", GRALLOC_USAGE_HW_VIDEO_ENCODER | GRALLOC_USAGE_SW_READ_OFTEN},
        {"camera", GRALLOC_USAGE_HW_CAMERA_WRITE | GRALLOC_USAGE_HW_TEXTURE},
    };

    printf("%-14s", "");
    for (auto& u : uses) printf(" %-8s", u.name);
    printf("\n");
    for (auto& f : fmts) {
        printf("%-14s", f.name);
        for (auto& u : uses) {
            sp<GraphicBuffer> gb = sp<GraphicBuffer>::make(f.w, f.h, f.fmt, 1, u.usage, "probe");
            const char* r = "FAIL";
            if (gb->initCheck() == NO_ERROR) {
                r = "ok";
                if (u.usage & (GRALLOC_USAGE_SW_WRITE_OFTEN | GRALLOC_USAGE_SW_READ_OFTEN)) {
                    void* p = nullptr;
                    if (gb->lock(u.usage & (GRALLOC_USAGE_SW_WRITE_OFTEN | GRALLOC_USAGE_SW_READ_OFTEN), &p) ||
                        !p) {
                        r = "nolock";
                    } else {
                        memset(p, 0x5a, 64);
                        gb->unlock();
                    }
                }
            }
            printf(" %-8s", r);
        }
        printf("\n");
    }
    return 0;
}
