# Scene lighting composition vs Skyrim LE (T-LIGHT, 2026-12-09)

Goal: exterior and interior lighting that matches Skyrim LE on PC. Runtime: `engine/env/env.c` (`finish_light`,
`finish_grade`). Shaders are unchanged: every change is in per-frame uniforms (`OSK_F_SUN_COLOR`, `OSK_F_GRADE`).

Evidence tags as in WEATHER_NOTES.md: **[DIS]** Skyrim LE's own shaders, disassembled locally (imagespace002.fxp
from `Skyrim - Shaders.bsa` and the runtime-captured adapt pass in `~/Skyrim-Vita/local/shaders`; tools:
`osk-bsa extract-prefix`, `shaderinfo --dis`), **[D]** the user's Skyrim.esm, **[INF]** inference, **[HOST]**
measured with osk-view. Only formulas were reconstructed. Nothing was copied from OpenSKY or another engine.

## 1. What Skyrim does per pixel

1. **Lighting pass (HDR target)** [DIS, SKYRIM_RENDERING.md §1]:
   `scene = albedo * (DALC(n) + emit + DirLightColor * sat(n.L) [+ soft, rim, points]) * vc (+ specular)`, then the
   fog lerp. DALC = the weather's directional ambient (or the cell's XCLL / LGTM).
2. **DirLightColor = weather (or cell) directional colour * imagespace HDR sunlight scale** [INF, consistent with the
   field name and the HDR pipeline; 2.70 for SkyrimClear at noon, 1.5 in FarmInteriorIS, 0.6 in SkyrimFog].
