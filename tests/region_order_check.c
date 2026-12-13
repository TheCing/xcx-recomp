// Driver for tests/region_order_test.py: runtime/region_order.c on regions given on stdin.
// Input: one region per line, "<mod> <name> <after|before|-> <spot or ->", in Mod priority order; then a line "panel"
// followed by the panel's game keys (key names, or "-" for an entry no region goes beside).
// Output: one line per row: "game <key or -> " or "mod <mod>/<name>", then lines "why <mod>/<name> <n>" for regions at
// the end that named a spot.
#include "region_order.h"
#include <stdio.h>
#include <string.h>

#define MAXR 300
static char mods[MAXR][64], names[MAXR][96], spots[MAXR][160];

int main(void) {
    RegionPlace p[MAXR];
    RegionSpot s[MAXR];
    int n = 0, keys[64], ng = 0;
    char line[512], panel_keys[64][64];
    while (fgets(line, sizeof line, stdin)) {
        char a[64], b[96], c[16], d[160];
        if (!strncmp(line, "panel", 5)) {
            char *t = strtok(line + 5, " \t\r\n");
            while (t && ng < 64) {
                snprintf(panel_keys[ng], sizeof panel_keys[ng], "%s", t);
                keys[ng++] = region_order_key(t);
                t = strtok(NULL, " \t\r\n");
            }
            continue;
        }
        if (sscanf(line, "%63s %95s %15s %159s", a, b, c, d) != 4 || n >= MAXR) continue;
        snprintf(mods[n], sizeof mods[n], "%s", a);
        snprintf(names[n], sizeof names[n], "%s", b);
        snprintf(spots[n], sizeof spots[n], "%s", strcmp(d, "-") ? d : "");
        p[n] = (RegionPlace){mods[n], names[n], spots[n], !strcmp(c, "before")};
        n++;
    }
    region_order_resolve(p, n, s);
    int rows[MAXR + 64];
    int r = region_order_panel(keys, ng, s, n, rows, MAXR + 64);
    for (int i = 0; i < r; i++) {
        if (rows[i] >= 0) printf("game %s\n", panel_keys[rows[i]]);
        else printf("mod %s/%s\n", mods[-1 - rows[i]], names[-1 - rows[i]]);
    }
    for (int i = 0; i < n; i++) if (s[i].why) printf("why %s/%s %d\n", mods[i], names[i], s[i].why);
    return 0;
}
