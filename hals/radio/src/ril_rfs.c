#include "ril_rfs.h"

#include "ril_nv.h"
#include "ril_transport.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <pthread.h>
#include <string.h>

static pthread_mutex_t g_rfs_lock = PTHREAD_MUTEX_INITIALIZER;
static struct ril_rfs_dispatch_stats g_rfs_stats;

static uint32_t get_u32le(const uint8_t *bytes) {
    return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) |
           ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

int ril_rfs_dispatch(const uint8_t *frame, size_t length,
                     struct ril_rfs_request *request) {
    if (!frame || length < 6 || get_u32le(frame) != length) {
        pthread_mutex_lock(&g_rfs_lock);
        ++g_rfs_stats.malformed;
        pthread_mutex_unlock(&g_rfs_lock);
        return -1;
    }
    uint8_t command = frame[4];
    if (command < RIL_RFS_NV_READ || command > RIL_RFS_NV_WRITE_ALL) {
        pthread_mutex_lock(&g_rfs_lock);
        ++g_rfs_stats.unknown;
        pthread_mutex_unlock(&g_rfs_lock);
        return 0;
    }
    if (request) {
        request->command = (enum ril_rfs_command)command;
        request->sequence = frame[5];
        request->payload = frame + 6;
        request->payload_length = length - 6;
    }
    pthread_mutex_lock(&g_rfs_lock);
    ++g_rfs_stats.commands[command];
    pthread_mutex_unlock(&g_rfs_lock);
    return 1;
}

void ril_rfs_get_dispatch_stats(struct ril_rfs_dispatch_stats *out) {
    if (!out) return;
    pthread_mutex_lock(&g_rfs_lock);
    *out = g_rfs_stats;
    pthread_mutex_unlock(&g_rfs_lock);
}

#define FILE_WINDOW 4096u
#define FILE_LIMIT (16u * 1024u * 1024u)
#define HANDLE_COUNT 32u
#define PATH_FIELD 1024u

struct handle { int fd; DIR *dir; int used; };
static struct handle handles[HANDLE_COUNT];
static pthread_mutex_t io_lock = PTHREAD_MUTEX_INITIALIZER;

static void put32(uint8_t *p, uint32_t v) {
    for (unsigned i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> (8*i));
}

static int release(struct handle *h) {
    h->used = 0;
    return h->dir ? closedir(h->dir) : close(h->fd);
}

void ril_rfs_reset(void) {
    pthread_mutex_lock(&io_lock);
    for (unsigned i = 0; i < HANDLE_COUNT; ++i)
        if (handles[i].used) release(&handles[i]);
    ril_nv_reset();
    pthread_mutex_unlock(&io_lock);
}

static int allocate(int fd, int directory) {
    if (fd < 0) return -1;
    for (unsigned i = 0; i < HANDLE_COUNT; ++i) {
        if (handles[i].used) continue;
        DIR *dir = directory ? fdopendir(fd) : NULL;
        if (directory && !dir) {
            close(fd);
            return -1;
        }
        handles[i] = (struct handle){fd, dir, 1};
        return (int)i + 1;
    }
    close(fd);
    errno = EMFILE;
    return -1;
}

struct path { int parent; char name[PATH_FIELD + 1]; };

static int resolve(struct path *out, const uint8_t *field, size_t available) {
    errno = EINVAL;
    if (available < 4) return -1;
    size_t n = get_u32le(field);
    if (!n || n > PATH_FIELD || n > available - 4) return -1;
    const uint8_t *p = field + 4;
    if (!p[n-1]) --n;
    if (!n || memchr(p, 0, n)) return -1;
    char path[PATH_FIELD + 1];
    memcpy(path, p, n);
    path[n] = 0;
    char *part = path;
    if (!strncmp(part, "/efs/", 5)) part += 5;
    else if (!strcmp(part, "/efs")) part += 4;
    else if (*part == '/') return -1;
    int parent = open(RIL_DATA_DIR "/rfs", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (parent < 0) return -1;
    for (;;) {
        char *end = strchr(part, '/');
        if (end) *end = 0;
        if (!strcmp(part, "..") || !strcmp(part, ".") || (!*part && end)) {
            close(parent);
            errno = EINVAL;
            return -1;
        }
        if (!end || !end[1]) break;
        int next = openat(parent, part, O_DIRECTORY | O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
        close(parent);
        if (next < 0) return -1;
        parent = next;
        part = end + 1;
    }
    out->parent = parent;
    if (!*part) part = ".";
    memcpy(out->name, part, strlen(part) + 1);
    return 0;
}

static int open_file(struct path *path, uint32_t flags) {
    int allowed = O_ACCMODE | O_APPEND | O_CREAT | O_EXCL | O_TRUNC;
    int fd = openat(path->parent, path->name, (flags & allowed) |
                    O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK | O_DSYNC, 0600);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode)) {
        close(fd);
        errno = EINVAL;
        return -1;
    }
    return fd;
}

