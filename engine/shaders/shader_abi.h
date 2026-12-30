/* OpenSK-Vita shader ABI (owner: Agent E). Shared by gfx C code and the Cg sources.
 *
 * C side : #include "shaders/shader_abi.h"
 * Cg side: inc_common.cg does `#define OSK_ABI_CG 1` then includes this file, so every slot index
 *          below is a single source of truth. Everything C-only is under #ifndef OSK_ABI_CG.
 *
 * ---------------------------------------------------------------------------------------------
 * UNIFORM MODEL (three sources, chosen so a draw uploads as few bytes as possible)
 *
 *   BUFFER[0]  OskShFrame     per frame, 64 float4 (1 KiB). Written once per frame into a
 *                             GPU-visible ring, bound with sceGxmSetVertexUniformBuffer(ctx, 0, p)
 *                             AND sceGxmSetFragmentUniformBuffer(ctx, 0, p) (same memory).
 *   BUFFER[1]  OskShMaterial  per material, 8 float4 (128 B). Built ONCE when a mesh/terrain is
 *                             created (OskMaterial + the mesh's pos_scale/pos_bias) and kept in GPU
 *                             memory next to the mesh; rebinding is a pointer set, no copy.
 *                             Bound to vertex AND fragment buffer 1.
 *   default    uModel[3]      per-draw upload: 3 float4 = 48 B into the vertex default uniform buffer
 *                             (sceGxmReserveVertexDefaultUniformBuffer). Fragment programs have no
 *                             default-buffer uniforms at all.
 *      or      uDraw[8|9]     T-V3 static programs (lit_v, lod_v, foliage_v, litnm_v, litnm_spec_v,
 *                             terrain_v, lodmsn_v) take a per-draw block built on the CPU instead of
 *                             uModel: 8 float4 = 128 B (9 = 144 B for litnm_spec_v), see "PER-DRAW BLOCK".
 *                             A program declares exactly one of uModel / uDraw.
 *
 * SPACE: "camera-relative world" (CRW). uModel is the reference's 3x4 world matrix with the
 * camera position subtracted from its translation column (row-major, column vectors, D-006):
 *     uModel[r] = { W[r][0], W[r][1], W[r][2], W[r][3] - cam_pos[r] }
 * and frame.viewProj is view_proj * translate(+cam_pos). This keeps vertex maths small-valued
 * (fp32 jitter-free at 250k units from the origin) and makes distance = length(position).
 * Positions are dequantised in the shader with the material block's posScale/posBias
 * (mesh.h: p = q.xyz * pos_scale + pos_bias), so uModel never contains the quantisation scale
 * and normals can be transformed by uModel's 3x3 (uniform-scale refs; shaders renormalise).
 *
 * ---------------------------------------------------------------------------------------------
 * PER-DRAW BLOCK (T-V3, uDraw[OSK_D_COUNT(_EYE)], vertex default buffer). Same space (CRW) and the same
 * results as the uModel path, but everything that is constant per draw is folded on the CPU
 * (engine/gfx/gfx_drawblock.h), so the vertex program works on the raw s16 position and the object-space
 * normal: no dequantisation, no world transform, no normal rotation.
 *   OSK_D_CLIP+0..3  clip rows = viewProj(CRW) * uModel * dequant: clip = dot(row, float4(aPos.xyz, 1)).
 *                    dequant = diag(pos_scale) + pos_bias of the mesh (terrain: its model_bias).
 *   OSK_D_SUN        xyz sun direction in object space (R^T * sun / |R|; unit for uniformly scaled refs), w 0.
 *   OSK_D_AMB+0..2   directional ambient rows in object space: xyz = R^T * row.xyz / |R|, w = row.w,
 *                    so dot(row, float4(n_object, 1)) == dot(frame row, float4(n_world, 1)).
 *   OSK_D_EYE        (litnm_spec_v only) xyz camera in object space minus pos_bias: the view vector is
 *                    uDraw[OSK_D_EYE].xyz - aPos.xyz * posScale. w 0.
 * R = the 3x3 of the reference's world matrix (uniform scale |R|; Skyrim refs are uniformly scaled).
 * Point-light (_pl*), skinned, grass, tree LOD, water, sky and effect programs keep uModel.
 *
 * ---------------------------------------------------------------------------------------------
 * VERTEX ATTRIBUTES (names = Cg parameter names; formats = SceGxmVertexAttribute.format)
 *   aPos      s16 x4  SCE_GXM_ATTRIBUTE_FORMAT_S16 (NOT normalised: the shader sees the integer
 *                     value, matching mesh.h's dequantisation formula), offset 0, w ignored
 *   aNormal   s8  x4  S8N   offset 8
 *   aUV       f16 x2  F16   offset 12 (STATIC/NM)
 *   aColor    u8  x4  U8N   offset 16 (STATIC/NM), 12 (TERRAIN)
 *   aTangent  s8  x4  S8N   offset 20 (STATIC_NM, SKINNED), w = bitangent sign
 *   aWeights  u8  x4  U8N   stream 1 (terrain splat weights of layers 1..4, world.h);
 *                           SKINNED: offset 28, bone weights (sum to 255/255)
 *   aBones    u8  x4  U8    offset 24 (SKINNED), palette indices, NOT normalised (shader sees 0..63)
 *   aSun      u8  x4  U8N   stream 1 of the *_sun_v twins (STATIC/NM): how much of the sun reaches this vertex of this
 *                           reference, at four places of the light (osk/sunshade.h OSK_SUNVERTS); x frame row OSK_F_SUNVERT
 *   UI:  aPos f32 x2 (pixels) offset 0, aUV f32 x2 offset 8, aColor u8 x4 offset 16 (stride 20)
 *
 * TEXTURE UNITS (fragment samplers; non-dependent reads only unless noted)
 *   0 diffuse / terrain layer 0 (base) / sky cloud layer 0 / water normals / UI / effect base
 *   1 normal map / terrain layer 1 / cloud layer 1 / effect palette (dependent read, effect_pal*_f)
 *   2 glow (reserved) / terrain layer 2 / FaceGen tint / skin subsurface+specular (litnm_tint_ss*) / eye cube map
 *   3 terrain layer 3 / FaceGen detail / eye env mask
 *   4 terrain layer 4 / FaceGen subsurface+specular (litnm_facegen_ss*)
 */
