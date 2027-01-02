/* Part of actor.c. How far a body reaches out before it, as the original counts the distance between two who fight: from edge to edge,
 * whatever side they stand on (TESV.exe 0x7e2d60, with 0x6ae080 for each: the NPC_ records' own bounds, the front of them, times its
 * size; 14 for people). The same distance says whether a blow may begin and whether it lands. Measured in the original: a wolf 89,
 * a sabre cat 100, a mammoth 265, a giant 25. */
static const struct { const char *dir; u16 front; } kFronts[] = {
    {"character", 14}, {"canine", 74}, {"bear", 100}, {"sabrecat", 100}, {"draugr", 34}, {"skeever", 62}, {"frostbitespider", 67}, {"falmer", 24},
    {"troll", 36}, {"giant", 25}, {"mammoth", 264}, {"mudcrab", 41}, {"chaurus", 119}, {"horker", 114}, {"hagraven", 24}, {"icewraith", 17},
    {"spriggan", 59}, {"slaughterfish", 35}, {"dragonpriest", 18}, {"dwarvensteamcenturion", 64}, {"dwarvenspherecenturion", 39}, {"dwarvenspider", 44},
    {"wisp", 30}, {"witchlight", 30}, {"atronachflame", 11}, {"atronachfrost", 33}, {"atronachstorm", 31}, {"deer", 139}, {"goat", 59}, {"cow", 90},
    {"horse", 103}, {"ambient/hare", 18}, {"werewolfbeast", 14}, {"vampirelord", 14}, {"dlc01/chaurusflyer", 57}, {"dlc01/vampirebrute", 27},
    {"dlc02/benthiclurker", 25}, {"dlc02/boarriekling", 99}, {"dlc02/hmdaedra", 44}, {"dlc02/netch", 109}, {"dlc02/riekling", 22}, {"dlc02/scrib", 77},
};
static f32 front_of(const Actor *a) { /* 0: not known (a dragon: its body is found piece by piece) */
    AnimSet *S = &G.sets[a->set];
    if (!S->front) {
        S->front = 1;
        for (u32 i = 0; i < OSK_ARRAY_COUNT(kFronts); i++) if (set_of(S, kFronts[i].dir)) S->front = (u16)(kFronts[i].front + 1u);
    }
    return (f32)(S->front - 1u) * a->scale;
}
