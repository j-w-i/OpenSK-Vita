# engine/gfx — native SceGxm renderer (owner: Agent A)

Vita-only, main-thread-only. Public API: `gfx/gfx.h` (+ `common/gpu_api.h` via `osk_gfx_gpu_api()`).
Portable, host-tested parts: `gfx_alloc.[ch]` (allocators), `gfx_texlayout.h` (GXM swizzle/mip rule).
Bench hooks (not engine API): `gfx_bench.h`.
The whole renderer also runs on a computer, against a stand-in for SceGxm that draws nothing and checks every call and draw:
`gxmcheck/README.md` (`cmake --preset host-gxm`, program `osk-sim-gxm`).

## Files
| File | Role |
|---|---|
| `gfx.h` | public API: init/shutdown, frame, submit, debug text, stats, diagnostics |
| `gfx_alloc.[ch]` | `GfxRange` best-fit offset allocator with external metadata, `GfxDefer` fence queue, `GfxHandles` |
| `gfx_texlayout.h` | swizzle index, level sizes/offsets, mip cap, CPU swizzler (reference for the converter) |
| `vita/gfx_gxm.c` | GXM init, memory pools, context, display queue, frame fences, deferred frees, frame ring |
| `vita/gfx_program.c` | embedded GXP registry, (vertex layout × blend) program cache, cached uniform/sampler locations |
| `vita/gfx_resource.c` | `OskGpuApi`: in-place OSKM / OSKT / OSKL, material → program mapping, default texture |
| `vita/gfx_submit.c` | radix sort by `sort_key`, redundant state filtering, per-draw uniforms |
| `gfx_matpool.[ch]` | content-addressed refcounted pool for the 128 B material uniform blocks (portable, host-tested) |
| `vita/gfx_text.c` | 5×7 bitmap font atlas + batched overlay (one draw per frame) |
| `vita/gfx_bench.c` | bench hooks (raw meshes, off-screen scenes, framebuffer dump) |

## Memory placement (decision)
| Data | Where | Why |
|---|---|---|
| Display buffers (3 × 960×544 RGBA8) | CDRAM | scanned out + written every frame by the GPU; CDRAM is the GPU's fast local memory |
| Static mesh payloads (OSKM: header, tables, vertices, indices) | CDRAM pool, overflow → CDRAM2 → main pool | read by the vertex fetch every frame; written once by the IO thread's `sceIoRead` |
| Texture payloads (OSKT) | CDRAM pool, overflow → CDRAM2 → main pool | the biggest GPU read bandwidth consumer; written once |
| Terrain payloads (OSKL), shared terrain index buffer, font atlas, default texture | CDRAM | same as meshes |
| VDM / vertex / fragment rings (default uniform buffers live here) | uncached main | CPU-written every draw, GPU-read once; keeps CDRAM for assets |
| Frame ring (debug text vertices, future dynamic geometry), 3 segments | uncached main | CPU-written, consumed once |
| Depth/stencil (S8D24, tiled) | uncached main | **no force load/store**: lives on-chip, cleared for free via background depth; memory is only touched on parameter-buffer partial renders, so it does not deserve CDRAM |
| Shader patcher buffer, USSE code (vertex/fragment) | uncached main (USSE-mapped) | small, required mappings |
| UI images (`osk_gfx_ui_image`, hud.osk) | uncached main (CDRAM if full) | ~1.5 MB, a few HUD pixels per frame; frees CDRAM for payloads (T-VMEM) |
| Mesh/submesh/material tables used by `osk_gfx_submit` | **cached CPU memory** (copied at `mesh_create`) | the CPU must never read GPU memory in the frame loop (CDRAM / uncached reads are slow) |

Pools are single `sceKernelAllocMemBlock` blocks (`USER_CDRAM_RW`, 256 KB granularity; `USER_RW_UNCACHE`, 4 KB)
mapped once with `sceGxmMapMemory` and sub-allocated by `GfxRange` (best fit, 128-byte payload alignment,
metadata outside GPU memory). Sizes come from `OskGfxConfig`: CDRAM defaults to 80 MB with a fallback ladder of
72 MB, then 64 MB (T-C2 verified 80 MiB on hardware next to a 16 MB parameter buffer; diagnostics file `gfx_cdram_mb`
tries one size first), main 32 MB. T-VMEM: a secondary CDRAM pool (CDRAM2) is then taken from what the OS still
has free (min(free − 4 MB, 32 MB); PREDICTED ≈ 10 MB on hardware, 28 MB on Vita3K; `gfx_cdram2_off`,
`gfx_cdram2_margin_mb`); it is NOT counted in the budgets (headroom; without it 4 MB more is reserved: 29/50/5).
`osk_gfx_stats()->gpu_mem_used_kb/total_kb` reports usage.
`osk_gfx_suggest_budgets()` derives the residency budgets from the pools (pools − gfx-held − reserve → terrain 5 MB,
mesh 3/8, texture 5/8 of the rest; 31/52/5 MB at 80+32 MB). main_vita uses it so the residency manager can never
outgrow the pools (E5: 705 GPU allocation failures in the flythrough before). `osk_gfx_audit()` logs placement (per
category, CDRAM vs main), textures without full mip chains, scenes per frame and depth mode (docs/perf/E5_GPU_MATRIX.md).