#ifndef OSK_SHADER_ABI_H
#define OSK_SHADER_ABI_H

#define OSK_SHADER_ABI_VERSION 1

/* ---- buffer indices ---- */
#define OSK_UB_FRAME 0
#define OSK_UB_MATERIAL 1
#define OSK_UB_BONES 2

/* ---- OskShFrame float4 slots (BUFFER[0]) ---- */
#define OSK_F_VIEWPROJ 0      /* 0..3: rows of camera-relative view_proj */
#define OSK_F_SUN_DIR 4       /* xyz towards the sun (world, unit), w added to OSK_LIGHT (inc_common.cg) */
#define OSK_F_SUN_COLOR 5     /* rgb directional colour * exposure, w 0 */
#define OSK_F_AMBIENT 6       /* 6..8: directional ambient, amb.c = dot(row_c, float4(n, 1)) */
#define OSK_F_FOG_NEAR 9      /* rgb fog near colour (Skyrim FogNearColor), w how fast the mist gathers with the distance */
#define OSK_F_FOG_FAR 10      /* rgb fog far colour (FogFarColor), w the mist before the camera, 0..1 */
#define OSK_F_FOG_PARAMS 11   /* x near/(far-near), y 1/(far-near), z power, w max (Skyrim FogParam) */
#define OSK_F_WIND 12         /* x tree time phase (seconds * speed), y, z lodsnowpx_v on the map screen: how much steeper the
                               * snow ends, how much whiter it is (0, 0 = the world), w seconds */
#define OSK_F_CAM_POS 13      /* xyz absolute camera position, w terrain LOD ambient per n.z (T-LODLIGHT, 0 = off) */
#define OSK_F_SKY_COLOR 14    /* 14..16: sky BlendColor rows (weights = sky dome vertex colour rgb) */
#define OSK_F_SKY_PARAMS 17   /* x sky brightness (Skyrim VParams.x), y sun disc cos-inner,
                                  z sun disc cos-outer, w sun glow strength */
