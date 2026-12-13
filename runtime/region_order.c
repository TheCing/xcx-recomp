// Where mod regions go in the panels' lists (region_order.h, docs/regions.md "Placing a region in the lists").
//
// Each region that names a spot hangs off it: off a game region (one of REGION_ORDER_KEYS) or off another mod region.
// Reading the full list top to bottom, a spot's "before" regions come first (in the order given: Mod priority, then
// mod.json), then the spot itself, then its "after" regions; a region placed next to a mod region brings its own
// neighbors along. That order is worked out once (region_order_resolve). Each panel then takes the rows it shows
// (region_order_panel): a region goes on its side of the game region its chain of neighbors starts at or, when the
// panel doesn't show that one, beside the nearest game region in the full list's order that it does show.
#include "region_order.h"
#include <stdlib.h>
#include <string.h>

static const char *const key_names[REGION_ORDER_KEYS] = {
    "primordia", "noctilum", "oblivia", "sylvalum", "cauldros", "industrial-district", "commercial-district",
    "residential-district", "undeveloped-area", "administrative-district", "armory-alley", "blade-barracks",
};

const char *region_order_key_name(int key) { return key >= 0 && key < REGION_ORDER_KEYS ? key_names[key] : NULL; }

int region_order_key(const char *name) {
    for (int k = 0; name && k < REGION_ORDER_KEYS; k++)
        if (!strcmp(name, key_names[k])) return k;
    return -1;
}

// The node a region's spot names: a game key as -1 - key, a region as its index; NO_SPOT when none.
#define NO_SPOT (-1000)
static int spot_of(const RegionPlace *p, int n, int i) {
    const char *s = p[i].spot;
    const char *slash = strchr(s, '/');
    if (slash) {   // "<mod id>/<name>"
        size_t ml = (size_t)(slash - s);
        if (!ml) return NO_SPOT;   // "/name": no mod id (a region without a mod.json entry can't be named)
        for (int j = 0; j < n; j++)
            if (strlen(p[j].mod) == ml && !strncmp(p[j].mod, s, ml) && !strcmp(p[j].name, slash + 1)) return j;
        return NO_SPOT;
    }
    int k = region_order_key(s);
    if (k >= 0) return -1 - k;
    for (int j = 0; j < n; j++)   // a region of the same mod
        if (!strcmp(p[j].mod, p[i].mod) && !strcmp(p[j].name, s)) return j;
    return NO_SPOT;
}

typedef struct {
    const RegionPlace *p;
    RegionSpot *out;
    const int *parent;
    int n, rank;
} Walk;

// Region i and what hangs off it, in reading order; key/before: the game key the chain starts at and its side.
static void emit(Walk *w, int i, int key, int before) {
    w->out[i].key = key;
    w->out[i].before = before;
    w->out[i].rank = -2;   // being read (only marks it visited: a circle's regions are never reached from a root)
    for (int j = 0; j < w->n; j++)
        if (w->parent[j] == i && w->p[j].before && w->out[j].rank == -1) emit(w, j, key, before);
    w->out[i].rank = w->rank++;
    for (int j = 0; j < w->n; j++)
        if (w->parent[j] == i && !w->p[j].before && w->out[j].rank == -1) emit(w, j, key, before);
}

