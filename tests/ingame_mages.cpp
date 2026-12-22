// Scenario 5: mages fight with their spells. A level 2 fire warlock (EncWarlockFire02ImperialM: Flames, Firebolt, Lesser
// Ward, Oakflesh, Healing; csWarlock) comes at the player by Riverwood, then at a bandit:
//   - it keeps its distance, casts at the player, and the player's health goes down from range
//   - with no magicka it casts nothing until enough has come back
//   - hurt below fCombatRestoreHealthPercentMax (0.5) it heals itself
//   - when the player readies a Firebolt at it, it raises its ward
//   - it fights another NPC with spells: the bandit's health goes down from them
// and the player's staff (StaffFrostbite): attacking with it casts its enchantment at a bandit, from its charge, not magicka,
// and it does not swing.
#include "ingame_harness.h"

extern "C" {
#include "app/app_magic.h"
}

static const u32 WARLOCK = 0x00045C69u; // EncWarlockFire02ImperialM
static const u32 BANDIT = 0x0001BCD8u;  // EncBandit01Melee1HNordM
static const u32 FIREBOLT = 0x00012FD0u;
static const u32 STAFF = 0x0004DEE1u;   // StaffFrostbite

static u32 npc_casts() { const OskMagic *m = app_magic_state(); return m ? m->npc_casts : 0u; }
static u32 spell_hits() { const OskMagic *m = app_magic_state(); return m ? m->npc_hits_player : 0u; }
static u32 held_by(u32 ref) {
    const OskMagic *m = app_magic_state();
    u32 n = 0;
    for (u32 i = 0; m && i < OSK_MAGIC_MAX_NPC; i++) n += m->npc[i].live && m->npc[i].caster == ref;
    return n;
}
static f32 player_hp() { return osk_app_combat_info() ? osk_app_combat_info()->av[0] : -1.f; }
static void heal_player() { ig_console("player.restoreav health 1000"); }
static u32 spawn(u32 base, IgV3 at, f32 heading) {
    const f32 p[3] = {at.x, at.y, at.z};
    const u32 ref = osk_quest_spawn(ig_qs(), base, p, heading, 0);
    const bool up = ig_until(600, [&] { OskActorState s; return osk_actors_get_loaded(ref, &s) && osk_combatant_get(ref); });
    ig_note("spawned %08X (base %08X) at %.0f %.0f %.0f: %s", (unsigned)ref, (unsigned)base, (double)at.x, (double)at.y, (double)at.z, up ? "up" : "not up");
    return ref;
}

