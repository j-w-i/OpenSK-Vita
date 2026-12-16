/* Windows: the read-only subset of mmap the host tools use (file mapping). Owner: lead. */
#ifndef OSK_WIN32_SYS_MMAN_H
#define OSK_WIN32_SYS_MMAN_H
#include <stddef.h>
#include <sys/types.h>
#define PROT_NONE 0
#define PROT_READ 1
#define PROT_WRITE 2
#define MAP_SHARED 1
#define MAP_PRIVATE 2
#define MAP_FAILED ((void *)-1)
#ifdef __cplusplus
extern "C" {
#endif
void *osk_win32_mmap(void *addr, size_t len, int prot, int flags, int fd, long long offset);
int osk_win32_munmap(void *addr, size_t len);
#ifdef __cplusplus
}
#endif
#define mmap(a, l, p, f, fd, o) osk_win32_mmap((a), (l), (p), (f), (fd), (long long)(o))
#define munmap(a, l) osk_win32_munmap((a), (l))
#endif