#define OSK_F_SUN_DISC 18     /* rgb sun disc colour, w glow exponent */
#define OSK_F_CLOUD_UV 19     /* xy cloud layer 0 scroll offset, zw layer 1 (already * time) */
#define OSK_F_CLOUD0 20       /* rgb cloud layer 0 colour, a layer alpha */
#define OSK_F_CLOUD1 21       /* rgb cloud layer 1 colour, a layer alpha */
#define OSK_F_GRADE 22        /* 22..24: folded colour grade (gfx_submit.c grade_fold): out = y + V * luma(y),
                               * y = alpha * c + beta. Row 0 = V.rgb, w = times luma(y) in OSK_LIGHT; row 1 = beta.rgb, w = alpha;
                               * row 2 (T-LODLIGHT) rgb = tree LOD light (treelod_v), w = terrain LOD albedo scale
                               * (lodmsn_v; 1 = off). The fog colours (rows 9, 10) are stored x alpha. */
#define OSK_F_SCREEN 25       /* UI: x 2/width, y -2/height, z -1, w +1 (pixels -> NDC) */
#ifdef OSK_MANY_LIGHTS         /* test build (CMake OSK_MANY_LIGHTS): 8 lights, rows 38..53 */
#define OSK_F_POINT_LIGHT 38
#define OSK_MAX_POINT_LIGHTS 8
#define OSK_F_SUNVERT 54
#else
#define OSK_F_POINT_LIGHT 26  /* 26..33: 4 point lights x {pos (CRW xyz, w 1/radius), colour rgb, w beam (osk_lamp_beam)} */
#define OSK_MAX_POINT_LIGHTS 4
#define OSK_F_SUNVERT 38      /* weights of the sun-share attribute aSun's four values (osk/sunshade.h OSK_SUNVERTS): where the
                               * light is on its way now (they add up to 1) */
#define OSK_F_POINT_LIGHT_DIR 41 /* 41..44: the beams of point lights 0..3, folded once on the CPU (gfx/gfx_lightset.h osk_lamp_beam):
                               * xyz against the beam (world) times the tangent of half its angle (0 = shines all round), w 1 = sharp
                               * edge, -1 = soft; the colour row's w goes with it */
#define OSK_F_POINT_LIGHT_V 39 /* 39..40: colour rgb, w beam of point lights 0 and 1 for the part of them the _pl2 programs
                               * light per VERTEX (gfx/gfx_lightset.h mixed sets); 0 = all of it per pixel */
#endif
#define OSK_F_SUN_DISC_DIR 34 /* xyz sun/moon disc direction (world, unit; OskFrameView.sun_disc_dir), w 0 */
#define OSK_F_CAM_RIGHT 35    /* T-PARTICLES: xyz camera right (world, unit; view row 0), w 1 / the grade's alpha (blob_f) (particle_v billboards) */
#define OSK_F_CAM_UP 36       /* T-PARTICLES: xyz camera up (world, unit; view row 1), w 0 */
#define OSK_F_WATER 37        /* rgb the weather's water multiplier (OskFrameView.water_mult), w 1 = the sky or the room is reflected */
/* Real-time directional shadow map + dynamic Skyrim-style macro sun-visibility map (slots 55..61, free in all builds). */
#define OSK_F_SHADOW_M 55      /* 55..57: 3x4 rows of ShadowTexVP_CRW * Inv(ViewProj_CRW): cpos -> (u, v, light depth - 0.5) */
#define OSK_F_SHADOW_PARAMS 58 /* x pcf texel offset, y depth bias, z near shadow strength (0..1), w caster normal bias */
#define OSK_F_SUNMAP_M 59      /* 59..60: 2x4 rows of SunMapUV_CRW * Inv(ViewProj_CRW): cpos -> macro (u, v) */
#define OSK_F_SUNMAP_PARAMS 61 /* x macro sun-visibility strength (0..1), y / z near shadows' distance fade: sat(y - view depth * z), w reserved */
#define OSK_F_GRASS_WIND 62    /* grass_v sway (Skyrim's grass wind): xy unit direction the wind blows towards, z amplitude
                                * (world units), w phase (cycles); offset = sin(((x + y) / 128 + w) 2 pi) z vc.a^2 along xy */
/* C2: Skyrim's effect PS lights an Effect_Lighting draw with one per-draw colour (PropertyColor: colour *= lerp(1, rgb,
 * LightingInfluence), shaders001 effect family [DIS]), not with N.L: the weather's NAM0 "effect lighting" row; indoors
 * the cell's directional colour (engine/env eval, C6). */
#define OSK_F_EFFECT_LIGHT 63  /* rgb the weather's effect lighting colour (OskFrameView.effect_light), w what indoor water
                               * mirrors (OskFrameView.room_mirror, packed for osk_unpack_rgb), 0 = the sky or nothing */
