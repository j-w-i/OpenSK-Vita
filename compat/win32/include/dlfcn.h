/* Windows: no symbol lookup (host profiling aid only: names print as "?"). Owner: lead. */
#ifndef OSK_WIN32_DLFCN_H
#define OSK_WIN32_DLFCN_H
typedef struct { const char *dli_fname; void *dli_fbase; const char *dli_sname; void *dli_saddr; } Dl_info;
static inline int dladdr(const void *addr, Dl_info *info) { (void)addr; (void)info; return 0; }
#endif
