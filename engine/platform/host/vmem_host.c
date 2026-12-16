#include "platform/vmem_os.h"

#include <stdlib.h>

OskResult osk_vmem_os_alloc(OskVmemType type, size_t rounded, void **base, s32 *uid)
{
#ifdef _WIN32
    *base = _aligned_malloc(rounded, osk_vmem_alignment(type));
    if (!*base)
        return OSK_ERR_NOMEM;
#else
    if (posix_memalign(base, osk_vmem_alignment(type), rounded) != 0)
        return OSK_ERR_NOMEM;
#endif
    *uid = 0;
    return OSK_OK;
}

void osk_vmem_os_free(void *base, s32 uid)
{
    (void)uid;
#ifdef _WIN32
    _aligned_free(base);
#else
    free(base);
#endif
}

OskResult osk_vmem_query_free(OskVmemFree *out)
{
    out->user = out->cdram = out->phycont = 0;
    return OSK_ERR_UNSUPPORTED;
}