#define OSK_F_LAST 63          /* the last row any program reads */
#define OSK_F_COUNT 64         /* reserved size (1 KiB) */

/* ---- T-V3 per-draw block uDraw[] float4 slots (vertex default buffer), see PER-DRAW BLOCK above ---- */
#define OSK_D_CLIP 0          /* 0..3: clip rows, dequantisation folded in */
#define OSK_D_SUN 4           /* xyz object-space sun direction (unit) */
#define OSK_D_AMB 5           /* 5..7: object-space directional ambient rows */
#define OSK_D_COUNT 8         /* uDraw[8] = 128 B */
#define OSK_D_EYE 8           /* xyz object-space eye - pos_bias (litnm_spec_v) */
#define OSK_D_COUNT_EYE 9     /* uDraw[9] = 144 B */
/* T-SNOW (osk/snow.h): row 8 of the snow twins (*_snow_v, *_snow_inst_v), which have no eye: xyz = world up in object
 * space (unit) x ramp scale, w = ramp bias; weight = saturate(dot(xyz, n) * vertex alpha + w). The point-light snow twins
 * (uModel) take uSnow = (ramp scale, ramp bias, colour, 0) in the vertex default buffer instead. */
#define OSK_D_SNOW 8
/* uDraw[OSK_D_SUN].w (uSnow.z) of the snow twins: the cover's colour over OSK_SNOW_RGB, half of it, packed as 3 x 8 bits. */
/* Snow albedo: the single-pass colours of Skyrim's snow MATOs share one hue and differ by 15% in brightness; this is
 * their mean over the placed refs. A literal, so the snow programs need no uniform for it. */
#define OSK_SNOW_RGB half3(0.445, 0.483, 0.525)
/* T-LODHOLE cut twins of the object-LOD programs (lodmsn_cut_v, lod_cut_v): rows 8..9 map float4(aPos.xyz, 1) to the
 * block-local cell coordinates (x, y) of draw.h OskLodCut (cells from the block's SW corner, dequantisation + world
 * folded), passed to the fragment as vCut. Their fragment twins (lodmsn_cut_f, lit_cut_f, lit_at_cut_f) take the
 * hidden-cell mask rows as uCut (float4, OskLodCut.rows) in the FRAGMENT default uniform buffer (the only fragment
 * default-buffer uniform of the ABI; reserved per cut draw, gfx_submit.c abi_draw). Never instanced. */
#define OSK_D_CUT 8
#define OSK_D_COUNT_CUT 10    /* uDraw[10] = 160 B */
/* Skinned programs: palette uBones[OSK_SKIN_PALETTE * 3] (3x4 rows per bone, skin space -> object space)
 * in the VERTEX DEFAULT uniform buffer, written per draw after uModel (osk/skin.h OSK_SKIN_MAX_PALETTE). */
#define OSK_SKIN_PALETTE 64

/* ---- OskShMaterial float4 slots (BUFFER[1]) ---- */
#define OSK_M_POS_SCALE 0     /* xyz mesh pos_scale, w 0 */
#define OSK_M_POS_BIAS 1      /* xyz mesh pos_bias, w 1 (so p = aPos*scale + bias has w = 1) */
#define OSK_M_EMIT 2          /* rgb emissive * multiplier (Skyrim EmitColor), a material alpha */
#define OSK_M_SPEC 3          /* rgb specular colour * strength (SpecularColor * MaterialData.y), a glossiness
                                 lodsnow_v: rgb the LOD snow colour (T-LODSNOW)
                                 foliage programs: rgb mean colour of the subsurface map (soft light; 1 = unknown) */
#define OSK_M_PARAMS 4        /* x alpha ref (0..1), y tree sway amplitude, z soft-light wrap (foliage, T-CHARS2 skin),
                                  w 0 when the vertex alpha is opacity (foliage programs; 1 = it is the sway weight).
                                  Effects: y = 1 when OSK_MAT_PALETTE_ALPHA (alpha from the palette),
                                  z = Effect_Lighting influence 0..1 (OSK_MAT_EFFECT_LIT, else 0),
                                  w = BaseColor scale when OSK_MAT_PALETTE_COLOR (rgb from the palette), else 0 */
