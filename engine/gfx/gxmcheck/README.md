# gxmcheck: the renderer on a computer, against a checking SceGxm

`osk-sim-gxm` is osk-sim with the real renderer: the files of `engine/gfx/vita` are compiled as they are and call a stand-in
for SceGxm, which draws nothing and checks every call and every draw as strictly as the Vita's GPU needs it. Each fault is
reported once, with its mesh, material, programs and place, and counted; a table at the end sums up.

It says nothing about pictures or speed. Those count only from a real Vita.

## Running it

    cmake --preset host-gxm && cmake --build --preset host-gxm
    ctest --test-dir build/host-gxm -R gxmcheck

    OSK_QUALITY=m3 build/host-gxm/engine/app/osk-sim-gxm --data DIR/ --fast --frames 20000
    OSK_QUALITY=m3 OSK_BOT=mq OSK_GXMCHECK_OUT=mq.tsv \
        build/host-gxm/engine/app/osk-sim-gxm --data DIR/ --load SAVE --fast --frames 300000

Every option of osk-sim works (`--travel`, routes, `OSK_BOT`, saves). `OSK_QUALITY=m3` is the Vita's own default; osk-sim's is
m1. Any number of runs can go at the same time; give each its own `OSK_GXMCHECK_OUT` and put the lists together with
`merge_faults.py *.tsv`. A run takes about 1.3 times as long as osk-sim's.

The main quest, all chapters at once:

    OSK_QUALITY=m3 OSK_GXMCHECK_OUT=/tmp/gxm-%p.tsv python3 scripts/mq_chapters.py --sim build/host-gxm/engine/app/osk-sim-gxm
    python3 engine/gfx/gxmcheck/merge_faults.py /tmp/gxm-*.tsv

A run that gets SIGTERM (`scripts/mq_chapters.py` ends its runs so) still writes its table and list at the next frame, and exits
with 0. Only the check for objects that were never released is left out then: the game is still using its assets.

The first configuration fetches VitaSDK's open headers (`vita_headers.cmake`, fixed version and checksums) into the build
folder, or takes them from a VitaSDK on the machine. Nothing of Sony's SDK is needed. On processors other than ARM, SIMDe is
fetched as well.

| variable | |
|---|---|
| `OSK_GXMCHECK_OUT=FILE` | the faults as a tab separated list; `%p` in the name becomes the process id |
| `OSK_GXMCHECK_STRICT=1` | exit code 4 when there was a fault |
| `OSK_GXMCHECK_QUIET=1` | only the table at the end |
| `OSK_GXMCHECK_LAG=N` | the GPU is N frames behind; 0 = always done at once. Without it, as late as SceGxm allows, which finds the most |
| `OSK_GXMCHECK_THREAD=1` | draw on the render thread, as the Vita does (T-RT) |
| `OSK_GXMCHECK_SCREENS=N` | every N frames also draw the local map and a menu's backdrop (default 900, 0 = never) |
| `OSK_GXMCHECK_FILES=DIR` | a folder that stands for `ux0:data/opensk/`: the renderer's switch files (`gfx_inst.txt`, ...) |
| `OSK_GXMCHECK_PROGRAMS=FILE` | another program table, see below |
| `OSK_GXMCHECK_LOG=1` | the renderer's log |
| `OSK_GXMCHECK=0` | off: plain osk-sim |

## What it checks

The kinds and their names are the list at the top of `gxc.h`.

- **Memory.** Every address lies in a mapped block, in a piece that is handed out at that moment, and leaves enough room for
  what is read. Frame memory is of this frame. Nothing is released while a scene in flight uses it. Uniform buffers, frame
  memory and small textures the CPU writes are summed when they are drawn with and again when the GPU is done: any change in
  between is reported. Everything is gone after the shutdown.
- **Geometry.** Every index is below the vertex count of its submesh (levels of detail and merged draws included) and below
  SceGxm's limit of 64000; the stride is the mesh's; every attribute the program reads exists in a format that suits it; no
  vertex that is drawn holds NaN or an infinite value, nor names a bone without a matrix; instances have their data.
- **Textures.** Every unit the two programs read is set in this scene, with a size, format and mips that are possible and
  memory for all of them; cube map or flat as the program has it; not the surface the scene draws into. A vertex program that
  reads a picture waits for it.
- **Uniforms.** Every buffer the programs read is set in this scene, large enough and aligned. Only the rows a program reads
  count: they must have been written and be finite. World and bone matrices have a sensible scale.
- **Scenes.** Begin and end, render targets, colour and depth surfaces, sync objects, the display queue and notifications are
  used in the right order; nothing waits for ever.
- **State.** Viewport, cull mode, depth function and write (and the back faces', when two-sided) are set in the scene that
  uses them. Draws that can show nothing are reported.
- **Budgets.** CDRAM (110 MB free for a game, the parameter buffer comes out of it), main memory, contiguous memory, the
  renderer's pools, SceGxm's rings and the frame ring, each with its peak.

Frame memory and default uniform buffers are filled with a NaN of our own before the renderer gets them, so what it forgets to
write shows up as such.

Draws wholly outside the view are counted in the summary, not reported: they are only work for nothing.

## How it works

- `gxc_gxm.c` is SceGxm: context, scenes, display queue, patcher, surfaces, textures. A scene stays in flight until something
  makes the CPU wait for it. `gxc_check.c` checks a draw; what does not change (a mesh, a texture's descriptor) is looked at
  once and remembered with its memory. `gxc_memory.c` has the memory blocks, `gxc_kernel.c` time, display and files,
  `gxc_report.c` the reports.
- `gxc_hooks.h` is put in front of the renderer's sources by the compiler (`-include`). It leads the pool allocator, the frame
  allocator and `sceGxmBeginScene` through `gxc_hooks.c`, so the checker knows each piece of memory. No file of the renderer
  needed a change.
- `gxc_sim.c` does for osk-sim what `main_vita.c` does around the renderer.
- Time is the checker's own clock, so runs repeat and a busy computer does not look like a slow Vita to the frame governor.

## What the programs read

The checker needs to know what each shader program reads. The build takes that from the Cg sources: `program_table.py` runs the
C preprocessor over them and follows every value from the program's outputs back to its inputs. Compared with the 745 programs
a Vita build compiled, this gives the same attributes, uniforms, offsets and samplers for all but `bringup_uniform_v`, which
nothing uses.

To use the compiled programs instead, on a machine with a Vita build:

    python3 engine/gfx/gxmcheck/program_table.py --cg engine/shaders --gxp build/vita/engine/shaders/gxp --out programs.txt
    OSK_GXMCHECK_PROGRAMS=programs.txt build/host-gxm/engine/app/osk-sim-gxm ...

(or configure with `-DOSK_GXMCHECK_TABLE=programs.txt`). `--compare` in place of `--out` lists where the two differ: worth a look
after larger shader changes.

## What it does not see

- What a program computes, and faults of the shader compiler (`scripts/check_gxp.py` looks for one).
- The wrong texture, mesh or buffer, as long as it is a sound one. A unit the renderer forgets to set usually still holds the
  texture of an earlier draw of the scene.
- Whether the parameter buffer overflows. The command ring's use is an estimate (64 bytes a draw), and the vertex and fragment
  rings count only the default uniform buffers: SceGxm puts more into them than it documents.
- Meshes and large textures overwritten by the CPU after they were made. Only frame memory, uniform buffers and textures up to
  64 KB that are no asset are compared.
- The menus' own drawing (the Flash movies, items turned in the inventory), the race menu and the map screen: osk-sim has none
  of them.
- Rules nobody outside Sony has written down. A clean run is no proof that the Vita is content.
