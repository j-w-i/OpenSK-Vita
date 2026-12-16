/* Windows (MinGW-w64) host build: implementations for osk_win32_compat.h and sys/mman.h. Owner: lead. */
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <errno.h>
#include <fcntl.h>
#include <io.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "osk_win32_compat.h"
#include "sys/mman.h"

#undef rename

/* Linked into every host program (an object library): files and the standard streams in binary mode,
 * so text the tools print or redirect is byte for byte what they print on macOS (LF, never CRLF), and UTF-8 on the
 * console. */
__attribute__((constructor)) static void osk_win32_init(void)
{
    _set_fmode(_O_BINARY); /* files opened without "b" or O_BINARY: binary (binmode.o does not reach every CRT) */
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stderr), _O_BINARY);
    SetConsoleOutputCP(CP_UTF8);
}

static int set_errno_from_win32(void)
{
    switch (GetLastError()) {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND: errno = ENOENT; break;
    case ERROR_ACCESS_DENIED:
    case ERROR_SHARING_VIOLATION: errno = EACCES; break;
    case ERROR_NOT_ENOUGH_MEMORY: errno = ENOMEM; break;
    case ERROR_DISK_FULL: errno = ENOSPC; break;
    default: errno = EIO; break;
    }
    return -1;
}

int osk_win32_rename(const char *from, const char *to)
{
    /* MOVEFILE_REPLACE_EXISTING: POSIX semantics. A target another process still has open can refuse for a moment
     * (a virus scanner, the search indexer): try a few times. */
    for (int i = 0; i < 20; i++) {
        if (MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED | MOVEFILE_WRITE_THROUGH))
            return 0;
        DWORD e = GetLastError();
        if (e != ERROR_ACCESS_DENIED && e != ERROR_SHARING_VIOLATION)
            break;
        Sleep(50);
    }
    return set_errno_from_win32();
}

long long osk_win32_pread(int fd, void *buf, size_t n, long long offset)
{
    HANDLE h = (HANDLE)_get_osfhandle(fd);
    if (h == INVALID_HANDLE_VALUE) {
        errno = EBADF;
        return -1;
    }
    OVERLAPPED ov;
    memset(&ov, 0, sizeof ov);
    ov.Offset = (DWORD)((unsigned long long)offset & 0xFFFFFFFFu);
    ov.OffsetHigh = (DWORD)((unsigned long long)offset >> 32);
    DWORD want = n > 0x40000000u ? 0x40000000u : (DWORD)n, got = 0;
    if (!ReadFile(h, buf, want, &got, &ov)) {
        if (GetLastError() == ERROR_HANDLE_EOF)
            return 0;
        return set_errno_from_win32();
    }
    return (long long)got;
}

int osk_win32_fsync(int fd)
{
    return _commit(fd);
}

int osk_win32_setenv(const char *name, const char *value, int overwrite)
{
    if (!overwrite && getenv(name))
        return 0;
    return _putenv_s(name, value) == 0 ? 0 : -1;
}

int osk_win32_unsetenv(const char *name)
{
    return _putenv_s(name, "") == 0 ? 0 : -1;
}

void *osk_win32_mmap(void *addr, size_t len, int prot, int flags, int fd, long long offset)
{
    (void)addr;
    if (len == 0 || (prot & PROT_WRITE && flags & MAP_SHARED)) {
        errno = EINVAL;
        return MAP_FAILED;
    }
    HANDLE h = (HANDLE)_get_osfhandle(fd);
    if (h == INVALID_HANDLE_VALUE) {
        errno = EBADF;
        return MAP_FAILED;
    }
    int write = (prot & PROT_WRITE) != 0; /* MAP_PRIVATE | PROT_WRITE: copy on write, the file is never changed */
    HANDLE m = CreateFileMappingA(h, NULL, write ? PAGE_WRITECOPY : PAGE_READONLY, 0, 0, NULL);
    if (!m) {
        set_errno_from_win32();
        return MAP_FAILED;
    }
    void *p = MapViewOfFile(m, write ? FILE_MAP_COPY : FILE_MAP_READ, (DWORD)((unsigned long long)offset >> 32),
                            (DWORD)((unsigned long long)offset & 0xFFFFFFFFu), len);
    CloseHandle(m); /* the view keeps the mapping alive */
    if (!p) {
        set_errno_from_win32();
        return MAP_FAILED;
    }
    return p;
}

int osk_win32_munmap(void *addr, size_t len)
{
    (void)len;
    return UnmapViewOfFile(addr) ? 0 : set_errno_from_win32();
}
#endif