## Frame / fence model
- 3 display buffers, `displayQueueMaxPendingCount = 2`, display callback flips with `SETBUF_NEXTFRAME` and
  waits `vblank_interval` vblanks (0 = uncapped for benchmarks).
- Frame `f` ends its display scene with a fragment notification writing `f` into notification slot
  `f % 8`. Scenes complete in order, so `completed` advances by polling the slots; no thread needed.
- `begin_frame()` waits (only if needed) for frame `f-3` — the last user of this frame's ring segment —
  then retires deferred frees. No `sceGxmFinish` anywhere except `osk_gfx_shutdown()`.
- `*_destroy()` frees CPU-side records immediately and queues the GPU block tagged with the frame being
  built; it is released once `completed >= tag` (GPU finished every frame that could reference it).
  Verified in Vita3K: 1 pending after destroy at frame 61, 0 pending 4 frames later.

## Programs and the shader ABI the renderer feeds
Programs are created from embedded GXPs (`shaders/embed_shaders.h`, `osk_shader_blob(name)`), one
patcher registration per blob, one program per (vertex shader, fragment shader, vertex layout, blend).
Vertex attributes are bound by name per `OskVertexFormat`: `aPos` (S16×3, unnormalised; w reads as 1),
`aNormal` (S8N×3), `aUV` (F16×2), `aColor` (U8N×4), `aTangent` (S8N×4); terrain has no `aUV` and takes
`aWeights` (U8N×4) from **vertex stream 1** (`OskTerrainQuad.weight_offset`). A pairing whose vertex
program reads an attribute the layout lacks is rejected and the next candidate is tried.

