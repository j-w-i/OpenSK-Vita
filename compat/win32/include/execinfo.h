/* Windows: no backtraces (host debugging aid only). Owner: lead. */
#ifndef OSK_WIN32_EXECINFO_H
#define OSK_WIN32_EXECINFO_H
static inline int backtrace(void **buf, int n) { (void)buf; (void)n; return 0; }
static inline void backtrace_symbols_fd(void *const *buf, int n, int fd) { (void)buf; (void)n; (void)fd; }
#endif