#define OSK_M_UV 5            /* xy uv scale, zw uv offset */
#define OSK_M_EXTRA0 6        /* class specific, see below */
#define OSK_M_EXTRA1 7
#define OSK_M_COUNT 8
/* Skinned LIT / LIT_NM programs (osk_edge_light): PARAMS.y 0 = none, else 1 + rim power (1 = no rim), PARAMS.z soft-light wrap (0 =
 * none), EXTRA1.z / .w = the mean colours of the subsurface and the back light map, packed r * 65536 + g * 256 + b. */
/* Terrain quadrant block: EXTRA0/EXTRA1 = rows mapping float4(q.xyz, 1) to layer uv (u, v).
 * Water block: EMIT = shallow rgb + fresnel R0, SPEC = deep rgb + depth control of the reflection,
 *              PARAMS = reflection rgb + reflectivity (0 = that colour, 1 = the sky's),
 *              UV = (layer 0 tile scale, layer 1 tile scale, 1 / (8192 - noise falloff), depth fog amount),
 *              EXTRA0 = normal scroll velocity in uv/s (layer0 xy, layer1 zw; water_v multiplies by WIND.w),
 *              EXTRA1 = x sun specular power, y normal amplitude, z glint brightness, w sparkle sharpness.
 *              water_flow_v: the tile scales are per 1000 of the mesh's own coordinates.
 *              Filled from the OSKQ water type (W2, gfx_resource.c water_block) when the table is set.
 * Eye block (litnm_eye_f, T-CHARS2): EXTRA0.x = eye cubemap scale, EXTRA0.y = 1 mask from uEnvMask (else normal alpha).
 * Multi-layer parallax block (litnm_spec*_mlp*_f, C6, mesh.h [v1.11]): EXTRA0 = (inner thickness / 1024, refraction
 *              scale, inner uv scale x, y); the inner layer texture is bound on unit 2 (uGlow).
 * Tree LOD block (treelod_v): EXTRA0.x = max half width of the block's billboards (units).
 * Grass block (grass_v): EXTRA0.x = fade_end / fade_band, EXTRA0.y = 1 / fade_band. */

/* ---- shader programs (GXP blob names = file stem; osk_shader_blob("lit_v", &size)) ---- */
#define OSK_PROGRAM_LIST(X)                                                                          \
    X(lit_v) X(lit_pl4_v) X(foliage_v) X(foliage_pl4_v) X(lod_v) X(lit_f) X(lit_at_f)                \
    X(litnm_v) X(litnm_spec_v) X(litnm_pl2_v) X(litnm_f) X(litnm_spec_f) X(litnm_pl2_f)              \
    X(terrain_v) X(terrain_f) X(lodmsn_v) X(lodmsn_f) X(mapcloud_v) X(mapcloud_f) X(localmap_f) X(post_v) X(post_f) X(post_mix_f) X(blood_v) X(blood_f) X(glow_v) X(glow_f)                                          \
    X(sky_v) X(sky_f) X(skycloud_v) X(skycloud_f) X(skylayer_v) X(skylayer_f) X(water_v) X(water_flow_v) X(water_f)    \
    X(effect_v) X(effect_f) X(effect_add_f) X(effect_at_f) X(effect_pal_f) X(effect_pal_add_f) X(effect2_v) X(effect2_fit_v) X(effect2_f) X(effect2_pa_f) X(effect2_fit_f) X(effect2_fit_pa_f) X(effect2_pal_v) X(particle2_pal_v) X(effect2_pal_ca_f) X(effect2_pal_c_f) X(effect2_pal_ca_add_f) X(effect2_pal_c_add_f) X(effect2_pal_c_sum_f) X(effect2_pal_ca_sum_f) X(blob_f) X(ui_v) X(ui_f)                 \
    X(lit_skin_v) X(lit_skin_pl4_v) X(litnm_skin_v) X(litnm_skin_pl2_v) X(treelod_v) X(grass_v)            \
    X(lit_legacy_v) X(lod_legacy_v) X(foliage_legacy_v) X(litnm_legacy_v) X(litnm_spec_legacy_v)             \
    X(terrain_legacy_v) X(lodmsn_legacy_v)                                                          \
    X(lit_inst_v) X(foliage_inst_v) X(lod_inst_v) X(litnm_inst_v) X(litnm_spec_inst_v) X(lodmsn_inst_v)    \
    X(lit_skin_hair_v) X(lit_skin_hair_pl4_v) X(litnm_skin_msn_v) X(litnm_skin_msn_pl2_v)                  \
    X(litnm_skin_tint_v) X(litnm_skin_tint_pl2_v) X(litnm_skin_msn_tint_v) X(litnm_skin_msn_tint_pl2_v)    \
    X(litnm_facegen_f) X(litnm_facegen_pl2_f) X(litnm_tint_f) X(litnm_tint_pl2_f)                          \
    X(litnm_skin_msn_ss_v) X(litnm_skin_msn_ss_pl2_v) X(litnm_skin_msn_tint_ss_v) X(litnm_skin_msn_tint_ss_pl2_v)  \
    X(litnm_skin_tint_ss_v) X(litnm_skin_tint_ss_pl2_v) X(litnm_facegen_ss_f) X(litnm_facegen_ss_pl2_f)      \
    X(litnm_tint_ss_f) X(litnm_tint_ss_pl2_f) X(litnm_skin_eye_v) X(litnm_skin_eye_plv_v) X(litnm_eye_f)  \
    X(litnm_skin_hair_v) X(litnm_skin_hair_pl2_v)                                                     \
    X(litnm_tint_at_f) X(litnm_tint_at_pl2_f) X(litnm_tint_ss_at_f) X(litnm_tint_ss_at_pl2_f)              \
    X(litnm_facegen_at_f) X(litnm_facegen_at_pl2_f) X(litnm_facegen_ss_at_f) X(litnm_facegen_ss_at_pl2_f)  \
    X(holes_depth_f)                                                                                    \
    X(lodmsn_cut_v) X(lodmsn_cut_f) X(lod_cut_v) X(lit_cut_f) X(lit_at_cut_f)                             \
    X(lit_snow_v) X(lit_snow_inst_v) X(lit_snow_pl1_v) X(lit_snow_pl4_v)                                   \
    X(lodsnow_v) X(lodsnow_inst_v) X(lodsnow_cut_v)                                                     \
    X(lodsnowpx_v) X(lodsnowpx_inst_v) X(lodsnowpx_cut_v) X(lodsnowpx_f) X(lodsnowpx_cut_f)               \
    X(litnm_snow_v) X(litnm_snow_inst_v) X(litnm_snow_pl1_v) X(litnm_snow_pl2_v) X(litnm_snow_plv_v)       \
    X(litnm_snow_f) X(litnm_snow_fast_f) X(litnm_snow_pl1_f) X(litnm_snow_pl1_fast_f)                      \
    X(litnm_snow_pl2_f) X(litnm_snow_pl2_fast_f)                                                           \
    X(shadow_v) X(shadow_at_v) X(shadow_skin_v) X(shadow_f) X(shadow_at_f)
