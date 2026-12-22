// A long session must not lose static collision: the mesh table (SCOL_TABLE, built small here) used to keep an entry
// for every mesh ever seen, so after enough places every new mesh got none and the player fell through floors
// (Dragonsreach arrived with 242 of its 831 instances after hours of the main quest). Dragonsreach, then ruins and
// caves until the table must have been reclaimed, then Dragonsreach again: the same instances.
// Needs $OSK_REAL_DATA or ~/OpenSK-Vita-data/ (else skipped, 77).
#include "app_test_paks.h"
extern "C" {
#include "quest/quest.h"
#include "ui/ui_console.h"
}

static const OskAppFrame *F;
static std::string s_dir;

static const OskAppFrame *idle(int n) { return F = run(nullptr, n); }
static void settle(u32 done) {
    for (int i = 0; i < 6000; i++) {
        idle(1);
        if (F->transitions_done > done && F->transition == OSK_APP_TRANSITION_NONE) break;
    }
}
static u32 travel(u32 cell, f32 x, f32 y, f32 z, const char *name) {
    const u32 d = F ? F->transitions_done : 0;
    const f32 p[3] = {x, y, z};
    CHECK_EQ(osk_app_travel(0, cell, p, 0.f), OSK_OK);
    settle(d);
    u32 used = 0, pend = 1, rec = 0, full = 0, n = 0;
    for (int i = 0; i < 3000 && pend; i++) { // every payload in and every cell added
        idle(1);
        n = osk_app_static_collision(&used, &pend, &rec, &full);
    }
    idle(30);
    /* people open the doors in their way, and an open door's own collision is out: shut, it has to be back */
    OskQuestSys *qs = osk_quest_app_sys();
    for (int i = 0, open = 1; qs && open && i < 20; i++) {
        const OskWorldCell *cells[16];
        const u32 nc = osk_world_ready_cells(cells, 16);
        open = 0;
        for (u32 c = 0; c < nc; c++)
            for (u32 k = 0; k < cells[c]->ref_count; k++) {
                const OskCellRef &r = cells[c]->refs[k];
                if (!(r.flags & OSK_REFF_DOOR) || !osk_quest_door_open(qs, r.form_id)) continue;
                std::printf("  door %08x stands open: shut again\n", (unsigned)r.form_id);
                osk_quest_door_use(qs, r.form_id, r.base_form_id, 0x14), open = 1;
            }
        if (open) idle(90);
    }
    n = osk_app_static_collision(&used, &pend, &rec, &full);
    std::printf("  %-28s %5u instances, table %u used, %u reclaimed, %u refused\n", name, n, used, rec, full);
    return n;
}

int main() {
    const char *e = std::getenv("OSK_REAL_DATA"), *home = std::getenv("HOME");
    s_dir = e ? e : std::string(home ? home : "") + "/OpenSK-Vita-data/";
    if (s_dir.back() != '/') s_dir += '/';
    struct stat sb;
    for (const char *f : {"interiors.osk", "collision.osk", "meshes.osk"})
        if (stat((s_dir + f).c_str(), &sb)) { std::printf("no %s%s: skipped\n", s_dir.c_str(), f); return 77; }
    static OskGpuApi api;
    api = mock_gpu();
    OskAppConfig cfg;
    osk_app_default_config(&cfg);
    cfg.gpu = &api, cfg.data_root = s_dir.c_str(), cfg.no_audio = 1;
    CHECK_EQ(osk_app_init(&cfg), OSK_OK);
    F = run(nullptr, 1);
    settle(0);
    idle(60);

    const u32 first = travel(0x165A3, 868, 1800, -80, "Dragonsreach");
    CHECK(first > 100);
    static const struct { u32 cell; f32 x, y, z; const char *name; } k[] = {
        {0x371DE, 8700, -5340, -2050, "Bleak Falls Barrow"}, {0x371DD, 238, -320, -240, "Bleak Falls Sanctum"},
        {0x152C0, 0, 0, 0, "Ansilvund"},                    {0x58B4C, 0, 0, 0, "Nchuand-Zel"},
        {0x275D8, 0, 0, 0, "Tolvald's Cave"},               {0x67F2A, 0, 0, 0, "Snapleg Cave"},
        {0x1FC66, 0, 0, 0, "Shimmermist Cave"},             {0x133C9, 0, 0, 0, "Riverwood Trader"},
    };
    for (const auto &c : k) travel(c.cell, c.x, c.y, c.z, c.name);
    u32 rec = 0, full = 0;
    osk_app_static_collision(nullptr, nullptr, &rec, &full);
    CHECK_EQ(full, 0u); // no mesh was left without collision for want of a table entry
    if (!rec) std::printf("  the table was never reclaimed: the places above do not fill SCOL_TABLE %u\n", (unsigned)SCOL_TABLE_TEST);
    CHECK(rec > 0);
    const u32 again = travel(0x165A3, 868, 1800, -80, "Dragonsreach again");
    CHECK_EQ(again, first);
    osk_app_shutdown();
    return g_failures ? 1 : 0;
}
