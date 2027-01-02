// Scenario 72: the cart ride to Helgen stays affordable. The Vita has 16.7 ms for a frame, and from 1.1 to 1.5.1 every sixth one of
// the ride was late: each of many small things had become dearer, and some did the work of many frames in one. Counted here is what
// the processor works off (on a Mac: instructions, which don't depend on what else the computer does), not the time.
#include "ingame_harness.h"
#include <algorithm>
#ifdef __APPLE__
#include <libproc.h>
#include <unistd.h>
#endif

namespace {
double spent() {
#ifdef __APPLE__
    rusage_info_v4 r{};
    if (!proc_pid_rusage(getpid(), RUSAGE_INFO_V4, (rusage_info_t *)&r)) return (double)r.ri_instructions;
#endif
    return 0.;
}
u64 worked() { return (u64)spent(); }
const char *const ZONES[] = {"game", "world", "grass", "actors", "combat", "items", "particles", "audio", "quest", "phys", "magic", "env", "stream", "residency"};
constexpr int SECOND = 60, LENGTH = 240 * SECOND;
}

void ig_beginning(const std::string &data) {
    if (!ig_boot(data, IG_TAMRIEL, {19370.f, -78300.f, 8500.f}, 0.f, 9.f)) return;
    ig_hurry(true);
    ig_idle(2);
    const u32 done = ig_frame()->transitions_done;
    osk_app_new_game(1);
    IG_CHECK(ig_settle(done), "a new game begins on the cart");
    ig_idle(10 * SECOND); // (all that the place needs has come)
    // IG_COSTS=FILE: every frame's, and what of it each part of the game took, to look for what comes back
    FILE *to = std::getenv("IG_COSTS") ? std::fopen(std::getenv("IG_COSTS"), "w") : nullptr;
    if (to) osk_prof_set_clock(worked);
    std::vector<double> cost;
    double people = 0., things = 0.;
    for (int i = 0; i < LENGTH; i++) {
        const double a = spent();
        if (to) osk_prof_frame_begin();
        ig_idle(1);
        if (to) osk_prof_frame_end();
        cost.push_back(spent() - a);
        if (to) std::fprintf(to, "%d %.0f", i, cost[i]);
        for (const char *z : ZONES) if (to) std::fprintf(to, " %s %.0f", z, (double)osk_prof_zone_last_ms(z) * 1e3);
        if (to) std::fprintf(to, "\n");
        const OskDrawList *d = &ig_frame()->draws;
        for (u32 k = 0; k < d->count; k++) (d->items[k].bones ? people : things) += 1. / LENGTH;
    }
    if (cost[0] <= 0.) { ig_note("instructions are counted on a Mac only"); return; }
    if (to) std::fclose(to), osk_prof_set_clock(nullptr);
    double all = 0.;
    for (double c : cost) all += c / LENGTH;
    std::vector<double> s = cost;
    std::sort(s.begin(), s.end());
    const double middle = s[s.size() / 2], rare = s[s.size() * 95 / 100];
    // what comes back every so many frames: the dearest beat of each length
    for (int beat : {8, 15, 30, 60}) {
        std::vector<double> sum(beat);
        for (int i = 0; i < LENGTH; i++) sum[i % beat] += cost[i] / (LENGTH / beat);
        const int at = (int)(std::max_element(sum.begin(), sum.end()) - sum.begin());
        ig_note("every %2d frames: the dearest of them %.2f M, all %.2f M", beat, sum[at] * 1e-6, all * 1e-6);
    }
    const int dear[] = {(int)(s.end() - std::upper_bound(s.begin(), s.end(), 4e6)), (int)(s.end() - std::upper_bound(s.begin(), s.end(), 5e6)), (int)(s.end() - std::upper_bound(s.begin(), s.end(), 6e6)), (int)(s.end() - std::upper_bound(s.begin(), s.end(), 8e6))};
    ig_note("one in 100 over %.2f M, one in 1000 over %.2f M, the dearest %.2f M; frames over 4 M: %d, over 5 M: %d, over 6 M: %d, over 8 M: %d", s[s.size() * 99 / 100] * 1e-6, s[s.size() * 999 / 1000] * 1e-6, s.back() * 1e-6, dear[0], dear[1], dear[2], dear[3]);
    ig_note("a frame: middle %.2f M instructions, average %.2f M, one in 20 over %.2f M; %.0f things and %.0f parts of people drawn", middle * 1e-6, all * 1e-6, rare * 1e-6, things, people);
    // A fifth more than it took when this was written (1.6): 2.5 M, 2.5 M, 3.2 M, 4.4 M, 6.1 M, 800 and 175. Whoever makes one of them fail
    // has made the ride dearer for the Vita as well: IG_COSTS tells where.
    IG_CHECK(middle < 3.0e6 && all < 3.0e6, "a usual frame of the ride costs what it did (%.2f M, on average %.2f M)", middle * 1e-6, all * 1e-6);
    IG_CHECK(rare < 3.9e6 && s[s.size() * 99 / 100] < 5.3e6 && s[s.size() * 999 / 1000] < 8.0e6, "no frame does the work of several (one in 20 over %.2f M, in 100 over %.2f M, in 1000 over %.2f M)", rare * 1e-6, s[s.size() * 99 / 100] * 1e-6, s[s.size() * 999 / 1000] * 1e-6);
    IG_CHECK(things < 960. && people < 210., "no more is drawn than before (%.0f things, %.0f parts of people)", things, people);
}
