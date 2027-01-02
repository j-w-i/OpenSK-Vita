/* Survival Mode of the Special Edition (docs/survival/README.md). Its plugin does the work in scripts; what SkyrimSE.exe has of its own
 * for it is here and in the menus: the HUD's numbers, how warm the player's clothes are, and that a level waits for a bed.
 * Included by app.c. */
#define GLOB_SURVIVAL_ON 0x05000828u       /* Survival_ModeToggle */
#define GLOB_SURVIVAL_ALLOWED 0x05000A0Fu  /* Survival_ModeCanBeEnabled */
#define GLOB_SURVIVAL_TEMPERATURE 0x01002EDDu
#define GLOB_SURVIVAL_COLD 0x01002EDEu     /* these three: percent of health, stamina and magicka lost */
#define GLOB_SURVIVAL_HUNGER 0x01002EDFu
#define GLOB_SURVIVAL_EXHAUSTION 0x01002EE0u
#define AV_WARMTH 76                       /* Variable09: what food and perks add */
#define TORCH_WARMTH 50.f
static struct {
    u8 rested;  /* 1 = slept with a level waiting, 2 = the skills menu is up for it */
} s_survival;

static int survival_on(void) {
    const OskQuestSys *qs = osk_quest_app_sys();
    return qs && (int)osk_quest_global(qs, GLOB_SURVIVAL_ON) == 1;
}
static void survival_set(int on) {
    OskQuestSys *qs = osk_quest_app_sys();
    if (qs) osk_quest_set_global(qs, GLOB_SURVIVAL_ON, on ? 1.f : 0.f);
    osk_items_set_survival(survival_on());
}
/* Actor.GetWarmthRating (0x41de80 of SkyrimSE.exe): all that is worn, a torch in the hand, and Variable09. */
static f32 survival_warmth(u32 ref) {
    f32 sum = 0.f, more = 0.f;
    if (ref == 0u || ref == 0x14u) {
        OskInvEquipStats es;
        osk_inv_equip_stats(&es);
        for (u32 i = 0; i < es.worn_count; i++) sum += osk_item_warmth(es.worn[i]);
        if (es.shield) sum += osk_item_warmth(es.shield);
        if (es.torch) sum += TORCH_WARMTH;
    } else {
        u32 had[32], n = 0;
        for (u32 slot = 30; slot < 62; slot++) {
            f32 v = 0.f;
            u32 form = 0, k = 0;
            if (!worn_in_slot(ref, slot, &v)) continue;
            memcpy(&form, &v, sizeof form);
            while (k < n && had[k] != form) k++;
            if (!form || k < n) continue;
            had[n++] = form;
            sum += osk_item_warmth(form);
        }
    }
    if (osk_quest_app_sys()) (void)osk_quest_actor_value(osk_quest_app_sys(), ref ? ref : 0x14u, AV_WARMTH, 0, &more);
    return sum + more;
}
static void survival_hud(OskHudInput *hi) {
    const OskQuestSys *qs = osk_quest_app_sys();
    hi->survival = (u8)survival_on();
    if (!hi->survival) return;
    const int t = (int)osk_quest_global(qs, GLOB_SURVIVAL_TEMPERATURE);
    hi->temperature = (u8)(t < 0 || t > 4 ? 0 : t);
    hi->penalty[0] = (f32)(int)osk_quest_global(qs, GLOB_SURVIVAL_COLD) / 100.f;
    hi->penalty[1] = (f32)(int)osk_quest_global(qs, GLOB_SURVIVAL_EXHAUSTION) / 100.f;
    hi->penalty[2] = (f32)(int)osk_quest_global(qs, GLOB_SURVIVAL_HUNGER) / 100.f;
    for (int k = 0; k < 3; k++) hi->penalty[k] = fminf(1.f, fmaxf(0.f, hi->penalty[k]));
}
/* He wakes: the level that waits can be taken now (0x7415a0). */
static void survival_woke(void) {
    if (survival_on() && app_skills() && osk_skills_level_waiting(app_skills()) && !beast_on()) s_survival.rested = 1;
}
static void survival_frame(void) {
    osk_items_set_survival(survival_on());
    if (s_survival.rested == 1 && !osk_ui_active()) osk_ui_open(OSK_UI_SKILLS), osk_app_pause(1), s_survival.rested = 2;
    else if (s_survival.rested == 2 && osk_ui_screen() != OSK_UI_SKILLS) s_survival.rested = 0;
}
static void survival_menus(OskUiContext *c) {
    const OskQuestSys *qs = osk_quest_app_sys();
    c->survival = (u8)survival_on();
    c->survival_allowed = (u8)(qs && (int)osk_quest_global(qs, GLOB_SURVIVAL_ALLOWED) == 1);
    c->set_survival = survival_set;
    c->level_barred = (u8)(c->survival && s_survival.rested != 2);
    c->warmth = c->survival ? survival_warmth(0x14u) : 0.f;
}
void osk_app_survival_says(int set, char *out, u32 cap) {
    OskQuestSys *qs = osk_quest_app_sys();
    f32 v[3] = {0.f, 0.f, 0.f};
    if (!qs) { snprintf(out, cap, "no quests"); return; }
    if (set >= 0) survival_set(set);
    for (int k = 0; k < 3; k++) (void)osk_quest_actor_value(qs, 0x14u, 69 + k, 0, &v[k]); /* Variable02.. */
    snprintf(out, cap, "%s, menu %d, allowed %d, temperature %d, needs: cold %.0f, exhaustion %.0f, hunger %.0f; lost: cold %.0f%% %.1f, exhaustion %.0f%% %.1f, hunger %.0f%% %.1f; health %.0f of %.0f, "
             "magicka %.0f of %.0f, stamina %.0f of %.0f; warmth %.0f, lockpick %.1f, carries %.0f of %.0f, swings %.2f %.2f (perk %d); %s",
             survival_on() ? "on" : "off", osk_ui_active() ? (int)osk_ui_screen() : 0, (int)osk_quest_global(qs, GLOB_SURVIVAL_ALLOWED), (int)osk_quest_global(qs, GLOB_SURVIVAL_TEMPERATURE),
             (double)osk_quest_global(qs, 0x0500081Bu), (double)osk_quest_global(qs, 0x05000816u), (double)osk_quest_global(qs, 0x0500081Au),
             (double)osk_quest_global(qs, GLOB_SURVIVAL_COLD), (double)v[2], (double)osk_quest_global(qs, GLOB_SURVIVAL_EXHAUSTION), (double)v[1],
             (double)osk_quest_global(qs, GLOB_SURVIVAL_HUNGER), (double)v[0], (double)CB.pc.av.cur[0], (double)CB.pc.av.base[0], (double)CB.pc.av.cur[1],
             (double)CB.pc.av.base[1], (double)CB.pc.av.cur[2], (double)CB.pc.av.base[2], (double)survival_warmth(0x14u), (double)osk_items_weight(0xAu, NULL, NULL),
             (double)player_carries(), (double)player_carry_cap(), (double)CB.pc.speed_mult, (double)CB.pc.left_speed_mult,
             CB.pc.dual_wield ? CB.pc.perk_dual_flurry : 0, osk_app_no_travel() ? osk_app_no_travel() : "can travel");
}