void ig_mages(const std::string &data) {
    if (!ig_boot(data, IG_TAMRIEL, {23260.f, -44476.f, -8.f}, 2.3f, 12.f)) { IG_CHECK(false, "the game starts by Riverwood"); return; }
    ig_read_boxes(true);
    ig_idle(90);
    const IgV3 me = ig_player();
    // somewhere it sees the player from (Riverwood's fences stand around): chest to chest clear out to 1000 units
    f32 hd = 2.3f;
    for (int k = 0; k < 16; k++) {
        const f32 h = 2.3f + (f32)k * 0.3927f;
        bool clear = true;
        for (f32 r = 300.f; r <= 1000.f && clear; r += 175.f)
            clear = ig_ray_clear({me.x, me.y, me.z + 100.f}, {me.x + r * std::sin(h), me.y + r * std::cos(h), me.z + 100.f});
        if (clear) { hd = h; break; }
    }
    const u32 w = spawn(WARLOCK, {me.x + 900.f * std::sin(hd), me.y + 900.f * std::cos(hd), me.z + 20.f}, hd + 3.14159f);
    OskCombatant *wc = osk_combatant_get(w);
    IG_CHECK(wc != nullptr, "the warlock %08X is there", (unsigned)w);
    if (!wc) return;

    // 1. it casts at the player
    const u32 c0 = npc_casts(), h0 = spell_hits();
    const f32 hp0 = player_hp() > 0.f ? player_hp() : 100.f;
    f32 low = hp0, far_min = 1e9f;
    bool held = false;
    ig_until(30 * 40, [&] {
        const f32 h = player_hp();
        // A resident who joins in and stands nearer is shot at instead, as in the original (TESV.exe 007dc290: who is seen and strikes
        // counts up to 1000, nearness up to 1000 within 2048 units, the player nothing extra). Not what this looks at: out of it.
        if (wc->foe) {
            ig_note("%08X joined in", (unsigned)wc->foe);
            if (OskCombatant *o = osk_combatant_get(wc->foe)) o->flags |= OSK_CBT_F_DEAD, o->av.cur[0] = 0.f;
            osk_actors_command(wc->foe, OSK_ACTOR_CMD_DIE), wc->foe = 0;
        }
        OskActorState s;
        if (osk_actors_get_loaded(w, &s)) {
            const IgV3 p = ig_player();
            const f32 dist = std::hypot(s.pos[0] - p.x, s.pos[1] - p.y);
            if (dist < far_min) far_min = dist;
            if (h > 0.f && h < low && dist > 300.f) low = h; // (from range: not its fists)
        }
        held |= held_by(w) != 0;
        if (h > 0.f && h < 60.f) heal_player();
        return npc_casts() > c0 + 1 && spell_hits() > h0 && low < hp0 - 5.f;
    });
    ig_note("warlock: %u spells released, held casts seen %d, player health %.0f -> lowest %.0f", npc_casts() - c0, held, (double)hp0, (double)low);
    IG_CHECK((wc->flags & OSK_CBT_F_IN_COMBAT) != 0, "the warlock fights the player");
    IG_CHECK(npc_casts() > c0 || held, "the warlock casts at the player (%u released, held %d)", npc_casts() - c0, held);
    IG_CHECK(spell_hits() > h0 && low < hp0 - 5.f, "its spells reach the player (%u) and hurt from range: %.0f -> %.0f", spell_hits() - h0,
             (double)hp0, (double)low);
    IG_CHECK(far_min > 300.f, "it keeps its distance (closest %.0f)", (double)far_min);
    heal_player();

    // 2. no magicka, no spells (Firebolt costs it about 16 at its skill; it gets back 3% * 0.33 of its base a second)
    wc->av.cur[OSK_AV_MAGICKA] = 0.f;
    const u32 c1 = npc_casts();
    bool any = false;
    for (int f = 0; f < 30 * 3; f++) { ig_idle(1); any |= held_by(w) != 0; }
    IG_CHECK(npc_casts() == c1 && !any, "with no magicka it casts nothing (%u released, held %d, magicka %.1f)", npc_casts() - c1, any,
             (double)wc->av.cur[OSK_AV_MAGICKA]);
    wc->av.cur[OSK_AV_MAGICKA] = wc->av.base[OSK_AV_MAGICKA];

    // 3. hurt: it heals itself (Healing, concentration on itself)
    const f32 whp = wc->av.base[OSK_AV_HEALTH];
    wc->av.cur[OSK_AV_HEALTH] = whp * 0.3f;
    f32 top = wc->av.cur[OSK_AV_HEALTH];
    bool healing = false;
    ig_until(30 * 12, [&] {
        OskActorCast ac;
        healing |= osk_actors_casting(w, &ac) && ac.kind == OSK_ASPELL_HEAL;
        if (wc->av.cur[OSK_AV_HEALTH] > top) top = wc->av.cur[OSK_AV_HEALTH];
        heal_player();
        return healing && top > whp * 0.45f;
    });
    IG_CHECK(healing, "hurt to 30%%, it casts a healing spell");
    IG_CHECK(top > whp * 0.4f, "and it heals: %.0f -> %.0f of %.0f", (double)(whp * 0.3f), (double)top, (double)whp);

    // 4. the player readies a Firebolt at it: up goes its ward
    wc->av.cur[OSK_AV_MAGICKA] = wc->av.base[OSK_AV_MAGICKA];
    app_magic_learn(FIREBOLT);
    ig_arm(IG_SPELL, FIREBOLT);
    bool ward = false;
    IgV3 wp{};
    OskInput cast{};
    cast.buttons = OSK_BTN_R;
    for (int k = 0; k < 6 && !ward; k++) {
        OskActorState s;
        if (osk_actors_get_loaded(w, &s)) wp = {s.pos[0], s.pos[1], s.pos[2] + 90.f};
        ig_aim(wp, 10);
        ig_until(30 * 2, [&] {
            OskActorCast ac;
            ward |= osk_actors_casting(w, &ac) && ac.kind == OSK_ASPELL_WARD;
            heal_player();
            return ward;
        }, cast);
        ig_idle(10);
    }
    IG_CHECK(ward, "a Firebolt readied at it: it raises a ward");
    ig_lower();

    // 5. it fights another NPC with its spells (the player well away)
    const IgV3 wp2 = wp;
    // (the player stands back, out past where the warlock picks the bandit over them, but near enough that the bandit loads)
    ig_stand({me.x - 1800.f * std::sin(hd), me.y - 1800.f * std::cos(hd), me.z}, hd);
    ig_idle(30);
    const u32 b = spawn(BANDIT, {wp2.x + 450.f * std::sin(hd), wp2.y + 450.f * std::cos(hd), wp2.z - 70.f}, hd + 3.14159f);
    OskCombatant *bc = osk_combatant_get(b);
    IG_CHECK(bc != nullptr, "a bandit %08X is there", (unsigned)b);
    if (!bc) return;
    wc->foe = b, bc->foe = w;
    wc->av.cur[OSK_AV_MAGICKA] = wc->av.base[OSK_AV_MAGICKA];
    const f32 bhp = ig_health(b);
    const u32 c2 = npc_casts();
    bool at_b = false;
    ig_until(30 * 40, [&] {
        at_b |= wc->target == 2;
        return ig_health(b) < bhp - 5.f || (bc->flags & OSK_CBT_F_DEAD);
    });
    ig_note("warlock vs bandit: %u released, bandit health %.0f -> %.0f", npc_casts() - c2, (double)bhp, (double)ig_health(b));
    IG_CHECK(at_b, "the warlock goes for the bandit");
    IG_CHECK(npc_casts() > c2 || held_by(w), "it casts at the bandit");
    IG_CHECK(ig_health(b) < bhp - 5.f || (bc->flags & OSK_CBT_F_DEAD), "the bandit is hurt by its spells: %.0f -> %.0f", (double)bhp, (double)ig_health(b));

    // 6. the player's staff: its enchantment, from its charge
    {
        OskInventory *inv = osk_inv_player();
        ig_lower();
        if (!osk_inv_count(inv, STAFF)) osk_inv_add(inv, STAFF, 1, 0);
        osk_inv_equip(STAFF, 1);
        app_magic_weapon_taken();
        ig_idle(10);
        for (int i = 0; i < 3 && !osk_app_combat_info()->weapon_drawn; i++) ig_press(OSK_BTN_SQUARE, 45);
        const IgV3 p = ig_player(); // (the bandit on the side away from the warlock: only the staff's frost reaches it)
        const u32 t = spawn(BANDIT, {p.x - 350.f * std::sin(hd), p.y - 350.f * std::cos(hd), p.z + 10.f}, hd);
        OskCombatant *tc = osk_combatant_get(t);
        IG_CHECK(tc != nullptr, "a bandit %08X to try the staff on", (unsigned)t);
        f32 c0 = 0.f, mx = 0.f, cost = 0.f;
        IG_CHECK(osk_inv_weapon_charge(STAFF, &c0, &mx, &cost) && c0 > 0.f, "the staff has a charge (%.0f of %.0f, %.0f a use)", (double)c0,
                 (double)mx, (double)cost);
        if (tc) {
            ig_console("player.setav magicka 100");
            const f32 mp0 = osk_app_combat_info()->av[1], th0 = ig_health(t);
            OskInput atk{};
            atk.buttons = OSK_BTN_R;
            ig_until(30 * 6, [&] {
                OskActorState s;
                if (osk_actors_get_loaded(t, &s)) ig_aim({s.pos[0], s.pos[1], s.pos[2] + 0.6f * (s.cap_height > 0.f ? s.cap_height : 100.f)}, 1);
                heal_player();
                return ig_health(t) < th0 - 5.f || (tc->flags & OSK_CBT_F_DEAD);
            }, atk);
            ig_step(OskInput{});
            ig_idle(20);
            f32 c1 = 0.f;
            osk_inv_weapon_charge(STAFF, &c1, nullptr, nullptr);
            ig_note("staff: bandit %.0f -> %.0f, charge %.0f -> %.0f, magicka %.0f -> %.0f", (double)th0, (double)ig_health(t), (double)c0, (double)c1,
                    (double)mp0, (double)osk_app_combat_info()->av[1]);
            IG_CHECK(ig_health(t) < th0 - 5.f || (tc->flags & OSK_CBT_F_DEAD), "the staff's frost hurts the bandit: %.0f -> %.0f", (double)th0,
                     (double)ig_health(t));
            IG_CHECK(c1 < c0, "and uses the staff's charge: %.0f -> %.0f", (double)c0, (double)c1);
            IG_CHECK(osk_app_combat_info()->av[1] >= mp0 - 0.5f, "not the player's magicka (%.0f -> %.0f)", (double)mp0,
                     (double)osk_app_combat_info()->av[1]);
        }
    }
    ig_budget("the mage fight");
    ig_shutdown();
}
