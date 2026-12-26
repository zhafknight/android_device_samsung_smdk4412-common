#include "ril_nv.h"
#include "ril_log.h"

#include <errno.h>
#include <fcntl.h>
#include <openssl/md5.h>
#include <openssl/sha.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define SHADOW RIL_DATA_DIR "/nv.bin"

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static uint8_t *nv;
struct nv_header {
    uint8_t origin[SHA256_DIGEST_LENGTH];
    uint8_t checksum[SHA256_DIGEST_LENGTH];
};
static struct nv_header header;

static int read_file(const char *path, void *data, size_t size) {
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return -errno;
    struct stat st;
    int rc = -EINVAL;
    if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size == (off_t)size) {
        size_t pos = 0;
        while (pos < size) {
            ssize_t n = read(fd, (uint8_t *)data + pos, size - pos);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            pos += n;
        }
        rc = pos == size ? 0 : -EIO;
    }
    close(fd);
    return rc;
}

static int load_base(const char *path, uint8_t *data) {
    int rc = read_file(path, data, RIL_NV_SIZE);
    if (rc) return rc;
    size_t i = 1;
    while (i < RIL_NV_SIZE && data[i] == data[0]) ++i;
    if (i == RIL_NV_SIZE) return -EBADMSG;

    char sidecar[512], expected[35] = {0};
    if (snprintf(sidecar, sizeof(sidecar), "%s.md5", path) >= (int)sizeof(sidecar))
        return -ENAMETOOLONG;
    int fd = open(sidecar, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return -errno;
    ssize_t n = read(fd, expected, sizeof(expected));
    close(fd);
    if (n < 32 || n > 34) return -EBADMSG;
    for (ssize_t k = 32; k < n; ++k)
        if (expected[k] && expected[k] != '\r' && expected[k] != '\n') return -EBADMSG;

    static const char suffix[] = "Samsung_Android_RIL";
    uint8_t digest[MD5_DIGEST_LENGTH];
    char hex[33];
    MD5_CTX ctx;
    MD5_Init(&ctx);
    MD5_Update(&ctx, data, RIL_NV_SIZE);
    MD5_Update(&ctx, suffix, sizeof(suffix) - 1);
    MD5_Final(digest, &ctx);
    for (size_t j = 0; j < sizeof(digest); ++j)
        snprintf(hex + 2 * j, 3, "%02x", digest[j]);
    return strncasecmp(hex, expected, 32) == 0 ? 0 : -EBADMSG;
}

static int load_locked(const char *path) {
    if (nv) return 0;
    uint8_t *data = malloc(RIL_NV_SIZE);
    if (!data) return -ENOMEM;
    int rc = load_base(path, data);
    if (rc && strcmp(path, RIL_NV_PATH) == 0) {
        RLOGW_("NV primary unavailable or invalid, checking EFS backup");
        rc = load_base(RIL_NV_BACKUP, data);
    }
    if (rc) {
        free(data);
        return rc;
    }
    SHA256(data, RIL_NV_SIZE, header.origin);
    size_t size = sizeof(header) + RIL_NV_SIZE;
    uint8_t *saved = malloc(size);
    if (!saved) {
        free(data);
        return -ENOMEM;
    }
    rc = read_file(SHADOW, saved, size);
    if (!rc && memcmp(saved, header.origin, sizeof(header.origin)) == 0) {
        SHA256(saved + sizeof(header), RIL_NV_SIZE, header.checksum);
        if (!memcmp(saved, &header, sizeof(header)))
            memcpy(data, saved + sizeof(header), RIL_NV_SIZE);
        else
            rc = -EBADMSG;
    }
    if (rc && rc != -ENOENT) RLOGW_("NV shadow rejected (%d), using verified EFS image", rc);
    free(saved);
    nv = data;
    return 0;
}

static int save_locked(uint8_t *next) {
    SHA256(next, RIL_NV_SIZE, header.checksum);
    int dir = open(RIL_DATA_DIR, O_DIRECTORY | O_RDONLY | O_CLOEXEC);
    if (dir < 0) return -errno;
    int fd = openat(dir, "nv.tmp", O_WRONLY | O_TRUNC | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
    int rc = -EIO;
    if (fd >= 0) {
        if (write(fd, &header, sizeof(header)) == (ssize_t)sizeof(header) &&
            write(fd, next, RIL_NV_SIZE) == RIL_NV_SIZE && !fsync(fd) &&
            !renameat(dir, "nv.tmp", dir, "nv.bin")) {
            memcpy(nv, next, RIL_NV_SIZE);
            if (!fsync(dir)) rc = 0;
        } else {
            unlinkat(dir, "nv.tmp", 0);
        }
        close(fd);
    }
    close(dir);
    return rc;
}

int ril_nv_load(const char *path, uint8_t **image, size_t size) {
    if (!image || !path || size != RIL_NV_SIZE) return -EINVAL;
    pthread_mutex_lock(&lock);
    int rc = load_locked(path);
    if (!rc) {
        *image = malloc(size);
        if (*image) memcpy(*image, nv, size);
        else rc = -ENOMEM;
    }
    pthread_mutex_unlock(&lock);
    return rc;
}

int ril_nv_transfer(uint32_t offset, uint8_t *read_buf, const uint8_t *write_buf, size_t len) {
    if (!!read_buf == !!write_buf || !len || offset > RIL_NV_SIZE || len > RIL_NV_SIZE - offset)
        return -EINVAL;
    pthread_mutex_lock(&lock);
    int rc = load_locked(RIL_NV_PATH);
    if (!rc && read_buf) memcpy(read_buf, nv + offset, len);
    if (!rc && write_buf && memcmp(nv + offset, write_buf, len)) {
        uint8_t *next = malloc(RIL_NV_SIZE);
        if (next) {
            memcpy(next, nv, RIL_NV_SIZE);
            memcpy(next + offset, write_buf, len);
            rc = save_locked(next);
            free(next);
        } else rc = -ENOMEM;
    }
    pthread_mutex_unlock(&lock);
    return rc;
}

void ril_nv_reset(void) {
    pthread_mutex_lock(&lock);
    free(nv);
    nv = NULL;
    pthread_mutex_unlock(&lock);
}