3. **HDR tonemap + cinematic** (imagespace002 PS #15, 37 instructions) [DIS]:
   ```
   k  = Avg.y / Avg.x                       Avg = the adapt texture (both channels in ColorRange units)
   L  = luma(scene)                         Rec.709 weights 0.2125 0.7154 0.0721
   Ld = kL (1 + kL / Param.y) / (1 + kL)    Reinhard with a white point
   c  = scene * Ld / L + bloom * sat(Param.x - Ld)
   c  = lerp(luma(c), c, Cinematic.x)       saturation
   c  = lerp(c, luma(c) * Tint.rgb, Tint.a) tint
   c  = lerp(Avg.x, c * Cinematic.w, Cinematic.z)   brightness, then contrast around the ADAPTED luminance
   c  = lerp(c, Fade.rgb, Fade.a)           IMAD fade
   ```
4. **Eye adaptation** (runtime adapt pass, 83 instructions) [DIS]: blurs the downsampled scene luminance into one
   value `L_avg`, then moves BOTH channels of the adapt texture towards `L_avg`:
   `adapt.xy += sign(d) * min(|d|, max(|d * Param.wz|, 1/256))`, once a frame. When the scene is
   steady both channels equal `L_avg`, so **k = 1**: Skyrim has no steady-state exposure normalisation. Adaptation
   only produces the transient flash or dim when the scene brightness changes (stepping outdoors), because the two
   channels converge at different speeds.
   **Rates, MEASURED in the game (2026-12-21, task visual2)**: Skyrim LE on the Mac rig, Riverwood at noon in
   SkyrimClear, looking from the ground up at the sky and back (`player.setangle x -60` / `x 40`), the recording's mean
   luma per frame fitted with the adapt pass and this tonemap (per pixel, from the settled pictures). The console's
   `SetHDRParam` (`shp`; TESV.exe 0x535bb0 takes speed, strength, blur radius, threshold, bloom, receive, white, sun,
   sky) varied the IMGS values:

   | shp speed / strength | 60 fps settle up / down | fitted Avg.y rate a frame | Avg.x rate |
   |---|---|---|---|
   | 45 / 5 (ISSkyrimClearDAY, unchanged) | 0.97 / 0.74 s | 0.20 | 0.048 |
   | 90 / 5 | 0.58 / 0.45 s | 0.52 | 0.096 |
   | 4.5 / 5 | 1.73 / 1.26 s | 0.019 | (the 1/256 step) |
   | 45 / 50 | 1.73 / 1.25 s | 0.19 | (the 1/256 step) |

   One law fits all four (rms 2 to 7 grey levels of 255 over 8 transients): **Avg.y rate = 0.3 x eye adapt speed x
   dt, Avg.x rate = that / eye adapt strength**, least step 1/256 a frame. At 30 fps the fitted rate a frame is 2.13x
   the 60 fps one (settle 1.15 / 0.96 s), so the rates follow the frame time and the least step does not.
   Checked without fitting on another imagespace: SkyrimFog (ISSkyrimFogDAY speed 20, strength 1.5) settles in 0.66 /
   0.62 s; the law (0.100 and 0.067 a frame) gives rms 1.9 grey levels against 1.6 for a free fit, and the engine's
   old reading of the same values (speed and strength as percent a frame: 0.20 and 0.015) rms 35. After a load
   (`coc` from Riverwood Trader into noon, from Riverwood into BleakFallsBarrow01) the picture fades in from black over
   0.5 s and is steady from then on: the game takes the new place as adapted at once (`ClearAdaptedLight`).
   The IMGS is the weather's per time of day outside and the cell's XCIM inside (every interior has one: Riverwood
   Trader FarmInteriorIS speed 15 / strength 1.5, Bleak Falls Barrow BleakFallsBarrowImagespace01 35 / 7).
   **What the game does with it** (1.6, the player's wish: the original's rule looked restless and jumpy on the Vita). Two things
   differ from the above, both in env.c `adapt_from_raw`:
   - The Vita measures one picture in eight (measuring each costs 0.8 ms). Followed as it came in, the light rose in stairs, up to a
     tenth of the brightness in one frame, seven times a second. Now the way to a new value takes those eight frames (OSK_EYE_GLIDE).
   - k is raised to the power of the setting "Eye Adaptation" (`osk_env_set_eye_swing`): 1 is the original, 0 keeps the brightness
     still, 0.35 is the default. Recorded on the Vita turning from ground to sky at Helgen: a mid grey moved by 55 % in all and by
     9.3 % in one frame before, by 23 % and 1.3 % now. Script word `turn … 1` records the light of every frame for this.
5. **Data** [D]: IMGS `white` is 0.85 to 1.08 in every shipped imagespace (71 of 271 are exactly 1.00).
   `Param.x` behaves as "receive bloom threshold" (pixels below it receive bloom), so `Param.y` is taken to be IMGS
   `white` [INF]. With white ≈ 1, `Ld ≈ L`, so Skyrim's tonemap is close to the identity at steady state: the HDR sun
   scale shows almost 1:1 in the final image.

## 2. Root causes (before T-LIGHT)

| # | finding | evidence |
|---|---|---|
| 1 | **The sun was not multiplied by the HDR sunlight scale.** Sun, soft light, specular, eye glint, water sun and lit effects were 2.0 to 2.7x too weak against the ambient (an earlier note held that "×2.7 blows out without a tonemapper"; the tonemap is ≈ identity, so Skyrim does not compress it either). | [DIS] §1.3-1.5, [HOST] §4 |
| 2 | **The DALC colours are read correctly; the cyan is in the data.** SkyrimClear DALC #1 (day) X+ = (108,146,164), Z- = (191,214,221): channel order RGB (sky rows are blue-highest), 4 DALC = sunrise/day/sunset/night (#2 is the only warm one, #3 the darkest), specular all 0, fresnel 1.0 (unused). In Skyrim, too, sky-lit shade is cyan-blue. It looked cyan everywhere here only because the 2.7x warm sun was missing. | [D] raw record dump |
| 3 | **Contrast pivot too low once the sun is scaled.** The pivot is Skyrim's adapted scene luminance (pre-tonemap). The old CPU estimate `0.35 (luma(amb) + 0.35 luma(sun))` assumed an unscaled sun. | [DIS] §1.3, [HOST] §3 |
| 4 | Tonemap white not folded in (≤ 3 % at the pivot). | [DIS] §1.3 |

Not causes: the axis flip of DALC (physically right: the brighter Z- colour lights up-facing surfaces, WEATHER_NOTES),
the time-of-day column order, the cinematic matrix (exact, SKYRIM_RENDERING.md "Colour grade matrix").

## 3. What the engine does now

- `OskEnvState.sun_color = sunlight * image.sunlight_scale` → `OskFrameView.sun_color` → `OSK_F_SUN_COLOR`
  (exteriors: blended over time of day and weather transitions like every imagespace field; interiors: the cell's
  XCIM imagespace, neutral 1.0 without one). `sunlight` stays the raw record colour.
- `finish_grade`: `gain = contrast * brightness * tone`, offset `(1 - contrast) * pivot`, with
  - `tone = (1 + pivot / white) / (1 + pivot)`: Skyrim's per-pixel tonemap ratio taken at the pivot (0.99 to
    1.05 there). Per pixel the ratio stays within 0.96 to 1.09 for L ≤ 1 with the shipped whites, so the error of
    one scalar is at most about 4 % (white 0.85, sunlit highlights).
  - pivot: Skyrim's Avg.x, the slow channel of the eye adaptation (env.c `adapt_from_raw`, at the rates of §1.4),
    which chases the scene luminance measured on the Vita's screen (`osk_gfx_scene_luma`), with no bounds (2026-12-21; it was held
    within 0.13..0.27 before). **Measured as Skyrim does since 1.3.0**: every opaque program writes the light it draws into the
    picture's alpha (`OSK_LIGHT`, inc_common.cg; blends leave the alpha alone), and a pass after the scene (light_f.cg, 32 x 18 points of
    16 taps, gfx_post.c) reads colour and alpha: the colour turned back through the grade, or the alpha where the picture was cut at
    white or black. The mean of the points is the picture's luminance, two frames old. Before, pixels cut at white or black were guessed
    from what had been seen in that direction earlier. Against recordings of the original from the same six spots (noon, night,
    snow, Dragonsreach, Bleak Falls Barrow, an inn; standing, looking down and up, sweeping, turning): the same settled values,
    the trembling while turning is the original's (it was two to ten times that), the flash from night sky to ground 0.33
    (original 0.29; it was 0.51), the dip at noon 0.26 (0.27; it was 0.15).
    Check: script words `eye T`, `turn YAW PITCH YAW2 PITCH2 T` and `flicker T` (engine/app/app_script.h). A load door snaps it to the new place
    (`osk_env_adapt_reset`). Before the first measurement, and on the host, it is a CPU estimate of the adapted
    luminance:
    - exteriors `0.26 luma(ambient mean) + 0.33 luma(fog far colour) + 0.06 luma(sun_color)` (the last: §7). Without it: This is a least-squares fit to the mean frame
      luminance before grading from `osk-view --hdr --no-grade --stats`: 6 views × 6 weathers × 8 hours = 288 frames,
      HOST. RMS error 0.051, relative RMS 19 %, against 30 % for the old formula with the scaled sun. The per-hour
      means track within 0.02 (table below). The remaining spread is between views (sky vs ground in frame), which
      Skyrim's measured adaptation follows and a CPU estimate cannot.
    - interiors `0.35 (luma(ambient) + 0.35 luma(sun_color))` (no host renderer for interiors, so not
      calibrated; point lights are not in it).
