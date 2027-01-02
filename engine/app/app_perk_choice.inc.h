/* What a perk lets the player do with somebody or something besides the usual ("Add Activate Choice", entry point 14): a
 * vampire's Feed on a sleeper, Namira's ring, the blood Septimus wants of five elves (DA04), the Tower Stone's lock, the
 * werewolf's meal. The game asks "What would you like to do?" (0x7432b5). An entry that runs at once is never in that
 * list; it takes the place of the usual only when it says so: the werewolf's meal does, Dawnguard's word to its coffin
 * quest on whatever is touched (every player has that perk) and the Aetherial Crown's to a standing stone do not.
 * An entry's spell goes onto what it is done to, and its script runs besides ("Turn into Vampire" has both).
 * Part of app.c. */
#define PERK_CHOICES 6
#define PERK_AT_ONCE 1 /* EPF3, "Run Immediately" */
#define PERK_INSTEAD 2 /* "Replace Default" */
enum { PC_BODY, PC_PERSON, PC_LOCK };
static struct {
    u32 ref, skip, n, did; /* skip: the usual was picked, it is not asked again; did: on whom a choice ran last */
    int kind, wanted; /* wanted: the test player's pick (1.. = the n-th choice), 0: the usual */
    struct { u32 perk, spell; u16 fragment; char label[64]; } c[PERK_CHOICES];
} s_pc;

static void perk_choice_run(u32 i) {
    s_pc.did = s_pc.ref;
    OskQuestSys *qs = osk_quest_app_sys();
    OSK_LOGI("items: \"%s\" on %08x (perk %08x)", s_pc.c[i].label, (unsigned)s_pc.ref, (unsigned)s_pc.c[i].perk);
    if (s_pc.c[i].spell) app_magic_spell_reaches(0x14u, s_pc.c[i].spell, s_pc.ref, script_spell_hit);
    if (qs) osk_quest_perk_choice(qs, s_pc.c[i].perk, s_pc.c[i].fragment, s_pc.ref);
}
static void perk_choice_answer(void *user, int button) {
    (void)user;
    if (!s_pc.ref) return;
    if (button > 0 && button <= (int)s_pc.n) perk_choice_run((u32)button - 1);
    else if (button == 0) s_pc.skip = s_pc.ref;
    if (button) s_pc.ref = 0;
}
/* What runs at once on `ref`; 1 = in place of the usual. For whatever has no choices to offer: beds, stones, chests */
static int perk_choice_now(u32 ref) {
    if (!ref || !s_perk_engine_ready) return 0;
    const OskPerkActive *a[PERK_CHOICES];
    u32 n = osk_pperk_activate_choices(&s_player_perks, ref, a, PERK_CHOICES);
    int instead = 0;
    if (n > PERK_CHOICES) n = PERK_CHOICES;
    for (u32 i = 0; i < n; i++) {
        const OskRecPerkEntry *e = a[i]->entry;
        const u32 perk = a[i]->perk;
        if (!(e->stage_or_flags & PERK_AT_ONCE)) continue;
        if (e->stage_or_flags & PERK_INSTEAD) instead = 1, s_pc.did = ref;
        if (e->form) app_magic_spell_reaches(0x14u, e->form, ref, script_spell_hit);
        if (osk_quest_app_sys()) osk_quest_perk_choice(osk_quest_app_sys(), perk, (u16)e->value[1], ref);
        if (instead) { OSK_LOGI("items: perk %08x has its way with %08x", (unsigned)perk, (unsigned)ref); break; }
    }
    return instead;
}
/* 1 = he is asked (or it is done): nothing else happens with it now */
static int perk_choice_offer(u32 ref, int kind) {
    if (s_pc.skip == ref) { s_pc.skip = 0; return 0; }
    if (!ref || !s_perk_engine_ready) return 0;
    if (perk_choice_now(ref)) return 1;
    const OskPerkActive *a[PERK_CHOICES];
    u32 n = 0, all = osk_pperk_activate_choices(&s_player_perks, ref, a, PERK_CHOICES);
    if (all > PERK_CHOICES) all = PERK_CHOICES;
    for (u32 i = 0; i < all; i++)
        if (!(a[i]->entry->stage_or_flags & PERK_AT_ONCE)) a[n++] = a[i];
    if (!n) return 0;
    memset(&s_pc.c, 0, sizeof s_pc.c);
    s_pc.ref = ref, s_pc.kind = kind, s_pc.n = n;
    const char *b[PERK_CHOICES + 2] = {kind == PC_BODY ? "Search" : kind == PC_LOCK ? "Unlock" : A.player.sneaking ? "Pickpocket" : "Talk"};
    for (u32 i = 0; i < n; i++) {
        const OskRecPerkEntry *e = a[i]->entry;
        s_pc.c[i].perk = a[i]->perk, s_pc.c[i].spell = e->form, s_pc.c[i].fragment = (u16)e->value[1];
        if (!e->label || !osk_rec_shared_str(e->label, s_pc.c[i].label, sizeof s_pc.c[i].label)) snprintf(s_pc.c[i].label, sizeof s_pc.c[i].label, "Activate");
        b[i + 1] = s_pc.c[i].label;
    }
    const int bot = s_bot ? s_pc.wanted - 1 : -1; /* (nobody to answer a box) */
    if (bot >= 0 && bot < (int)n) { perk_choice_run((u32)bot); s_pc.ref = 0; return 1; }
    b[n + 1] = "Cancel";
    if (!osk_ui_box("What would you like to do?", b, n + 2, perk_choice_answer, NULL)) { s_pc.ref = 0; return 0; }
    osk_app_pause(1);
    return 1;
}
static void pickpocket_begin(u32 ref);
static void perk_choice_frame(void) {
    if (s_pc.skip && !app_paused()) { /* the usual, after all */
        const u32 ref = s_pc.ref;
        s_pc.ref = 0;
        OskActorState as;
        if (s_pc.kind == PC_PERSON) {
            s_pc.skip = 0;
            if (A.player.sneaking) pickpocket_begin(ref);
            else if (osk_actors_get(ref, &as) && !as.dead) osk_dialogue_begin(ref);
        } else if (s_pc.kind == PC_LOCK) unlock(ref, ref_lock(ref));
        else if (IT.target.ref == ref) items_activate();
        s_pc.skip = 0;
    }
}