**Agent E's ABI (`shaders/shader_abi.h`, detected by a `uModel` vertex parameter) — the default path:**
- uniform buffer 0 = `OskShFrame` (1 KiB): built once per `osk_gfx_submit` in the frame ring and bound
  to vertex **and** fragment buffer 0. `viewProj = view_proj · translate(cam_pos)` (camera-relative world);
  sun, flat ambient (rows `(0,0,0,ambient)`), fog near = far = `fog_color` with
  `FogParams = (near/(far-near), 1/(far-near), 1, 1)`, wind = `time_seconds`, identity grade, fixed sky
  colours, `uScreen` for 960×544, point lights zero (until `OskFrameView` grows, E's requests 1–3).
- uniform buffer 1 = `OskShMaterial` (128 B per submesh), built **once** in `mesh_create` /
  `terrain_create` in CDRAM next to the mesh (pos scale/bias, emissive·mult, specular, alpha ref,
  sway amplitude, uv scale/offset; terrain: layer uv rows EXTRA0/1 = world xy / 512 until the tiling
  scale is measured; water: fixed defaults). Rebinding is a pointer set when the submesh changes.
- per draw: only `uModel[3]` = world 3×4 rows with `cam_pos` subtracted from the translation (48 B
  into the vertex default buffer). ABI fragment programs have no default uniforms.
- texture units: 0 diffuse / terrain layer 0, 1 normal map (flat-normal default when missing) /
  terrain layer 1, 2..4 terrain layers 2..4.
- material → program (`abi_pair` in `vita/gfx_resource.c`): LIT/LIT_NM/SKIN/HAIR → `litnm_spec`
  (NM layout + normal map + specular), `litnm` (NM layout + normal map), else `lit_v` + `lit_f`/`lit_at_f`;
  FOLIAGE / TREE_ANIM → `foliage_v` + `lit_at_f`/`lit_f`; LOD → `lodmsn` (model-space normals) or
  `lodsnowpx` / `lodsnow_v` (T-LODSNOW), else `lod_v` + `lit_f`/`lit_at_f`; EFFECT → `effect_v` + `effect_f` / `effect_add_f` (additive blends);
  WATER → `water` (alpha blend, no z-write); SKY → `sky` (no z-write, two-sided); terrain → `terrain`.
  Fallback chain: `lit_v` pairing → `bringup_static_v` + `bringup_static_f`/`bringup_alphatest_f`.
  `OSK_GFX_F_BRINGUP_SHADERS` forces the bring-up path (A/B comparisons).
- Verified in Vita3K (EMULATOR): lit, lit_at (foliage), litnm, litnm_spec and terrain programs render
  the test pak and the 5 converted Whiterun/farmhouse meshes correctly.

**Bring-up shaders (fallback, bench microbenchmarks)** use default-uniform names written per draw when
present (f32 → direct store at the cached word offset; other precisions → `sceGxmSetUniformDataF`):
- vertex: `uMVP` (float4x4), `uWorld`, `uPosScale`/`uPosBias`, `uSunDirObj`, `uSunDir`, `uSunColor`,
  `uAmbient`, `uFogParams`, `uCamPos`, `uUVXform` (terrain), `uScreen` (overlay); fragment (re-reserved only
  when the program or alpha ref changes): `uFogColor`, `uAlphaRef`; samplers `uDiffuse`, `uNormal`, `uFont`.
- Dequantisation rule: no `uPosScale` parameter → `pos_scale/pos_bias` folded into `uMVP` on the CPU.

## Clip-space / winding convention (D-007)
D3D-style clip space: z_clip ∈ [0, w] (NDC z ∈ [0, 1], 0 = near), y up. The viewport maps NDC z 1:1 to
depth (scale 1, offset 0; depth cleared to 1.0, LESS_EQUAL) and flips y. The app's camera must use
`depth_zero_to_one = 1` (E's fog formula depends on it). Front faces are CCW in NDC (converted meshes and
terrain wind CCW around outward normals); the window-space y flip is folded into the cull mode
(`SCE_GXM_CULL_CW` culls back faces; `OSK_GFX_F_FRONT_CW` flips this). Verified in Vita3K: cube back faces
and the underside of single-sided terrain are culled, buildings render closed.

## GXM swizzled texture layout (verified in Vita3K, cross-checked with an open-source GXM wrapper)
See the comment block at the top of `gfx_texlayout.h`; summary:
1. Elements: texels for uncompressed formats; 4×4 blocks for UBC1–5 (8 B UBC1/UBC4, 16 B UBC2/3/5).
2. In an element grid `ew×eh` (powers of two), `m = min(ew, eh)`, `k = log2(m)`:
   `index(x, y) = morton(x mod m, y mod m) + ((x >> k) + (y >> k)) · m²`, morton with **y in bit 0, x in bit 1**.
   A non-square level is a row (w > h) or column (h > w) of m×m Morton squares.
3. Levels are packed back to back, no padding; level i is `max(1,w>>i) × max(1,h>>i)`, size
   `ceil(lw/4)·ceil(lh/4)·blockbytes` (UBC: 4×4, 2×2 and 1×1 levels are one block each).
4. Mip count ≤ `floor(log2(min(w, h))) + 1`.
5. A mip tail (levels k..n) is byte-identical to a full chain of a `(w>>k)×(h>>k)` texture, so it can be bound
   directly with base = level k, provided the level-k offset is 16-byte aligned (`SCE_GXM_TEXTURE_ALIGNMENT`).
   Verified in Vita3K for both a full payload (base = mip 2) and a tail-only buffer (base = mip 1).
6. Cross-check with the converter: 5 Whiterun/farmhouse meshes (STATIC_NM, 44 submeshes) and their 26 swizzled
   UBC1/UBC3 textures from Agent B1's `textures.osk` render correctly in Vita3K through `OskGpuApi`
   (bench quick mode, `window_real.png`).

## State sort, material blocks, diagnostics (E4)

- Opaque passes are re-keyed in `osk_gfx_submit`: meshes `pass | program | diffuse | shared material block id |
  producer depth`; terrain `pass | program | layer0 | layer1 | layer2 | hash(layer3, layer4)`, then the terrain run
  is reordered greedily (window 16: next quadrant = the one changing the fewest of the 5 units). Texture units are
  only rebound when the descriptor differs (per-unit cache across draws and programs).
- Material blocks (`OskShMaterial`) are shared by content (`gfx_matblock_acquire/release`, 64-block CDRAM pages,
  up to 16384 blocks). Released blocks stay findable and are recycled only after their last frame retired.
  Terrain keeps the cell origin + z bias in `GfxMeshObj.model_bias` (added to the per-draw `uModel` translation),
  so every quadrant with the same z step shares one block.
- Diagnostics files in `ux0:data/opensk/` (read at init): `gfx_world_order` (producer keys), `gfx_sort_legacy`
  (pre-E4 mesh key), `gfx_gpu_timing` (sampled GPU timing; contents = period in frames, empty = 30).
- `osk_gfx_set_gpu_timing(period)`: every `period` frames the previous frame is drained and the sample frame is
  waited for after `sceGxmEndScene`, so `gpu_frame_ms` (route CSV `gpu_us`, 0 on other frames) is that frame's GPU
  time alone (EndScene -> fragment done; a lower bound if GXM kicked vertex work mid-scene). Only sample frames
  stall. Per-draw CPU cost on hardware: `(sort_us + draw_us) / draws` from `osk_gfx_extra_stats()` or the
  `stats2` log line every 300 frames (sceKernelGetProcessTimeWide, 1 us resolution, summed over ~1000 draws).
  The Cortex-A9 PMU cycle counter is not readable from user mode on retail firmware, so it is not used.

## Debug variants and GPU attribution (E5)

- `osk_gfx_set_debug(OSK_GFX_DBG_*)` (gfx.h), applied at the next `begin_frame`:
  - skip a program category (terrain, static, actor, LOD, tree LOD, grass, water, sky, blended, discard);
  - swap programs for cheaper twins with the same layout and blend (flat colour, unlit, no normal map, no specular,
    no discard, 1-layer terrain, built through the patcher on first use; `gfx_debug.c`, `dbg_*_f.cg`);
  - a 1/4-area viewport, 8x8 textures, maximum LOD bias, depth force-store.

  Categories come from the vertex shader name (`gfx_program.c`). When the flags are 0 the cost is one branch per draw.
- `osk_gfx_set_gpu_timing_ex(period, clean)`: clean sampling also drains the display queue before the sample frame
  and records `scene_ms` (BeginScene → done). `osk_gfx_set_vblank_interval(n)`.
- `osk_gfx_depth_probe_arm()` / `osk_gfx_depth_probe_result()`: sentinel words in the depth buffer, to detect
  parameter-buffer partial renders on hardware. Diagnostics file `gfx_param_buffer_mb` (default 16).
- The driver is `engine/app/vita/gpu_matrix.c` (`ux0:data/opensk/gpu_matrix.txt`); the report is
  `scripts/gpu_matrix_report.py`.

## Integration (engine/app)
```c
OskGfxConfig cfg = {0};          /* defaults: 80 MB CDRAM (fallback 72/64), 32 MB main, 256 KB ring */
cfg.vblank_interval = 2;         /* 30 Hz lock (1 = 60 Hz) */
/* camera: D3D depth (depth_zero_to_one = 1); view.cam_pos = eye used for view (camera-relative ABI) */
osk_gfx_init(&cfg);
const OskGpuApi *gpu = osk_gfx_gpu_api();   /* hand to engine/asset (osk_res_*) */
for (;;) {
    /* game + world: build OskFrameView view and OskDrawList list (frame allocator) */
    osk_gfx_begin_frame();
    osk_gfx_submit(&view, &list);
    const OskRenderStats *s = osk_gfx_stats();  /* previous frame */
    osk_gfx_debug_text(8, 8, 0xFFFFFFFF, "draws %u tris %u cpu %.2f ms", s->draw_calls, s->triangles, s->cpu_submit_ms);
    osk_gfx_end_frame();
}
```
Link `osk_gfx` **and** `osk_shaders`, plus `SceGxm_stub SceDisplay_stub SceSysmem_stub SceProcessmgr_stub
SceLibKernel_stub` (the osk_gfx module currently declares `SceSharedFb_stub`, which VitaSDK lacks).
Terrain draw items: one item per quadrant (`submesh` = 0..3).

## Known limitations / next steps
- `gpu_frame_ms` is only measured with `OSK_GFX_F_GPU_SYNC_TIMING` (time from `sceGxmEndScene` to fragment
  completion, serialising CPU/GPU); otherwise -1.
- No off-screen pass API yet (shadow maps, reflections): the bench uses `gfx_bench_offscreen_scenes()`.
- Terrain: 5-layer splat bound (weights on stream 1); per-layer normal maps dropped (E's design);
  layer tiling = 512 units per repeat until measured.
- `OskFrameView` lacks directional ambient, separate fog near/far colours, sky colours, point lights:
  the frame block uses the defaults above.
- Fragment default-uniform persistence across draws (reserve only on change) matches the open-source
  wrapper's behaviour and Vita3K; confirm on hardware.
- Real-hardware numbers: none yet. Vita3K numbers are EMULATOR (correctness only).