static int write_file(int fd, const uint8_t *p, size_t available, uint32_t size) {
    struct stat st;
    if (size > available || size > 512u * 1024u) { errno = EINVAL; return -1; }
    if (fstat(fd, &st)) return -1;
    off_t pos = (fcntl(fd, F_GETFL) & O_APPEND) ? st.st_size : lseek(fd, 0, SEEK_CUR);
    if (pos < 0 || pos > (off_t)(FILE_LIMIT - size)) { errno = EFBIG; return -1; }
    return (int)write(fd, p, size);
}

static void encode_time(uint8_t *p, time_t t) {
    struct tm tm;
    if (!localtime_r(&t, &tm)) return;
    p[0] = tm.tm_year - 100;
    p[1] = tm.tm_mon + 1;
    p[2] = tm.tm_mday;
    p[3] = tm.tm_hour;
    p[4] = tm.tm_min;
    p[5] = tm.tm_sec;
}

static int info(uint8_t *out, const struct stat *st) {
    if (!S_ISDIR(st->st_mode) && !S_ISREG(st->st_mode)) { errno = EINVAL; return -1; }
    out[10] = S_ISDIR(st->st_mode) ? 1 : 2;
    put32(out + 12, st->st_size);
    encode_time(out + 16, st->st_mtime);
    encode_time(out + 22, st->st_atime);
    return 0;
}

