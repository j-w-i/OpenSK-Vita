#include "app/data_check.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

const OskDataFormat osk_data_formats[] = {
    {"records", 37, 26}, {"scripts", 3}, {"questai", 16, 11}, {"env", 4}, {"world", 3}, {"anims", 15, 12}, {"horses", 1}, {"werewolf", 1}, {"killmoves", 7, 6},
    {"tails", 2}, {"actors", 15}, {"player", 11}, {"meshes", 8}, {"world2", 4}, {"waters", 2}, {"lodblk", 4}, {"collision", 6, 5}, {"navmesh", 4, 3},
    {"chargen", 2}, {"wardrobe", 2, 1}, {"audio", 5}, {"voices", 4}, {"doors", 16, 13}, {"effects", 23, 21}, {"ui", 12, 10}, {"worldmap", 1},
    {"lodsnow", 1}, {"occmesh", 3}, {"actorlod", 2, 1}, {"textail", 1}, {"relayout", 1}, {"atsolid", 1}, {"physics", 7, 6},
    {NULL, 0}};

int osk_data_check(const char *root, char *msg, u32 cap) {
    enum { N = OSK_ARRAY_COUNT(osk_data_formats) - 1 };
    int have[N], complete = 0, there, older = 0, newer = 0;
    u32 files = 0, bad = 0;
    char path[320], line[256], first[96] = "";
    memset(have, 0, sizeof have);
    msg[0] = 0;
    snprintf(path, sizeof path, "%sopensk_manifest.txt", root);
    FILE *f = fopen(path, "r");
    there = f != NULL;
    while (f && fgets(line, sizeof line, f)) {
        char name[96];
        long long n;
        if (sscanf(line, "format %95s %lld", name, &n) == 2) {
            for (u32 i = 0; i < N; i++) if (!strcmp(name, osk_data_formats[i].stage)) have[i] = (int)n;
        } else if (sscanf(line, "file %95s %lld", name, &n) == 2) {
            struct stat st;
            files++;
            snprintf(path, sizeof path, "%s%s", root, name);
            if (stat(path, &st) == 0 && (long long)st.st_size == n) continue;
            if (!bad++) snprintf(first, sizeof first, "%s", name);
            OSK_LOGW("data: %s is not the converted file (%lld bytes, should be %lld)", name, stat(path, &st) == 0 ? (long long)st.st_size : -1ll, n);
        } else if (!strncmp(line, "complete yes", 12)) complete = 1;
    }
    if (f) fclose(f);
    for (u32 i = 0; i < N; i++) {
        if (have[i] == osk_data_formats[i].format) continue;
        if (osk_data_formats[i].since && have[i] >= osk_data_formats[i].since && have[i] < osk_data_formats[i].format) {
            OSK_LOGI("data: part '%s' has format %d of %d: all works, but it lacks what is new", osk_data_formats[i].stage, have[i], osk_data_formats[i].format);
            continue;
        }
        if (have[i] > osk_data_formats[i].format) newer++;
        else older++;
        OSK_LOGW("data: part '%s' has format %d, this version reads %d", osk_data_formats[i].stage, have[i], osk_data_formats[i].format);
    }
    OSK_LOGI("data: manifest %s, %u files, %u not as converted, %d parts older, %d newer", there ? "read" : "MISSING", (unsigned)files, (unsigned)bad, older, newer);
    if (!there || (older && !newer))
        snprintf(msg, cap, "The game files on this Vita were made by an older version of OpenSK-Vita. Parts of the game will not work.\n\n"
                           "On your computer, start this version's installer, choose Convert, then Copy to the Vita.");
    else if (newer)
        snprintf(msg, cap, "The game files on this Vita are for a newer version of OpenSK-Vita.\n\nPlease update the game as well.");
    else if (!files || !complete)
        snprintf(msg, cap, "The game files on this Vita are not finished.\n\nOn your computer, start the installer, choose Convert, then Copy to the Vita.");
    else if (bad)
        snprintf(msg, cap, "%u game files on this Vita are missing or are not the newest ones (%s%s).\n\nOn your computer, start the installer and choose Copy to the Vita again.",
                 (unsigned)bad, first, bad > 1 ? ", ..." : "");
    return !msg[0];
}
