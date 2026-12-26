#pragma once

#include <stddef.h>
#include <stdint.h>

#define RIL_NV_SIZE (2u * 1024u * 1024u)
#ifndef RIL_NV_PATH
#define RIL_NV_PATH "/mnt/vendor/efs/nv_data.bin"
#endif
#ifndef RIL_NV_BACKUP
#define RIL_NV_BACKUP "/mnt/vendor/efs/.nv_data.bak"
#endif
#ifndef RIL_DATA_DIR
#define RIL_DATA_DIR "/data/vendor/xmm"
#endif

int ril_nv_load(const char *path, uint8_t **image, size_t size);
int ril_nv_transfer(uint32_t offset, uint8_t *read_buf, const uint8_t *write_buf, size_t len);
void ril_nv_reset(void);
