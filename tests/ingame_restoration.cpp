// Scenario 50: what is put on, drunk or received while Fortify Restoration lasts is stronger, and stays so (issue #246)
#include "ingame_harness.h"
#include "inventory/inventory.h"
extern "C" {
#include "game/perk_engine.h"
#include "game/play_perks.h"
}

namespace {
constexpr u32 POTION = 0x3EB3A, RING = 0xFCEFD, NECKLACE = 0x10DF45, HEAL = 0x3EADD, DESTRUCTION = 0x3EB38;
constexpr u32 ARKAY = 0xFB994, LADY = 0xE5F54, STEED = 0xE5F5E, FIRE = 0x45C2A;
void have(u32 form, s32 n) { osk_inv_add(osk_inv_player(), form, n, 0); }
void wear(u32 form, int on) { osk_inv_equip(form, on), ig_idle(3); }
f32 effect(u32 form) { // what the menu of active effects lists of it, 0 none
    OskInvEffect e[64];
    const u32 n = osk_inv_effect_list(e, 64);
    f32 most = 0.f;
    for (u32 i = 0; i < n; i++) if (e[i].form == form && e[i].mag > most) most = e[i].mag;
    return most;
}
f32 av(const char *name) {
    std::string said;
    ig_console((std::string("player.getav ") + name).c_str(), &said);
    const size_t at = said.rfind(' ');
    return at == std::string::npos ? -1.f : (f32)std::atof(said.c_str() + at);
}
f32 alchemy() { OskInvEnchBonuses b; osk_inv_total_bonuses(&b); return b.fortify_alchemy; }
bool near(f32 a, f32 b) { return a > b - 0.02f * (b + 1.f) && a < b + 0.02f * (b + 1.f); }
void sober() { osk_inv_end_effects(), ig_idle(3); }
f32 asked(u32 form) { return osk_perk_value3(osk_app_player_perks(), OSK_EP_MOD_SPELL_MAGNITUDE, form, IG_PLAYER, 100.f) / 100.f; }
}