- Effects, water, sky, HUD: no shader change. Lit effects and water use `OSK_F_SUN_COLOR`, so they get Skyrim's
  scaled sun as well. The sky and clouds take only the grade. The HUD is not graded.
- Not modelled: bloom, sun shadows (the engine has none, so
  surfaces that Skyrim shadows stay sunlit), HDR "sky scale" (it cannot be a multiplier on the sky colour: 0.23 at
  noon would make the sky nearly black. Probably the sky's weight in adaptation or bloom [INF]).

Per-hour mean of the 288 calibration frames [HOST]:

| hour | measured | T-LIGHT pivot | old formula (scaled sun) |
|---|---|---|---|
| 2 | 0.167 | 0.136 | 0.175 |
| 7 | 0.225 | 0.234 | 0.246 |
| 9 | 0.314 | 0.329 | 0.313 |
| 12 | 0.368 | 0.368 | 0.339 |
| 15 | 0.361 | 0.367 | 0.339 |
| 17.5 | 0.290 | 0.293 | 0.290 |
| 19 | 0.222 | 0.215 | 0.235 |
| 22 | 0.152 | 0.134 | 0.175 |

## 4. A/B and tools

- Vita: `<pak folder>light_off` (default `ux0:data/opensk/light_off`; with data_root.txt the redirected folder).
  Host: `OSK_LIGHT_OFF=1`. Restores the pre-T-LIGHT model (`osk_env_set_legacy_lighting`). Logged at boot:
  `app: T-LIGHT HDR sun scale + tonemap white + pivot on|OFF (light_off)`.
- osk-view mirrors the engine: `--hdr` is now the default and `--no-hdr` gives the legacy model. `--stats` prints
  `frame luma mean` (before the 8-bit clip, so with `--no-grade` it is the adapted luminance), the share of pixels
  with a channel > 1, and the luma of ambient, sun and fog far.
- Routes: `weather 0x... instant` switches the weather without a transition (Skyrim `fw`), which static A/B views need.

## 5. Results

HOST and EMULATOR before/after tables: BENCHMARK_RESULTS.md "2026-12-09 — T-LIGHT". Summary: Riverwood street at
noon, mean frame luma 64 → 90 and R−B −1.6 → +5.6 (EMULATOR); Whiterun dusk 52 → 62; Riverwood at midnight 18 → 32
(blue moonlight); Sleeping Giant Inn 35 → 38; at most 0.8 % of pixels clipped (2.3 % on a sun-facing cobbled street,
HOST). The EMULATOR route (scratch file, not a bench route, so `cat bench/routes/*.route` is unchanged):

```
route light_riverwood_noon        # also light_riverwood_night (hour 0); player starts 200 units behind the camera
mode free
dt 0.0333333
warmup 8
hour 12
weather 0x0000081A instant
duration 18
wp 0    21171   -45593    -22     40   0
wp 3    21300   -45440    -22     40   0
wp 18   21300   -45440    -22     40   0
# light_whiterun_dusk: hour 18.5, weather 0x0010A240 instant, camera 16500 -13000 -4612 yaw 40
# light_inn: interior 0x000133C6, camera -800 -150 110 yaw 90 pitch -5 (player at -1000 -150 0)
# light_npc_noon: the T-CHARS2 chars2_closeup pose (20342 -46320 -32 yaw 145)
```

## 6. Open

- HARDWARE look. PC side-by-side captures (VALIDATION.md) to confirm the [INF] items: DirLightColor scaling, Param.y
  = white, interior sun scale.
- A measured adapted luminance (e.g. a 32×18 CPU read of the previous frame, inverted through the grade) would
  replace the pivot estimate. Vita3K's CPU framebuffer reads return black (VITA_AUTOMATION), so it can only be
  validated on hardware.
- Sun shadows (the largest remaining difference from Skyrim in the sun).

## 7. Helgen against pictures of the game (2026-12-11)

Nine spots at Helgen, 11 h, the dragon attack's weather (000D9329: sun 2.8, ambient 0.3) and clear sky (0010A23B), the
engine in Vita3K (EMULATOR) beside real Skyrim (macOS). In clear weather the two agree within a few levels. In the attack
the game's own paving is nearly white and its walls nearly black; ours was 20 to 30 levels brighter throughout:
- the contrast pivot's estimate left the sun out (0.23 where the game's adapted luminance is about 0.4). It now has
  `0.06 luma(sun_color)`. On the Vita the estimate only starts the measured value off (`osk_env_measured`).
