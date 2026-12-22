/* Included before everything else in the renderer's sources when they are built for gxmcheck (CMake, -include): the calls
 * that hand out and take back GPU memory (and the one that begins a scene) go through gxc_hooks.c, so the checker knows every piece. No file of the renderer
 * needs to change for it. */
#ifndef OSK_GXC_HOOKS_H
#define OSK_GXC_HOOKS_H
#define gfx_range_alloc gxc_hook_range_alloc
#define gfx_range_free gxc_hook_range_free
#define sceGxmBeginScene gxc_hook_begin_scene /* a scene belongs to the renderer's frame */
#ifndef GXC_OWNS_FRAME_RING /* gfx_gxm.c, which defines it */
#define gfx_frame_alloc gxc_hook_frame_alloc
#endif
#endif
