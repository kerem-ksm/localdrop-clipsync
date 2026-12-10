/*
 * win32/file.c — UTF-8 yollarla Win32 dosya API'si (CreateFileW vb.).
 */
#include <windows.h>
#include <stdlib.h>

#include "core/error.h"
#include "platform/platform.h"
#include "win32_util.h"

/* ---- UTF-8 <-> UTF-16 ------------------------------------------------ */

wchar_t *ld_win_to_wide(const char *utf8)
{
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, -1, NULL, 0);
    if (n <= 0)
        return NULL;
    wchar_t *w = malloc((size_t)n * sizeof *w);
    if (w && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, -1, w, n) <= 0) {
        free(w);
        return NULL;
    }
    return w;
}

char *ld_win_to_utf8(const wchar_t *wide)
{
    int n = WideCharToMultiByte(CP_UTF8, 0, wide, -1, NULL, 0, NULL, NULL);
    if (n <= 0)
        return NULL;
    char *s = malloc((size_t)n);
    if (s && WideCharToMultiByte(CP_UTF8, 0, wide, -1, s, n, NULL, NULL) <= 0) {
        free(s);
        return NULL;
    }
    return s;
}

/* ---- Dosya ----------------------------------------------------------- */

struct ld_file {
    HANDLE h;
};

/* FILETIME (1601'den beri 100 ns) → Unix epoch saniye */
static int64_t filetime_to_unix(const FILETIME *ft)
{
    uint64_t t = ((uint64_t)ft->dwHighDateTime << 32) | ft->dwLowDateTime;
    return (int64_t)(t / 10000000ull) - 11644473600ll;
}

static int map_error(DWORD e)
{
    switch (e) {
    case ERROR_DISK_FULL:
    case ERROR_HANDLE_DISK_FULL:
        return LD_ERR_NOSPACE;
    case ERROR_FILE_EXISTS:
    case ERROR_ALREADY_EXISTS:
        return LD_ERR_EXISTS;
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
        return LD_ERR_NOTFOUND;
    default:
        return LD_ERR_IO;
    }
}

static int open_handle(const char *path, DWORD access, DWORD share, DWORD disp,
                       DWORD flags, ld_file_t **out)
{
    wchar_t *w = ld_win_to_wide(path);
    if (!w)
        return LD_ERR_ARG;
    HANDLE h = CreateFileW(w, access, share, NULL, disp, flags, NULL);
    DWORD err = GetLastError();
    free(w);
    if (h == INVALID_HANDLE_VALUE)
        return map_error(err);

    ld_file_t *f = malloc(sizeof *f);
    if (!f) {
        CloseHandle(h);
        return LD_ERR_NOMEM;
    }
    f->h = h;
    *out = f;
    return LD_OK;
}

int ld_file_open_read(const char *path, ld_file_t **out, uint64_t *size, int64_t *mtime)
{
    ld_file_t *f;
    int r = open_handle(path, GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING,
                        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, &f);
    if (r != LD_OK)
        return r;

    BY_HANDLE_FILE_INFORMATION info;
    if (!GetFileInformationByHandle(f->h, &info) ||
        (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
        ld_file_close(f);
        return LD_ERR_ARG;
    }
    if (size)
        *size = ((uint64_t)info.nFileSizeHigh << 32) | info.nFileSizeLow;
    if (mtime)
        *mtime = filetime_to_unix(&info.ftLastWriteTime);
    *out = f;
    return LD_OK;
}

int ld_file_create_excl(const char *path, ld_file_t **out)
{
    return open_handle(path, GENERIC_WRITE, 0, CREATE_NEW,
                       FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, out);
}

long ld_file_read(ld_file_t *f, void *buf, size_t len)
{
    DWORD want = len > 0x40000000u ? 0x40000000u : (DWORD)len;
    DWORD got  = 0;
    if (!ReadFile(f->h, buf, want, &got, NULL))
        return LD_ERR_IO;
    return (long)got;
}

int ld_file_write_all(ld_file_t *f, const void *buf, size_t len)
{
    const char *p = (const char *)buf;
    while (len > 0) {
        DWORD want = len > 0x40000000u ? 0x40000000u : (DWORD)len;
        DWORD put  = 0;
        if (!WriteFile(f->h, p, want, &put, NULL))
            return map_error(GetLastError());
        if (put == 0)
            return LD_ERR_IO;
        p += put;
        len -= put;
    }
    return LD_OK;
}

int ld_file_sync(ld_file_t *f)
{
    return FlushFileBuffers(f->h) ? LD_OK : LD_ERR_IO;
}

void ld_file_close(ld_file_t *f)
{
    if (!f)
        return;
    CloseHandle(f->h);
    free(f);
}

int ld_file_remove(const char *path)
{
    wchar_t *w = ld_win_to_wide(path);
    if (!w)
        return LD_ERR_ARG;
    BOOL ok = DeleteFileW(w);
    DWORD err = GetLastError();
    free(w);
    return ok ? LD_OK : map_error(err);
}

int ld_file_rename_noreplace(const char *from, const char *to)
{
    wchar_t *wf = ld_win_to_wide(from);
    wchar_t *wt = ld_win_to_wide(to);
    int r = LD_ERR_ARG;
    if (wf && wt) {
        /* MOVEFILE_REPLACE_EXISTING verilmediği için hedef varsa başarısız olur. */
        r = MoveFileExW(wf, wt, MOVEFILE_WRITE_THROUGH) ? LD_OK : map_error(GetLastError());
    }
    free(wf);
    free(wt);
    return r;
}

int ld_path_exists(const char *path)
{
    wchar_t *w = ld_win_to_wide(path);
    if (!w)
        return 0;
    DWORD a = GetFileAttributesW(w);
    free(w);
    return a != INVALID_FILE_ATTRIBUTES;
}

int ld_mkdir(const char *path)
{
    wchar_t *w = ld_win_to_wide(path);
    if (!w)
        return LD_ERR_ARG;
    BOOL ok = CreateDirectoryW(w, NULL);
    DWORD err = GetLastError();
    free(w);
    return (ok || err == ERROR_ALREADY_EXISTS) ? LD_OK : map_error(err);
}

int ld_disk_free(const char *dir, uint64_t *bytes)
{
    wchar_t *w = ld_win_to_wide(dir);
    if (!w)
        return LD_ERR_ARG;
    ULARGE_INTEGER avail;
    BOOL ok = GetDiskFreeSpaceExW(w, &avail, NULL, NULL);
    free(w);
    if (!ok)
        return LD_ERR_IO;
    *bytes = avail.QuadPart;
    return LD_OK;
}