- what stands under a roof that a quest switches (Helgen's burnt inn) was in full sun: osk-sunshade left everything with
  an enable parent out. It now judges a thing with what stands when the thing does.
- small things are in the sun or out of it by the hour (`OSK_SUNSHADE_BY_HOUR`), and the land has the share of the day's
  sun each vertex gets in its colour's alpha (`osk-sunshade --land`, terrain_v): no cost on the GPU, nothing moves.

## 8. Shade per vertex for every placed thing (2026-12-11)

- **Why**: shade was kept per placed object (thirds of full sun, by the hour), so a deck or a plank that lies half under
  another model's roof was all in the sun or all in the shade, and the models cut in two for it (`--sun-split`) had jagged
  edges on Helgen's walls. The game's live shadow map has neither fault.
- **How**: `osk-sunshade --verts` follows rays from each placed reference (radius 220..1500 units, partly in the sun) to
  four places of the sun in the sky and fits each vertex a share of it: 4 bytes per vertex, `env/sunverts/<world>/<x>_<y>` in
  `sunverts.osk` (osk/sunshade.h; 199 MB for 40,598 references). `world_sunverts.c` reads the 3x3 cells round the camera
  into a 3 MB GPU block, 96 KB a frame; the `*_sun_v` vertex programs take it as a second vertex stream and weigh it with
  where the sun is now (`OSK_F_SUNVERT`). Nothing on screen depends on the view, so nothing flickers.
- **Cost**: no fragment work; a draw with it is not instanced (EMULATOR, Riverwood: 658 draws against 608). Not yet measured
  on the Vita; `ux0:data/opensk/sunverts.txt` = 0 turns it off for the comparison.
- Doors take the object's shade; moved and dropped things and the player's body ask one ray towards the sun a frame, in turn.
- **Projected snow** (stones outside Helgen's keep) was one smooth white sheet: near by the edge is now cut by the game's
  own noise texture (`snow_tex.osk`: `osk-tex` with textures/effects/projectednoise.dds), further off by the surface's own
  texture (`lit_snow_f`).
- The screen's measured brightness (the game's eye adaptation) counts a pixel that is cut off at white as 1.5: an estimate.

## 9. Shadows of people and creatures (ShadowForge trial, 2026-12-11)

Baked shade (section 8) cannot follow what moves, so people, creatures and the player's body (third person) cast
capsule shadows built with the ShadowForge core (`third_party/shadowforge`, the user's own library).

- **Who:** the nearest 12 visible bodies within 2200 units, 96 capsules in all; people 11 capsules from named bones
  (7 beyond 600 units), other creatures their longest bones (`engine/anim/shadow_rig.c`). Flying dragons cast none, nor does who
  rides in a cart: the cart itself casts none, so the riders' heads would lie on the road as loose blobs.
- **How:** each capsule becomes a prism along the sun's direction, rebuilt each frame relative to the camera
  (`engine/app/mover_shadows.c`). After every solid draw and before the sky, the prisms count into the stencil buffer
  (bits 0..3; bit 0x80 marks bodies so that they do not shade themselves) and one full-screen multiply darkens where
  the count is not zero. There is no shadow map, so nothing to alias or flicker with the sun.
- **How dark:** the ground without the sun over the ground with it, through the frame's fog and grade. Casters that
  stand in more than 0.45 fog are left out (one tint serves them all).
- **Off:** indoors, the sun lower than 0.12, an overcast sky (tint above 0.93).
- **Switch:** `ux0:data/opensk/body_shadows.txt` = 0 (host: `OSK_BODY_SHADOWS=0`).
- **Cost:** 24 to 96 capsules, 576 to 2,300 triangles, about 60 to 170 us of CPU (EMULATOR clock). Not measured on the
  Vita yet; the trial's decision waits for that.

## 10. The settings' brightness (Settings > Display > Brightness, 1.6)

The original keeps `fGamma:Display` (SkyrimPrefs.ini, 1.0) and its slider, the first row of the page Display, runs from 1.4 at the
left to 0.6 at the right; the middle is 1. It hands the graphics card a gamma ramp, out = in ^ gamma for each channel of the whole
screen, menus and HUD too. Ours has the same range, default and curve (`osk_ui_gamma`, `gfx/gfx_gamma.h`).

- The Vita has no ramp a game may set, and our tone mapping is not a pass either: it is a matrix folded into every program of the world
  (section 3), so it knows no curve and nothing of the menus. The step is therefore the frame's last triangle, in the last scene there is
  already (`gfx_gamma_screen`, `gamma_f.cg`: it reads the colour from the tile memory). `c ^ gamma` itself took
  1.9 ms a frame there, so it is the curve `c + c (1 - c) (a + b c)` fitted to it, 8 instructions (`osk_gamma_k`). In the middle it is not drawn:
  **the default costs nothing**. Elsewhere it costs a full screen of those instructions.
- What reads the finished picture takes the brightness out again: the eye's measure (`light_gamma_f.cg`) and the picture behind a menu
  (`osk_gfx_backdrop_draw`). A save's picture is taken before it.
- Script step on the Vita: `brightness V` (0..1). `osk-view --brightness V` is the same on the computer.

**How bright the default is.** Pictures of the original at gamma 1 (hidden on the computer, 2027-01-02) against ours from the same spots, both
settled. Ours are from Vita3K, which shows the shaders' colours unchanged (the slider's two ends came out on the curve to a level or two) but cannot
read the picture back: the light the eye measures was given by hand. Mean luma of 255, ours / original:

| place | ours | original | | place | ours | original |
|---|---|---|---|---|---|---|
| Riverwood 12 h, north / south | 100 / 91 | 93 / 78 | | Dragonsreach, to the door / to the throne | 73 / 68 | 64 / 72 |
| Riverwood 23 h | 31 / 29 | 23 / 23 | | Bleak Falls Barrow, before / behind the puzzle door | 23 / 11 | 21 / 10 |
| Riverwood 6 h | 41 / 41 | 43 / 36 | | Helgen Keep, the chain | 39 | 28 |

Ours is nowhere darker beyond 6 %; its shade is lighter (the median up to 1.4 times at night), so the default stays as it is. With the CPU's estimate
in place of the measured light the dark side of the Barrow's door came out at 4 instead of 11: dark places look too dark in Vita3K, not on the Vita.
