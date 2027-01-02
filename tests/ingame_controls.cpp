// Scenario 70: the player's own buttons (settings, Controls) while playing (issues #297, #298): a finger on a pad holds what it is
// bound to; the button that closes a menu does nothing in the game until it is let go; the direction pad's left and right, bound to
// nothing, are the favorites' quick keys.
#include "ingame_harness.h"

extern "C" {
#include "app/app_magic.h"
#include "game/player_body.h"
#include "game/favorites.h"
#include "platform/touch_areas.h"
}

namespace {
constexpr u32 FORCE = 0x13E07, SWORD = 0x12EB7, AXE = 0x13790; // Unrelenting Force, an iron sword, an iron war axe
constexpr IgV3 AT = {4000.f, -20000.f, -5170.f}; // open ground in the hills

// A finger on a pad, as input_vita.c hears it: one frame of the game with the button its half is.
OskTouchPad s_pad[2];
u32 s_was;
void touch(int rear, const OskTouchPoint *f, u32 n, f32 ly) {
    const u32 half = osk_touch_areas(&s_pad[rear], rear, f, n, IG_DT);
    OskInput in{};
    if (half & OSK_TOUCH_LEFT) in.buttons |= rear ? OSK_BTN_REAR_LEFT : OSK_BTN_FRONT_LEFT;
    if (half & OSK_TOUCH_RIGHT) in.buttons |= rear ? OSK_BTN_REAR_RIGHT : OSK_BTN_FRONT_RIGHT;
    in.pressed = in.buttons & ~s_was, in.ly = ly;
    s_was = in.buttons;
    ig_step(in);
}
f32 run(int rear, bool finger) { // how far in two and a half seconds, with a second finger on the way
    ig_stand(AT, 0.f), ig_idle(30);

    OskTouchPoint f[2] = {{1, .3f, .5f}, {2, .8f, .3f}};
    touch(rear, nullptr, 0, 0.f), touch(rear, nullptr, 0, 0.f);
    const IgV3 from = ig_player();
    for (int i = 0; i < 75; i++) f[0].x = .3f + .002f * (f32)i, touch(rear, f, finger ? i > 30 && i < 50 ? 2 : 1 : 0, 1.f);
    const f32 far = ig_dist(from, ig_player());
    for (int i = 0; i < 20; i++) touch(rear, nullptr, 0, 0.f);
    return far;
}
void pads() {
    for (int rear = 0; rear < 2; rear++) {
        const char *pad = rear ? "the rear pad" : "the screen";
        osk_ui_controls_reset();
        const f32 plain = run(rear, false);
        osk_ui_controls_remap(OSK_ACT_SPRINT, rear ? OSK_BTN_REAR_LEFT : OSK_BTN_FRONT_LEFT);
        const f32 fast = run(rear, true);
        IG_CHECK(plain > 500.f && fast > plain * 1.2f, "a finger on %s sprints as long as it lies there: %.0f units against %.0f running", pad, (double)fast, (double)plain);

        osk_ui_controls_reset();
        osk_ui_controls_remap(OSK_ACT_RIGHT_HAND, rear ? OSK_BTN_REAR_RIGHT : OSK_BTN_FRONT_RIGHT);
        ig_arm(IG_SWORD);
        for (int held = 0; held < 2; held++) {
            ig_idle(60);
            const OskTouchPoint f = {5, .7f, .5f};
            touch(rear, nullptr, 0, 0.f);
            bool power = false, blow = false;
            for (int i = 0; i < 60; i++) {
                touch(rear, &f, i < (held ? 45 : 4), 0.f);
                const u32 a = osk_app_combat_info()->action;
                power |= a == OSK_BODY_ACT_POWER, blow |= a == OSK_BODY_ACT_ATTACK_R || a == OSK_BODY_ACT_ATTACK_L; // (they alternate)
            }
            IG_CHECK(held ? power : blow && !power, "%s %s: %s", pad, held ? "held" : "tapped", power ? "a power attack" : blow ? "a blow" : "nothing");
        }
        ig_lower();
    }
    osk_ui_controls_reset();
}
// CIRCLE closes the journal, and is the player's shout.
void shouts() {
    osk_quest_set_word_state(ig_qs(), 0x13E22, 3);
    ig_arm(IG_SHOUT, FORCE), app_magic_set_voice_recovery(0.f), ig_idle(30);
    osk_ui_controls_reset();
    osk_ui_controls_remap(OSK_ACT_SHOUT, OSK_BTN_CIRCLE);
    for (const OskUiScreen s : {OSK_UI_PAUSE, OSK_UI_INVENTORY, OSK_UI_TWEEN}) {
        s == OSK_UI_INVENTORY ? osk_ui_open_inventory() : osk_ui_open(s), osk_app_pause(1);
        IG_CHECK(ig_menu_up(s), "menu %d is up", (int)s);
        const u32 before = app_magic_state()->shouts;
        bool closed = false;
        OskInput in{};
        for (int k = 0; k < 6 && !closed; k++) { // (the journal goes back a page first)
            in.buttons = in.pressed = OSK_BTN_CIRCLE;
            for (int i = 0; i < 90 && !closed; i++) ig_step(in), in.pressed = 0, closed = !osk_ui_active();
            if (!closed) ig_idle(4);
        }
        ig_hold(0, 0);
        for (int i = 0; i < 60; i++) ig_step(in); // it stays down
        ig_idle(30);
        IG_CHECK(closed && app_magic_state()->shouts == before, "menu %d: the CIRCLE that closed it does not shout (%u)", (int)s, app_magic_state()->shouts - before);
    }
    const u32 before = app_magic_state()->shouts;
    ig_hold(OSK_BTN_CIRCLE, 40), ig_idle(30);
    IG_CHECK(app_magic_state()->shouts == before + 1, "pressed anew it does");
    osk_ui_controls_reset();
}
bool worn(u32 form) {
    const OskInventory *inv = osk_inv_player();
    for (u32 i = 0; i < inv->n; i++)
        if (inv->s[i].form == form && (inv->s[i].flags & OSK_INVF_EQUIPPED)) return true;
    return false;
}
void quick_keys() {
    osk_inv_add(osk_inv_player(), SWORD, 1, 0), osk_inv_add(osk_inv_player(), AXE, 1, 0);
    osk_favorite_key_set(0, SWORD), osk_favorite_key_set(1, AXE);
    ig_idle(10);
    osk_ui_controls_reset();
    osk_inv_equip(SWORD, 0), osk_inv_equip(AXE, 0), ig_idle(10);
    ig_press(OSK_BTN_LEFT, 40);
    IG_CHECK(!worn(SWORD), "left on the direction pad has its own action first");
    ig_press(OSK_BTN_LEFT, 40); // (the view back)
    osk_ui_controls_clear(OSK_ACT_POV), osk_ui_controls_clear(OSK_ACT_SHOUT);
    ig_press(OSK_BTN_LEFT, 40);
    IG_CHECK(worn(SWORD), "bound to nothing it is quick key 1");
    ig_press(OSK_BTN_RIGHT, 40);
    IG_CHECK(worn(AXE) && !worn(SWORD), "and right is quick key 2");
    osk_ui_controls_reset();
}
}

void ig_controls(const std::string &data) {
    if (!ig_boot(data, IG_TAMRIEL, AT, 0.f, 12.f)) { IG_CHECK(false, "the game starts"); return; }
    ig_read_boxes(true);
    ig_console("tgm"), ig_idle(60); // (endless stamina)
    pads(), quick_keys(), shouts();
}