static int file_op(const struct ril_rfs_request *r, uint8_t *out, struct path *path) {
    const uint8_t *p = r->payload;
    size_t n = r->payload_length;
    errno = EINVAL;
    if (n < 4) return -1;
    uint32_t a = get_u32le(p);
    uint32_t b = n >= 8 ? get_u32le(p+4) : 0;
    struct stat st;
    int fd, rc;
    if ((r->command >= RIL_RFS_READ_FILE && r->command <= RIL_RFS_CLOSE_FILE) ||
        r->command == RIL_RFS_READ_DIRECTORY || r->command == RIL_RFS_CLOSE_DIRECTORY ||
        r->command == RIL_RFS_FTRUNCATE_FILE || r->command == RIL_RFS_GET_FILE_INFO_BY_HANDLE) {
        if (a == 0 || a > HANDLE_COUNT || !handles[a-1].used) { errno = EBADF; return -1; }
        struct handle *h = &handles[a-1];
        fd = h->fd;
        if (h->dir) {
            if (r->command == RIL_RFS_CLOSE_DIRECTORY) return release(h);
            if (r->command != RIL_RFS_READ_DIRECTORY) { errno = EBADF; return -1; }
            errno = 0;
            struct dirent *e;
            do {
                e = readdir(h->dir);
                if (!e) return -1;
            } while (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."));
            size_t len = strlen(e->d_name);
            if (len >= PATH_FIELD) { errno = ENAMETOOLONG; return -1; }
            put32(out + 10, len);
            memcpy(out + 14, e->d_name, len);
            return 0;
        }
        switch (r->command) {
        case RIL_RFS_CLOSE_FILE: return release(h);
        case RIL_RFS_READ_FILE:
            if (n < 8 || b > FILE_WINDOW) return -1;
            return (int)read(fd, out + 14, b);
        case RIL_RFS_WRITE_FILE:
            return n < 8 ? -1 : write_file(fd, p+8, n-8, b);
        case RIL_RFS_LSEEK_FILE:
            if (n < 12 || get_u32le(p+8) > SEEK_END) return -1;
            return (int)lseek(fd, (int32_t)b, get_u32le(p+8));
        case RIL_RFS_FTRUNCATE_FILE:
            if (n < 8 || b > FILE_LIMIT) return -1;
            return ftruncate(fd, b);
        case RIL_RFS_GET_FILE_INFO_BY_HANDLE:
            return fstat(fd, &st) ? -1 : info(out, &st);
        default: errno = EBADF; return -1;
        }
    }
    size_t skip = r->command == RIL_RFS_OPEN_FILE || r->command == RIL_RFS_PUT_FILE ? 4 : 0;
    if (resolve(path, p+skip, n-skip)) return -1;
    int parent = path->parent;
    const char *name = path->name;
    errno = EINVAL;
    switch (r->command) {
    case RIL_RFS_CREATE_FILE: return allocate(open_file(path, O_CREAT | O_WRONLY | O_TRUNC), 0);
    case RIL_RFS_OPEN_FILE: return allocate(open_file(path, a), 0);
    case RIL_RFS_GET_FILE_INFO:
        return fstatat(parent, name, &st, AT_SYMLINK_NOFOLLOW) ? -1 : info(out, &st);
    case RIL_RFS_MAKE_DIRECTORY: return mkdirat(parent, name, 0700);
    case RIL_RFS_DELETE_FILE: return unlinkat(parent, name, 0);
    case RIL_RFS_REMOVE_DIRECTORY: return unlinkat(parent, name, AT_REMOVEDIR);
    case RIL_RFS_OPEN_DIRECTORY:
        return allocate(openat(parent, name, O_DIRECTORY | O_NOFOLLOW | O_RDONLY | O_CLOEXEC), 1);
    case RIL_RFS_RENAME_FILE: {
        struct path dst;
        if (n < 1028 || resolve(&dst, p+1028, n-1028)) return -1;
        rc = renameat(parent, name, dst.parent, dst.name);
        close(dst.parent);
        return rc;
    }
    case RIL_RFS_GET_FILE:
        if (n < 1032 || get_u32le(p+1028) > FILE_WINDOW) return -1;
        fd = open_file(path, O_RDONLY);
        if (fd < 0) return -1;
        rc = (int)read(fd, out+14, get_u32le(p+1028));
        close(fd);
        return rc;
    case RIL_RFS_PUT_FILE:
        if (n < 1036 || get_u32le(p+1032) > n-1036 || get_u32le(p+1032) > 512u*1024u)
            return -1;
        fd = open_file(path, a);
        if (fd < 0) return -1;
        rc = write_file(fd, p+1036, n-1036, get_u32le(p+1032));
        close(fd);
        return rc;
    default: return -1;
    }
}

int ril_rfs_respond(const uint8_t *frame, size_t length) {
    struct ril_rfs_request r;
    if (ril_rfs_dispatch(frame, length, &r) != 1) return -1;
    uint8_t out[14 + FILE_WINDOW] = {0};
    size_t size = 14;
    out[4] = r.command;
    out[5] = r.sequence;
    pthread_mutex_lock(&io_lock);
    if (r.command <= RIL_RFS_NV_WRITE || r.command == RIL_RFS_NV_WRITE_ALL) {
        int reading = r.command == RIL_RFS_NV_READ;
        out[4] = reading ? RIL_RFS_NV_READ : RIL_RFS_NV_WRITE;
        size = reading ? 527 : 15;
        if (r.payload_length >= 8) {
            uint32_t offset = get_u32le(r.payload), count = get_u32le(r.payload+4);
            put32(out+7, offset);
            if ((reading ? count <= 512 : count <= r.payload_length-8) &&
                !ril_nv_transfer(offset, reading ? out+15 : NULL, reading ? NULL : r.payload+8, count)) {
                out[6] = 1;
                put32(out+11, count);
            }
        }
    } else {
        struct path path = {.parent = -1};
        int rc = file_op(&r, out, &path);
        int error = rc < 0 ? errno : 0;
        if (path.parent >= 0) close(path.parent);
        size_t result_at = 6, error_at = 10;
        switch (r.command) {
        case RIL_RFS_GET_FILE: case RIL_RFS_READ_FILE: size = sizeof(out); break;
        case RIL_RFS_GET_FILE_INFO: case RIL_RFS_GET_FILE_INFO_BY_HANDLE:
            size = 32; error_at = 28; break;
        case RIL_RFS_READ_DIRECTORY: size = 1042; error_at = 1038; break;
        case RIL_RFS_PUT_FILE: case RIL_RFS_LSEEK_FILE:
            size = 18; result_at = 10; error_at = 14; break;
        default: break;
        }
        put32(out + result_at, rc);
        put32(out + error_at, error);
    }
    pthread_mutex_unlock(&io_lock);
    put32(out, size);
    return ril_transport_send_rfs(out, size);
}
