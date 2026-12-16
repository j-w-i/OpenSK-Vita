/* Windows (MinGW-w64) host build: the few POSIX calls the host tools use, mapped to the CRT / Win32. Force-included
 * into every host source on Windows (cmake: -include), so the macOS/Linux code stays as it is. Never on the Vita.
 * Owner: lead. */
#ifndef OSK_WIN32_COMPAT_H
#define OSK_WIN32_COMPAT_H
#ifdef _WIN32

/* The CRT headers that declare what is redefined below come first, so their own declarations are not rewritten. */
#include <direct.h>
#include <io.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/types.h>
#ifdef __cplusplus
#include <cstdio>
#include <cstdlib>
#if __cplusplus >= 201703L && defined(__has_include)
#if __has_include(<filesystem>)
#include <filesystem>
#define OSK_WIN32_HAVE_FILESYSTEM 1
#endif
#endif
#endif

#ifdef __cplusplus
extern "C" {
#endif
/* rename() that replaces an existing target, as POSIX rename does (the CRT one fails when the target exists). */
int osk_win32_rename(const char *from, const char *to);
/* POSIX pread on a CRT descriptor: reads at an offset without moving the shared position. */
long long osk_win32_pread(int fd, void *buf, size_t n, long long offset);
int osk_win32_fsync(int fd);
int osk_win32_setenv(const char *name, const char *value, int overwrite);
int osk_win32_unsetenv(const char *name);
#ifdef __cplusplus
}
namespace std { using ::osk_win32_rename; }
#ifdef OSK_WIN32_HAVE_FILESYSTEM
/* std::filesystem::rename already replaces (MoveFileExW); these only route the macro below back to it. */
namespace std::filesystem {
inline void osk_win32_rename(const path &from, const path &to) { (rename)(from, to); }
inline void osk_win32_rename(const path &from, const path &to, error_code &ec) noexcept { (rename)(from, to, ec); }
}
#endif
#endif

#define rename(...) osk_win32_rename(__VA_ARGS__)
#define mkdir(p, mode) _mkdir(p)
#define pread(fd, buf, n, off) osk_win32_pread((fd), (buf), (n), (long long)(off))
#define lstat stat
#define fsync(fd) osk_win32_fsync(fd)
#define setenv(n, v, o) osk_win32_setenv((n), (v), (o))
#define unsetenv(n) osk_win32_unsetenv(n)

#endif /* _WIN32 */
#endif /* OSK_WIN32_COMPAT_H */