/* *_inst_v (T-M2): instanced twins of the uDraw programs (block rows as per-instance attributes iD0..iD8, inc_common.cg
 * OSK_DRAW_PARAMS), same varyings; drawn by sceGxmDrawInstanced (gfx_submit.c, gfx_inst.txt).
 * *_legacy_v (T-V3): the pre-T-V3 uModel versions of the 7 uDraw programs, identical varyings, used only by the
 * HARDWARE A/B switch OSK_GFX_DBG_VS_LEGACY (gfx.h; gpu matrix variant vs_legacy, file ux0:data/opensk/gfx_vs_legacy).
 * They can be deleted once the A/B is decided. */

/* Valid vertex -> fragment pairings (varyings match exactly):
 *   lit_v | lit_pl4_v | lod_v             -> lit_f (opaque) | lit_at_f (alpha test)
 *   treelod_v | grass_v (W2)              -> lit_at_f
 *   foliage_v | foliage_pl4_v             -> lit_at_f (or lit_f for opaque bark)
 *   litnm_v -> litnm_f, litnm_spec_v -> litnm_spec_f, litnm_pl2_v -> litnm_pl2_f
 *   terrain_v -> terrain_f, lodmsn_v -> lodmsn_f
 *   sky_v -> sky_f, skycloud_v -> skycloud_f, skylayer_v -> skylayer_f (T-SKY cloud layers), water_v | water_flow_v -> water_f
 *   effect_v -> effect_f | effect_add_f | effect_at_f | effect_pal_f | effect_pal_add_f | blob_f, ui_v -> ui_f
 *   lit_skin_v | lit_skin_pl4_v -> lit_f | lit_at_f, litnm_skin_v -> litnm_f,
 *   litnm_skin_pl2_v -> litnm_pl2_f   (OSK_VF_SKINNED)
 *   T-CHARS actor shading (mesh v1.6, gfx_actorshade.h; all OSK_VF_SKINNED):
 *   lit_skin_hair_v | lit_skin_hair_pl4_v -> lit_f | lit_at_f          (HAIR tint, uTint)
 *   litnm_skin_hair_v -> litnm_f, litnm_skin_hair_pl2_v -> litnm_pl2_f  (T-CHARS3: normal-mapped HAIR tint, uTint)
 *   litnm_skin_msn_v -> litnm_f | litnm_facegen_f, litnm_skin_msn_pl2_v -> litnm_pl2_f | litnm_facegen_pl2_f
 *   litnm_skin_tint_v | litnm_skin_msn_tint_v -> litnm_tint_f, *_tint_pl2_v -> litnm_tint_pl2_f   (SKIN tint, uTint)
 *   T-CHARS2 (mesh v1.8: OSK_MAT_SUBSURFACE skin, class EYE; inc_litnm_vert/frag OSK_SS, OSK_EYE):
 *   litnm_skin_msn_ss_v -> litnm_facegen_ss_f, litnm_skin_msn_ss_pl2_v -> litnm_facegen_ss_pl2_f
 *   litnm_skin_msn_tint_ss_v | litnm_skin_tint_ss_v -> litnm_tint_ss_f, *_tint_ss_pl2_v -> litnm_tint_ss_pl2_f
 *   litnm_skin_eye_v | litnm_skin_eye_plv_v -> litnm_eye_f
 *   Issue 4 alpha-tested SKIN / FACEGEN (gfx_actorshade.h osk_actorshade_alpha_twin): the same vertex programs ->
 *   litnm_tint(_ss)_at_f / litnm_facegen(_ss)_at_f, the _pl2_v ones -> *_at_pl2_f (OSK_ALPHA_TEST, uMat PARAMS.x)
 *   T-SNOW twins (TEXCOORD7 vUp for litnm): lit_snow_v | lit_snow_pl1_v | lit_snow_pl4_v -> lit_f | lit_at_f | lit_glow_f,
 *   litnm_snow_v | litnm_snow_plv_v -> litnm_snow_f, litnm_snow_pl1_v -> litnm_snow_pl1_f, litnm_snow_pl2_v -> litnm_snow_pl2_f
 *   (each with its *_fast_f)
 *   T-LODHOLE cut twins (TEXCOORD5 vCut for lodmsn, TEXCOORD3 for lod; uCut): lodmsn_cut_v -> lodmsn_cut_f,
 *   lod_cut_v -> lit_cut_f | lit_at_cut_f
 *   mapcloud_v -> mapcloud_f (uBase, uNormal = the land's height)
 *   T-LODSNOW: lodsnow_v -> lit_f | lit_at_f, lodsnow_cut_v -> lit_cut_f | lit_at_cut_f,
 *   lodsnowpx_v -> lodsnowpx_f, lodsnowpx_cut_v -> lodsnowpx_cut_f (uDiffuse, uNormal)
 * Sampler parameter names: uDiffuse, uNormal, uLayer0..4, uCloud0/1, uNormals, uBase, uPalette, uTex, uFaceTint, uDetail,
 * uSubSpec (T-CHARS2: unit 4 in litnm_facegen_ss*, unit 2 in litnm_tint_ss*), uEnv (samplerCUBE, unit 2) + uEnvMask (unit 3)
 * in litnm_eye_f. Varyings TEXCOORD8 vSoft / TEXCOORD9 vHalfSS (OSK_SS), TEXCOORD6 vRefl (OSK_EYE).
 * Vertex uniform uTint (float4: rgb = per-actor colour, w = 1 valid / 0 none -> HAIR: material tint, SKIN: untinted)
 * on the HAIR and SKIN tint programs (gfx_actorshade.h osk_actorshade_tint_uniform). */

#ifndef OSK_ABI_CG
#include <osk/types.h>

typedef struct OskShFrame {
    f32 v[OSK_F_COUNT][4];
} OskShFrame;

typedef struct OskShMaterial {
    f32 v[OSK_M_COUNT][4];
} OskShMaterial;

OSK_STATIC_ASSERT(sizeof(OskShFrame) == 1024, "OskShFrame size");
OSK_STATIC_ASSERT(sizeof(OskShMaterial) == 128, "OskShMaterial size");

/* Per-draw default uniform (vertex): name and size. */
#define OSK_U_MODEL "uModel"
#define OSK_U_MODEL_VEC4 3
#endif

#endif