void ig_restoration(const std::string &data) {
    if (!ig_boot(data, IG_TAMRIEL, {4000.f, -20000.f, -5170.f}, 0.f, 12.f)) { IG_CHECK(false, "Whiterun's plain"); return; }
    ig_console("tgm"), ig_idle(30);
    have(POTION, 9), have(DESTRUCTION, 1), have(RING, 1), have(NECKLACE, 1), have(HEAL, 2);

    wear(RING, 1), wear(NECKLACE, 1);
    const f32 ring = effect(RING), neck = effect(NECKLACE), alch = alchemy(), health = av("health");
    IG_CHECK(ring > 0.f && neck > 0.f && alch > 0.f, "a ring of health %.1f, a necklace of alchemy %.1f (%.1f)", (double)ring, (double)neck, (double)alch);

    IG_CHECK(osk_inv_use(POTION) == OSK_OK, "Fortify Restoration drunk");
    ig_idle(3);
    const f32 first = effect(POTION), k = 1.f + first / 100.f;
    IG_CHECK(first > 1.f, "it gives %.1f", (double)first);
    IG_CHECK(near(effect(RING), ring) && near(alchemy(), alch), "what he wore before stays as it was: %.1f, %.1f", (double)effect(RING), (double)alchemy());
    wear(RING, 0), wear(RING, 1), wear(NECKLACE, 0), wear(NECKLACE, 1);
    IG_CHECK(near(effect(RING), ring * k) && near(effect(NECKLACE), neck * k) && near(alchemy(), alch * k), "put on now: health %.2f of %.2f, alchemy %.2f of %.2f, times %.2f",
             (double)effect(RING), (double)ring, (double)alchemy(), (double)alch, (double)k);
    IG_CHECK(near(av("health") - health, ring * (k - 1.f)), "his health goes up by the difference: %.1f to %.1f", (double)health, (double)av("health"));
    IG_CHECK(near(asked(FIRE), 1.f), "a blow of fire is destruction's, not raised (%.2f)", (double)asked(FIRE));

    IG_CHECK(osk_inv_use(POTION) == OSK_OK, "a second one"), ig_idle(3);
    const f32 second = effect(POTION), k2 = 1.f + second / 100.f;
    IG_CHECK(near(second, first * k), "drunk while the first works it is stronger: %.2f, was %.2f", (double)second, (double)first);

    osk_app_test_cast(IG_PLAYER, ARKAY), ig_idle(30);
    const f32 blessed = av("health");
    IG_CHECK(near(blessed - health - ring * (k - 1.f), 25.f * k2), "Arkay's blessing gives %.1f, not 25", (double)(blessed - health - ring * (k - 1.f)));
    IG_CHECK(near(asked(LADY), k2) && near(asked(STEED), 1.f), "the Lady is restoration's (%.2f), the Steed is not (%.2f)", (double)asked(LADY), (double)asked(STEED));

    sober();
    IG_CHECK(!effect(POTION) && near(effect(RING), ring * k) && near(alchemy(), alch * k), "the potions are over, what he put on stays: %.2f, %.2f", (double)effect(RING), (double)alchemy());
    IG_CHECK(near(av("health"), blessed), "and so does the blessing (%.1f)", (double)av("health"));

    const std::vector<u8> img = ig_save();
    wear(RING, 0), wear(RING, 1);
    IG_CHECK(near(effect(RING), ring) && near(effect(NECKLACE), neck * k), "the ring put on again is as it was, the necklace still raised: %.2f, %.2f", (double)effect(RING), (double)effect(NECKLACE));
    const u32 done = ig_frame()->transitions_done;
    IG_CHECK(osk_app_load_state(img.data(), (u32)img.size()) == OSK_OK && ig_settle(done), "the game loaded");
    ig_idle(30);
    IG_CHECK(near(effect(RING), ring * k) && near(effect(NECKLACE), neck * k) && near(av("health"), blessed), "loaded: %.2f, %.2f, health %.1f", (double)effect(RING), (double)effect(NECKLACE), (double)av("health"));

    IG_CHECK(osk_inv_use(DESTRUCTION) == OSK_OK, "Fortify Destruction drunk"), ig_idle(3);
    const f32 kd = 1.f + effect(DESTRUCTION) / 100.f;
    IG_CHECK(kd > 1.f && near(asked(FIRE), kd), "a blow of fire is raised by it: %.2f of %.2f", (double)asked(FIRE), (double)kd);
    wear(RING, 0), wear(RING, 1);
    IG_CHECK(near(effect(RING), ring), "a ring of health is not (%.2f)", (double)effect(RING));
    // brewed, drunk, the necklace put on again and brewed once more: each round is stronger, and nothing of ours ends it (#192)
    sober(), ig_console("player.setav alchemy 100");
    f32 last = 0.f, brewed = 0.f, enchants = 0.f;
    int rounds = 0;
    for (; rounds < 8; rounds++) {
        wear(NECKLACE, 0), wear(NECKLACE, 1);
        OskMadeItem m{};
        m.base = POTION, m.kind = OSK_ITEM_POTION, m.n = 1;
        brewed = 20.f * osk_pperk_alchemy_power(osk_app_player_perks(), 100.f);
        m.fx[0] = {0x3EB28 /* AlchFortifyRestoration */, brewed, 60};
        std::snprintf(m.name, sizeof m.name, "Round %d", rounds);
        const u32 form = osk_items_make(&m);
        have(form, 1);
        if (osk_inv_use(form) != OSK_OK || !(effect(form) > last * 1.5f)) break;
        ig_idle(3), last = effect(form);
    }
    wear(NECKLACE, 0), wear(NECKLACE, 1);
    enchants = alchemy();
    IG_CHECK(rounds == 8 && last > 2e6f && enchants > 2e5f, "round %d: the potion gives %.0f (%.0f as brewed), the necklace %.0f", rounds, (double)last, (double)brewed, (double)enchants);
    const std::vector<u8> strong = ig_save();
    const u32 then = ig_frame()->transitions_done;
    IG_CHECK(osk_app_load_state(strong.data(), (u32)strong.size()) == OSK_OK && ig_settle(then), "a save with it loads");
    ig_idle(30);
    IG_CHECK(near(alchemy(), enchants), "loaded: %.0f", (double)alchemy());
    ig_budget("restoration");
    ig_shutdown();
}
