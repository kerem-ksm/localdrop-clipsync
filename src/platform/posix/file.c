/*
 * posix/file.c — POSIX dosya API'si (Linux + macOS).
 */
#define _POSIX_C_SOURCE 200809L
#define _FILE_OFFSET_BITS 64
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE
#endif

#include <errno.h>
#include <fcntl.h>
#include <stdio.h> /* rename */
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/types.h>
#include <unistd.h>

#include "core/error.h"
#include "platform/platform.h"

struct ld_file {
    int fd;
};

static int map_errno(int e)
{
    switch (e) {
    case ENOSPC:
#ifdef EDQUOT
    case EDQUOT:
#endif
        return LD_ERR_NOSPACE;
    case EEXIST:
        return LD_ERR_EXISTS;
    case ENOENT:
        return LD_ERR_NOTFOUND;
    default:
        return LD_ERR_IO;
    }
}

static int wrap_fd(int fd, ld_file_t **out)
{
    ld_file_t *f = malloc(sizeof *f);
    if (!f) {
        close(fd);
        return LD_ERR_NOMEM;
    }
    f->fd = fd;
    *out  = f;
    return LD_OK;
}

int ld_file_open_read(const char *path, ld_file_t **out, uint64_t *size, int64_t *mtime)
{
    int fd;
    do {
        fd = open(path, O_RDONLY | O_CLOEXEC);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0)
        return map_errno(errno);

    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        return LD_ERR_ARG;
    }
    if (size)
        *size = (uint64_t)st.st_size;
    if (mtime)
        *mtime = (int64_t)st.st_mtime;
#if defined(POSIX_FADV_SEQUENTIAL) && !defined(__APPLE__)
    posix_fadvise(fd, 0, 0, POSIX_FADV_SEQUENTIAL);
#endif
    return wrap_fd(fd, out);
}

int ld_file_create_excl(const char *path, ld_file_t **out)
{
    int fd;
    do {
        fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0)
        return map_errno(errno);
    return wrap_fd(fd, out);
}

long ld_file_read(ld_file_t *f, void *buf, size_t len)
{
    ssize_t r;
    do {
        r = read(f->fd, buf, len);
    } while (r < 0 && errno == EINTR);
    return r < 0 ? LD_ERR_IO : (long)r;
}

int ld_file_write_all(ld_file_t *f, const void *buf, size_t len)
{
    const char *p = buf;
    while (len > 0) {
        ssize_t r = write(f->fd, p, len);
        if (r < 0 && errno == EINTR)
            continue;
        if (r < 0)
            return map_errno(errno);
        if (r == 0)
            return LD_ERR_IO;
        p += r;
        len -= (size_t)r;
    }
    return LD_OK;
}

int ld_file_sync(ld_file_t *f) { return fsync(f->fd) == 0 ? LD_OK : LD_ERR_IO; }

void ld_file_close(ld_file_t *f)
{
    if (!f)
        return;
    close(f->fd);
    free(f);
}

int ld_file_remove(const char *path)
{
    return unlink(path) == 0 ? LD_OK : map_errno(errno);
}

int ld_file_rename_noreplace(const char *from, const char *to)
{
    /* link() hedef varsa atomik olarak EEXIST ile başarısız olur. */
    if (link(from, to) == 0) {
        unlink(from);
        return LD_OK;
    }
    if (errno == EEXIST)
        return LD_ERR_EXISTS;
    /* Sabit bağlantıyı desteklemeyen dosya sistemleri (FAT, bazı FUSE)
     * için yedek: kontrol et + rename (küçük bir yarış penceresi var). */
    if (access(to, F_OK) == 0)
        return LD_ERR_EXISTS;
    return rename(from, to) == 0 ? LD_OK : map_errno(errno);
}

int ld_path_exists(const char *path) { return access(path, F_OK) == 0; }

int ld_mkdir(const char *path)
{
    if (mkdir(path, 0755) == 0 || errno == EEXIST)
        return LD_OK;
    return map_errno(errno);
}

int ld_disk_free(const char *dir, uint64_t *bytes)
{
    struct statvfs sv;
    if (statvfs(dir, &sv) != 0)
        return LD_ERR_IO;
    *bytes = (uint64_t)sv.f_bavail * (uint64_t)sv.f_frsize;
    return LD_OK;
}
