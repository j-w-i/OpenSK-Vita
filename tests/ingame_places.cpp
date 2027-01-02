// Places that looked wrong to players: what is drawn there, and what is not there yet.
#include "ingame_harness.h"

namespace {
constexpr u32 SOLITUDE = 0x37EDFu;

bool drawn_at(IgV3 at) { // the model itself, not its distant version
    const OskDrawList &d = ig_frame()->draws;
    for (u32 i = 0; i < d.count; i++) {
        const f32 *m = d.items[i].world;
        if (m && !d.items[i].lod && std::fabs(m[3] - at.x) < 1.f && std::fabs(m[7] - at.y) < 1.f && std::fabs(m[11] - at.z) < 1.f) return true;
    }
    return false;
}
struct Distant { int draws = 0, with_it = 0; };
Distant distant_city() { // the distant buildings of cells -16..-13, 24..27: they stand where they are (no matrix), and cells
    const OskDrawList &d = ig_frame()->draws; // around the player are left out of them, 1 << (row * 4 + column). Cell -14,25 is 0x40
    Distant r;
    for (u32 i = 0; i < d.count; i++) {
        const OskDrawItem &it = d.items[i];
        if (it.lod != 4 || (it.world && (it.world[3] != 0.f || it.world[7] != 0.f)) || (it.lod_cell_mask & 0x0222u) != 0x0222u) continue;
        r.draws++, r.with_it += !(it.lod_cell_mask & 0x40u);
    }
    return r;
}
}

// 62: with 3x3 detailed cells (Performance) the ground of half of Solitude belongs to a cell outside them while the player
// stands on it. Its distant version lay over the real lawn from the gate's arch on.
void ig_far_ground(const std::string &data) {
    ig_quality("m3");
    const IgV3 lawn = {-61800.f, 105300.f, -8000.f}, half_a_city = {-55488.f, 104640.f, -8512.f};
    if (!ig_boot(data, SOLITUDE, lawn, 60.f * (f32)M_PI / 180.f, 12.f)) { IG_CHECK(false, "the game starts in Solitude"); return; }
    ig_read_boxes(true);
    ig_idle(60);
    ig_until(600, [&] { return drawn_at(half_a_city) && [] { const Distant c = distant_city(); return c.draws && !c.with_it; }(); });
    IG_CHECK(drawn_at(half_a_city), "the city's ground is drawn although its own cell is two cells away");
    const Distant c = distant_city();
    IG_CHECK(c.draws && !c.with_it, "its distant version is not there (%d draws of the distant city, %d with it)", c.draws, c.with_it);
    const OskWorldStats *w = osk_world_stats();
    ig_note("%u cells in detail, %u draws", w->lod_cells_covered, w->draws);
    ig_travel(SOLITUDE, 0, {-66000.f, 105000.f, -8000.f}, 90.f * (f32)M_PI / 180.f);
    ig_idle(200);
    IG_CHECK(!drawn_at(half_a_city), "from before the gate it is distant as ever (the 3x3 cells stay what they are)");
}