void region_order_resolve(const RegionPlace *p, int n, RegionSpot *out) {
    int *parent = malloc((size_t)(n > 0 ? n : 1) * sizeof *parent);
    for (int i = 0; i < n; i++) out[i] = (RegionSpot){-1, -1, 0, 0};
    if (!parent) {   // everything at the end, as given
        for (int i = 0; i < n; i++) out[i].why = p[i].spot && p[i].spot[0] ? 4 : 0;
        return;
    }
    for (int i = 0; i < n; i++) {
        int named = p[i].spot && p[i].spot[0];
        parent[i] = named ? spot_of(p, n, i) : NO_SPOT;
        if (named && parent[i] == NO_SPOT) out[i].why = 1;
        if (parent[i] == i) { parent[i] = NO_SPOT; out[i].why = 2; }
    }
    Walk w = {p, out, parent, n, 0};
    for (int k = 0; k < REGION_ORDER_KEYS; k++) {
        for (int j = 0; j < n; j++)
            if (parent[j] == -1 - k && p[j].before && out[j].rank == -1) emit(&w, j, k, 1);
        for (int j = 0; j < n; j++)
            if (parent[j] == -1 - k && !p[j].before && out[j].rank == -1) emit(&w, j, k, 0);
    }
    // then the regions with no spot (or one that can't be found), in the order given, each with what hangs off it
    for (int i = 0; i < n; i++)
        if (parent[i] == NO_SPOT && out[i].rank == -1) emit(&w, i, -1, 0);
    // never reached: in a circle, or placed next to one (its chain of neighbors runs into the circle)
    for (int i = 0; i < n; i++) {
        if (out[i].rank >= 0) continue;
        int at = parent[i], steps = 0;
        while (at >= 0 && at != i && steps++ < n) at = parent[at];
        out[i] = (RegionSpot){-1, -1, 0, at == i ? 2 : 3};
    }
    free(parent);
}

int region_order_panel(const int *keys, int ngame, const RegionSpot *s, int n, int *rows, int cap) {
    int present[REGION_ORDER_KEYS];
    for (int k = 0; k < REGION_ORDER_KEYS; k++) present[k] = -1;
    for (int g = 0; g < ngame; g++)
        if (keys[g] >= 0 && keys[g] < REGION_ORDER_KEYS && present[keys[g]] < 0) present[keys[g]] = g;
    // each placed region's game entry in this panel (entry, side); -1: the end
    size_t sz = (size_t)(n > 0 ? n : 1) * sizeof(int);
    int *entry = malloc(sz), *side = malloc(sz), *order = malloc(sz);
    int r = 0;
    if (!entry || !side || !order) {   // no memory: the game's entries, then the regions as given
        for (int g = 0; g < ngame && r < cap; g++) rows[r++] = g;
        for (int i = 0; i < n && r < cap; i++) rows[r++] = -1 - i;
        free(entry); free(side); free(order);
        return r;
    }
    for (int i = 0; i < n; i++) {
        entry[i] = -1;
        side[i] = 0;
        if (s[i].key < 0) continue;   // at the end
        int k = s[i].key;
        if (present[k] >= 0) { entry[i] = present[k]; side[i] = s[i].before; continue; }
        // the panel doesn't show its key: after the nearest shown key before it, else before the nearest after it
        for (int b = k - 1; b >= 0 && entry[i] < 0; b--)
            if (present[b] >= 0) { entry[i] = present[b]; side[i] = 0; }
        for (int a = k + 1; a < REGION_ORDER_KEYS && entry[i] < 0; a++)
            if (present[a] >= 0) { entry[i] = present[a]; side[i] = 1; }
    }
    // the placed regions in full-list order (rank), then the rest in the order given
    int m = 0;
    for (int i = 0; i < n; i++) if (s[i].rank >= 0) order[m++] = i;
    for (int a = 1; a < m; a++) {   // insertion sort by rank (a few dozen regions)
        int v = order[a], b = a - 1;
        while (b >= 0 && s[order[b]].rank > s[v].rank) { order[b + 1] = order[b]; b--; }
        order[b + 1] = v;
    }
    for (int g = 0; g < ngame; g++) {
        for (int q = 0; q < m; q++) if (entry[order[q]] == g && side[order[q]] && r < cap) rows[r++] = -1 - order[q];
        if (r < cap) rows[r++] = g;
        for (int q = 0; q < m; q++) if (entry[order[q]] == g && !side[order[q]] && r < cap) rows[r++] = -1 - order[q];
    }
    for (int q = 0; q < m; q++) if (entry[order[q]] < 0 && r < cap) rows[r++] = -1 - order[q];   // at the end
    for (int i = 0; i < n && r < cap; i++) if (s[i].rank < 0) rows[r++] = -1 - i;                // circles last
    free(entry); free(side); free(order);
    return r;
}
