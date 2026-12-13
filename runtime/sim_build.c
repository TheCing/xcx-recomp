// Simulated online: what a squad member has played to: a level, a class that fits it,
// the weapons that class uses, armor and arts to match, and a profile line, all from the game's own data (the tables
// read once through the game's table reader, the names and profile words from its text files) and fixed per BLADE of
// the pool.
//
// - Level (Quick Assignment squads): about 8% at 5..12, 72% at 13..60, 20% at 61..99, thinning towards 99.
// - Class: class ranks come with play, so a level gives a number of ranks earned; a BLADE walks Drifter, then the
//   first class of one of the three lines, then one of its two next classes, then that one's last class
//   (CHR_ClassInfo's promotions), ten ranks each. A third of those who mastered a last class have since moved to
//   another class at rank 10 (players changed classes for skills).
// - Weapons: the class's melee and ranged weapon types (CHR_ClassInfo), a weapon of each from WPN_PcList at most at
//   the BLADE's level and at most ten levels below the best one they could use.
// - Armor (AMR_PcList): mostly (60%) a matching set (pieces next to each other in the table at one level), otherwise pieces picked one by one, the
//   same way as weapons. Fashion (the layer shown over it): about 10% under level 30, rising to about 40% at 60+.
// - Arts: three or four of each weapon type's arts (BTL_ArtsList rows with ArtsNo above 0; an art is 256 + its row).
// - Profile line (MNU_Comment): an adjective and a noun ("Ancient Knight"), or a quoted phrase with the star.
//
// Where these go in the record's block (the layout main+0x4e73a4 builds; the avatar at +0x48, see sim_online.c):
// avatar +0x4a level, +0x4b class, +0x50.. twelve gear slots of 0x34 bytes (0 ranged weapon, 1 melee weapon, 2..6
// ground armor body, head, arm, arm, legs, 7..11 fashion in the same order; a slot starts with the item's row id and
// has 0xff in +0x0e..+0x19, its empty augment slots), +0x2c0 class rank, +0x2c4.. eight arts (u16). Block +0x354 the
// profile line: the first part's text id, then the second part's.
#include "bdat_merge.h"
#include "cfg.h"
#include "host.h"
#include "platform/platform.h"
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define H_CLASS 0x7CFF813Bu     // CHR_ClassInfo
#define H_WPN 0x6820913Cu       // WPN_PcList
#define H_AMR 0x69A6C37Fu       // AMR_PcList
#define H_ARTS 0xED8A5CFCu      // BTL_ArtsList
#define H_CMT 0x8C277AC5u       // MNU_Comment
#define H_CMT_TEXT 0x3F4D828Bu  // MNU_Comment's text (common_ms)
#define H_ARTS_TEXT 0x7AF5D23Du // BTL_ArtsList's names (common_ms)
#define H_WPN_TEXT 0x1D7D9D73u  // WPN_PcList's names (common_ms)
#define H_AMR_TEXT 0xF6C72A5Bu  // AMR_PcList's names (common_ms)
#define STAR "\xe2\x98\x85"   // the star second part (U+2605, in UTF-8)

enum { N_CLASSES = 16, N_WTYPES = 12, N_ATYPES = 5, MAX_W = 400, MAX_A = 1200, MAX_ARTS = 24, MAX_CMT = 200 };

typedef struct { uint8_t near, far, promo[3]; } Class;
typedef struct { uint16_t id, name, model[2]; uint8_t lv, casual, sexes; } Item;   // model: EquPc01/02   // casual: clothes, fashion only;
                                                                         // sexes: 1 male, 2 female (has a model)

static Class classes[N_CLASSES + 1];   // row ids 1..16 (the rest are story characters' classes)
static Item weapons[N_WTYPES + 1][MAX_W];
static int nweapons[N_WTYPES + 1];
static Item armor[N_ATYPES + 1][MAX_A];
static int narmor[N_ATYPES + 1];
static uint16_t arts[N_WTYPES + 1][MAX_ARTS], arts_name[N_WTYPES + 1][MAX_ARTS];
static int narts[N_WTYPES + 1];
static uint16_t adjectives[MAX_CMT], nouns[MAX_CMT], quotes[MAX_CMT], star;
static int nadj, nnoun, nquote;
static int ready, cmt_ready, tried;

// Skills and soul voices (area note skills-and-soul-voices.md). A skill is a BTL_SkillClass row, learned in the class
// its OpenClass names at the class rank its CHR_ClassNNGrowth table lists (LearnSkill01/02 by rank); a skill learned in
// any class can be worn in any class. A soul voice set is one line for each of the twelve fixed triggers plus up to four
// extra triggers (BTL_SoulTrigger rows 13-28), each line one of its trigger's three (Voice1-3, BTL_SoulData rows), and
// each line's SoulCode is what the Status screen's soul voice chart counts.
#define H_SKILL 0x43BB08BCu   // BTL_SkillClass
#define H_STRIG 0xB559F2E5u   // BTL_SoulTrigger
#define H_SDATA 0x4B307A3Du   // BTL_SoulData
enum { MAX_SKILL = 128, N_TRIG = 28, N_FIXED = 12, N_SDATA = 84, SKELL_TRIG = 26 };
static const uint32_t growth_hash[N_CLASSES + 1] = {0, 0xB1E721A5u, 0xC1ADF918u, 0x2FCDA69Bu, 0x0742C248u, 0x6FCD38E3u,
                                                    0xD6683A65u, 0x5461F0FEu, 0xA0ADD41Bu, 0x3F3B6FC8u, 0x37EEFB10u,
                                                    0xE4F568F8u, 0x3ADC5462u, 0x62C411DAu, 0x1FBF7751u, 0x8CDB9F25u,
                                                    0xC751154Fu};
static uint8_t skill_class[MAX_SKILL + 1], skill_rank[MAX_SKILL + 1];   // 0: not a skill a BLADE can have
static uint8_t class_slots[N_CLASSES + 1];                              // CHR_ClassInfo Slot
static uint8_t trig_line[N_TRIG + 1][3], line_code[N_SDATA + 1];
static int skills_ready, souls_ready;
// Arts (BTL_ArtsList rows): the class that teaches each and at which rank (CHR_ClassNNGrowth LearnArts01/02), or
// classless (BTL_PcArtsInfo OpenClass 0 at LearnClassLv 1: learned with the weapon, taken here as once a class that
// uses that weapon is mastered, rank 10), its weapon type and its kind (SoulCode: 1 melee damage, 2 ranged damage,
// 3 debuff, 5 buff, 6 aura). Only arts in the arts[][] lists (named, ArtsNo set) are ever handed out.
#define H_ARTS_INFO 0x579E882Du   // BTL_PcArtsInfo
enum { MAX_ART = 200 };
static uint8_t art_class[MAX_ART + 1], art_rank[MAX_ART + 1], art_free[MAX_ART + 1], art_code[MAX_ART + 1];
static int arts_ready;

static uint64_t mix(uint64_t x) {   // splitmix64
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull, x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}
static double unit(uint64_t x) { return (double)(mix(x) >> 11) / 9007199254740992.0; }
static unsigned pick(uint64_t x, unsigned n) { return n ? (unsigned)(mix(x) % n) : 0; }
static unsigned between(uint64_t x, unsigned lo, unsigned hi) { return hi > lo ? lo + pick(x, hi - lo + 1) : lo; }

// The comment table and its text are not in the game's table list, so they are read from the game's own files (as
// sim_text.c reads the text file): MNU_Comment's columns are ID, type, textId, ...; its text table's rows are a label,
// a style and the text. type 1 rows are first parts (adjectives, or quoted phrases: their text starts with a quote
// mark), type 2 second parts (nouns, and the star that goes after a phrase).
static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static int type_size(uint8_t t) {
    static const uint8_t size[14] = {0, 1, 2, 4, 1, 2, 4, 4, 4, 4, 1, 4, 1, 2};
    return t < 14 ? size[t] : 0;
}
static const uint8_t *find_table(const uint8_t *b, size_t n, uint32_t hash, size_t *len) {
    if (n < 16 || memcmp(b, "BDAT", 4)) return NULL;
    uint32_t count = rd32(b + 8);
    for (uint32_t i = 0; i < count && 16 + 4ull * (i + 1) <= n; i++) {
        uint32_t start = rd32(b + 16 + 4 * i), end = i + 1 < count ? rd32(b + 20 + 4 * i) : (uint32_t)n;
        if (start + 48 > end || end > n || memcmp(b + start, "BDAT", 4)) continue;
        const uint8_t *t = b + start;
        uint32_t so = rd32(t + 40);
        if (so + 5 <= end - start && rd32(t + so + 1) == hash) return *len = end - start, t;
    }
    return NULL;
}
// Column col of row index r (from 0): a number, or for a text column the offset of its text in the string table.
static int cell_raw(const uint8_t *t, size_t len, unsigned r, unsigned col, uint32_t *v, uint8_t *type) {
    uint32_t cc = rd32(t + 8), rc = rd32(t + 12), co = rd32(t + 24), ro = rd32(t + 32), rl = rd32(t + 36);
    if (col >= cc || r >= rc || co + 3ull * cc > len || ro + (uint64_t)rl * rc > len) return 0;
    unsigned off = 0;
    for (unsigned k = 0; k < col; k++) off += (unsigned)type_size(t[co + 3 * k]);
    *type = t[co + 3 * col];
    const uint8_t *p = t + ro + (size_t)r * rl + off;
    int sz = type_size(*type);
    if (!sz || off + (unsigned)sz > rl) return 0;
    *v = sz == 1 ? p[0] : sz == 2 ? (uint32_t)(p[0] | p[1] << 8) : rd32(p);
    return 1;
}

// Row id of a text table (as in the game's files) -> its text, or NULL.
static const char *text_of(const uint8_t *tt, size_t lt, uint32_t id) {
    uint32_t tbase = rd32(tt + 16), so = rd32(tt + 40), sl = rd32(tt + 44), tcols = rd32(tt + 8), text = 0;
    uint8_t ty;
    if (id < tbase) return NULL;
    for (unsigned col = 0; col < tcols; col++)
        if (cell_raw(tt, lt, id - tbase, col, &text, &ty) && ty == 7 && text < sl) return (const char *)(tt + so + text);
    return NULL;
}

// The story cast's own gear goes by their names ("<name>'s ..."): never handed out (a whole-word match, so "Al's"
// doesn't catch other words ending in "al").
static const char *const cast[] = {"Elma", "Lin", "Lao", "Doug", "Irina", "Gwin", "Lye", "Mia", "Phog", "Celica",
                                   "Nagi", "Alexa", "Hope", "Frye", "Yelv", "Boze", "Marnie", "Tatsu", "Vandham",
                                   "Murderess", "Al", "Ga Jiarg", "Ga Buidhe", "Ga Bewhe", "Dagahn", "Ryyz", "Luxaar",
                                   "Goetia"};

static int cast_gear(const char *s) {
    for (size_t j = 0; j < sizeof cast / sizeof *cast; j++) {
        char own[32];
        int n = snprintf(own, sizeof own, "%s's", cast[j]);
        for (const char *q = strstr(s, own); q; q = strstr(q + 1, own))
            if ((q == s || q[-1] == ' ') && n > 0) return 1;
    }
    return 0;
}

static int keep_named(Item *list, int *n, const uint8_t *tt, size_t lt) {
    int gone = 0;
    for (int k = 0; k < *n;) {
        const char *s = text_of(tt, lt, list[k].name);
        if (s && *s && !cast_gear(s)) {
            k++;
            continue;
        }
        list[k] = list[--*n], gone++;
    }
    return gone;
}

static void read_comments(void) {
    const char *mount = sim_text_mount();
    char why[200] = "";
    size_t nc = 0, nm = 0;
    uint8_t *cb = mount ? bdat_game_copy(mount, "bdat/common.bdat", &nc, why, sizeof why) : NULL;
    uint8_t *mb = mount ? bdat_game_copy(mount, "bdat/us/common_ms.bdat", &nm, why, sizeof why) : NULL;
    size_t lc = 0, lt = 0;
    const uint8_t *tc = cb ? find_table(cb, nc, H_CMT, &lc) : NULL, *tt = mb ? find_table(mb, nm, H_CMT_TEXT, &lt) : NULL;
    if (tc && tt) {
        uint32_t rc = rd32(tc + 12);
        for (unsigned r = 0; r < rc; r++) {
            uint32_t type = 0, id = 0;
            uint8_t ty;
            if (!cell_raw(tc, lc, r, 1, &type, &ty) || !cell_raw(tc, lc, r, 2, &id, &ty)) continue;
            const char *s = text_of(tt, lt, id);
            if (!s || !*s) continue;
            if (type == 1 && s[0] == '"') {
                if (nquote < MAX_CMT) quotes[nquote++] = (uint16_t)id;
            } else if (type == 1 && nadj < MAX_CMT) adjectives[nadj++] = (uint16_t)id;
            else if (type == 2 && !strcmp(s, STAR)) star = (uint16_t)id;
            else if (type == 2 && nnoun < MAX_CMT) nouns[nnoun++] = (uint16_t)id;
        }
    }
    // arts the game never names (left-over rows) are not handed out
    size_t la = 0;
    const uint8_t *ta = mb ? find_table(mb, nm, H_ARTS_TEXT, &la) : NULL;
    int dropped = 0;
    for (int t = 1; ta && t <= N_WTYPES; t++)
        for (int k = 0; k < narts[t];) {
            const char *s = text_of(ta, la, arts_name[t][k]);
            if (s && *s) {
                k++;
                continue;
            }
            arts[t][k] = arts[t][narts[t] - 1], arts_name[t][k] = arts_name[t][narts[t] - 1], narts[t]--, dropped++;
        }
    if (ta) rt_log("sim build: %d unnamed arts left out", dropped);
    // weapons and armor the game never names, or named after the story's cast (their own gear), are not handed out
    size_t lw = 0, lm = 0;
    const uint8_t *tw = mb ? find_table(mb, nm, H_WPN_TEXT, &lw) : NULL, *tm = mb ? find_table(mb, nm, H_AMR_TEXT, &lm) : NULL;
    int gone_w = 0, gone_a = 0;
    for (int t = 1; tw && t <= N_WTYPES; t++) gone_w += keep_named(weapons[t], &nweapons[t], tw, lw);
    for (int t = 1; tm && t <= N_ATYPES; t++) gone_a += keep_named(armor[t], &narmor[t], tm, lm);
    if (tw || tm) rt_log("sim build: %d weapons and %d armor pieces left out (no name, or the cast's own)", gone_w, gone_a);
    free(cb), free(mb);
    cmt_ready = nadj && nnoun && nquote && star;
    rt_log("sim build: profile comments: %d adjectives, %d nouns, %d phrases, star %u%s%s", nadj, nnoun, nquote, star,
           cmt_ready ? "" : " (not all found: profile lines stay as they are) ", cmt_ready ? "" : why);
}

// The skills each class teaches by rank, and the soul voice lines each trigger offers. Only rows the tables confirm
// are ever handed out (a value outside them can crash the Status screen): a skill row needs a player class as its
// OpenClass and a rank from that class's growth table; a trigger needs three lines whose SoulCode is set.
static void read_skills_and_souls(Cpu *c) {
    unsigned ts = sim_table_number(H_SKILL), tt = sim_table_number(H_STRIG), td = sim_table_number(H_SDATA);
    int nskill = 0, from_growth = 0;
    for (unsigned r = 1; ts != ~0u && r <= MAX_SKILL; r++) {
        unsigned k = sim_table_cell(c, ts, "OpenClass", r);
        if (k >= 2 && k <= N_CLASSES && sim_table_cell(c, ts, "Name", r)) skill_class[r] = (uint8_t)k;
    }
    unsigned tcl = sim_table_number(H_CLASS);
    for (unsigned k = 1; k <= N_CLASSES; k++) {
        class_slots[k] = (uint8_t)sim_table_cell(c, tcl, "Slot", k);
        unsigned tg = sim_table_number(growth_hash[k]);
        for (unsigned rank = 1; tg != ~0u && rank <= 10; rank++)
            for (int j = 0; j < 2; j++) {
                unsigned r = sim_table_cell(c, tg, j ? "LearnSkill02" : "LearnSkill01", rank);
                if (r && r <= MAX_SKILL && skill_class[r] == k && !skill_rank[r]) skill_rank[r] = (uint8_t)rank, from_growth++;
            }
    }
    // the arts each class teaches by rank, and the classless ones
    unsigned tar = sim_table_number(H_ARTS), tinfo = sim_table_number(H_ARTS_INFO);
    int ntaught = 0, nfree = 0;
    for (unsigned k = 1; tar != ~0u && k <= N_CLASSES; k++) {
        unsigned tg = sim_table_number(growth_hash[k]);
        for (unsigned rank = 1; tg != ~0u && rank <= 10; rank++)
            for (int j = 0; j < 2; j++) {
                unsigned r = sim_table_cell(c, tg, j ? "LearnArts02" : "LearnArts01", rank);
                if (r && r <= MAX_ART && !art_class[r]) art_class[r] = (uint8_t)k, art_rank[r] = (uint8_t)rank, ntaught++;
            }
    }
    for (unsigned r = 1; tar != ~0u && r <= MAX_ART; r++) {
        art_code[r] = (uint8_t)sim_table_cell(c, tar, "SoulCode", r);
        if (tinfo != ~0u && !art_class[r] && sim_table_cell(c, tinfo, "OpenClass", r) == 0 &&
            sim_table_cell(c, tinfo, "LearnClassLv", r) == 1 && sim_table_cell(c, tar, "ArtsNo", r))
            art_free[r] = 1, nfree++;
    }
    arts_ready = ntaught >= 90;
    rt_log("sim build: %d arts taught by classes, %d learned with the weapon", ntaught, nfree);
    // without a growth table, a class's skills come in their LearnClassLv order spread over ranks 2..10
    for (unsigned r = 1; r <= MAX_SKILL; r++)
        if (skill_class[r] && !skill_rank[r]) {
            unsigned n = sim_table_cell(c, ts, "LearnClassLv", r);
            skill_rank[r] = (uint8_t)(n < 1 ? 10 : n > 8 ? 10 : 1 + n);
        }
    for (unsigned r = 1; r <= MAX_SKILL; r++) nskill += skill_rank[r] != 0;
    skills_ready = nskill >= 60;
    int ntrig = 0;
    for (unsigned t = 1; tt != ~0u && td != ~0u && t <= N_TRIG; t++) {
        int ok = 1;
        for (int j = 0; j < 3; j++) {
            unsigned v = sim_table_cell(c, tt, j == 0 ? "Voice1" : j == 1 ? "Voice2" : "Voice3", t);
            unsigned code = v >= 1 && v <= N_SDATA ? sim_table_cell(c, td, "SoulCode", v) : 0;
            ok &= code >= 1 && code <= 7;
            trig_line[t][j] = ok ? (uint8_t)v : 0;
            if (ok) line_code[v] = (uint8_t)code;
        }
        if (!ok) memset(trig_line[t], 0, 3);
        ntrig += ok;
    }
    souls_ready = ntrig == N_TRIG;
    rt_log("sim build: %d skills (%d ranks from the growth tables), slots %u..%u; %d soul voice triggers%s", nskill,
           from_growth, class_slots[2], class_slots[16], ntrig,
           skills_ready && souls_ready ? "" : " (incomplete: squad members keep empty skills or the player's soul voices)");
}

void sim_build_init(Cpu *c) {
    if (tried || !rt_world_loaded()) return;
    tried = 1;
    uint64_t t0 = plat_now_ms();
    unsigned tcl = sim_table_number(H_CLASS), tw = sim_table_number(H_WPN), ta = sim_table_number(H_AMR),
             tar = sim_table_number(H_ARTS);
    if (tcl == ~0u || tw == ~0u || ta == ~0u || tar == ~0u) {
        rt_log("sim build: tables not found (%u %u %u %u); the Player List stays the game's", tcl, tw, ta,
               tar);
        return;
    }
    for (unsigned r = 1; r <= N_CLASSES; r++) {
        Class *k = &classes[r];
        k->near = (uint8_t)sim_table_cell(c, tcl, "NearWeapon", r);
        k->far = (uint8_t)sim_table_cell(c, tcl, "FarWeapon", r);
        k->promo[0] = (uint8_t)sim_table_cell(c, tcl, "promotion_A", r);
        k->promo[1] = (uint8_t)sim_table_cell(c, tcl, "promotion_B", r);
        k->promo[2] = (uint8_t)sim_table_cell(c, tcl, "promotion_C", r);
    }
    for (unsigned r = 1; r <= 4000; r++) {   // the weapons: a name, a type, a level
        unsigned type = sim_table_cell(c, tw, "TypeWpn", r);
        if (!type) {
            if (r > 3300) break;
            continue;
        }
        unsigned name = type > N_WTYPES || nweapons[type] >= MAX_W ? 0 : sim_table_cell(c, tw, "Name", r);
        if (!name) continue;
        Item *it = &weapons[type][nweapons[type]++];
        it->id = (uint16_t)r, it->lv = (uint8_t)sim_table_cell(c, tw, "EquLv", r);
        it->name = (uint16_t)name, it->casual = 0;
        it->sexes = 3;
    }
    for (unsigned r = 1; r <= 4000; r++) {
        unsigned type = sim_table_cell(c, ta, "TypeAmr", r);
        if (!type) {
            if (r > 3740) break;
            continue;
        }
        unsigned name = type > N_ATYPES || narmor[type] >= MAX_A ? 0 : sim_table_cell(c, ta, "Name", r);
        if (!name) continue;
        Item *it = &armor[type][narmor[type]++];
        it->id = (uint16_t)r, it->lv = (uint8_t)sim_table_cell(c, ta, "EquLv", r);
        it->name = (uint16_t)name;
        it->casual = sim_table_cell(c, ta, "ArmLv", r) == 6;   // the clothes class (tank tops, glasses, ...)
        // the male and female models (0: none, e.g. the bunny outfit is made for female bodies only)
        it->model[0] = (uint16_t)sim_table_cell(c, ta, "EquPc01", r), it->model[1] = (uint16_t)sim_table_cell(c, ta, "EquPc02", r);
        it->sexes = (uint8_t)((it->model[0] ? 1 : 0) | (it->model[1] ? 2 : 0));
    }
    for (unsigned r = 1; r <= 200; r++) {
        unsigned type = sim_table_cell(c, tar, "WpnType", r), no = sim_table_cell(c, tar, "ArtsNo", r);
        if (type >= 1 && type <= N_WTYPES && no && narts[type] < MAX_ARTS) {
            arts_name[type][narts[type]] = (uint16_t)sim_table_cell(c, tar, "Name", r);
            arts[type][narts[type]++] = (uint16_t)(256 + r);
        }
    }
    read_skills_and_souls(c);
    int full = 0;   // a list at its cap: the table has more rows than we keep (the rest are left out)
    for (int t = 1; t <= N_WTYPES; t++) full |= nweapons[t] >= MAX_W || narts[t] >= MAX_ARTS;
    for (int t = 1; t <= N_ATYPES; t++) full |= narmor[t] >= MAX_A;
    if (full) rt_log("sim build: a weapon, armor or arts list is full (%d, %d, %d a type); later rows are left out",
                     MAX_W, MAX_A, MAX_ARTS);
    read_comments();   // first: its filters drop unnamed and cast-only rows, and every list must still have some
    int ok = classes[1].promo[0] && classes[1].promo[1] && classes[1].promo[2];
    for (int t = 1; t <= N_WTYPES && ok; t++) ok = nweapons[t] > 0 && narts[t] > 0;
    for (int t = 1; t <= N_ATYPES && ok; t++) ok = narmor[t] > 0;
    // every class id and weapon type the tables give is one we can index (a table mod could say anything; a class
    // the Status screen doesn't know can crash it)
    for (int k = 1; k <= N_CLASSES && ok; k++) {
        ok = classes[k].near >= 1 && classes[k].near <= N_WTYPES && classes[k].far >= 1 && classes[k].far <= N_WTYPES;
        for (int j = 0; j < 3 && ok; j++) ok = classes[k].promo[j] <= N_CLASSES;
    }
    ready = ok;
    rt_log("sim build: %s (classes; weapons %d..%d a type; armor %d %d %d %d %d; arts %d a type and more; %llu ms)",
           ok ? "the class, gear and arts tables read" : "the tables look wrong; the Player List stays the game's",
           nweapons[1], nweapons[12], narmor[1], narmor[2], narmor[3], narmor[4], narmor[5], narts[1],
           (unsigned long long)(plat_now_ms() - t0));
}

static unsigned make_level(uint64_t key) {
    double u = unit(key);
    if (u < 0.08) return between(key + 1, 5, 12);
    if (u < 0.80) return unit(key + 2) < 0.5 ? between(key + 3, 13, 60) : 13 + (unsigned)((unit(key + 3) + unit(key + 4)) / 2 * 47);
    double v = unit(key + 5);
    return 61 + (unsigned)(v * v * 38.99);   // thinning towards 99
}

// Leveling: squad mates play when you don't, so a BLADE's level grows with the days since the
// roster was made, from the level above toward a ceiling of its own: casual players level off at 30-50 (40%), steady
// ones at 50-75 (35%), dedicated ones at 75-99 (25%); one already past its ceiling stays where it is. The climb slows
// as it nears the ceiling: about two thirds of the way after its own pace of 40-160 days. Class, rank, gear and arts
// all come from the level, so they follow.
// Latecomers: a real server always has newcomers, so about 15% of the pool are not on Mira yet when the roster is
// made; each arrives on a day of its own within two years (never online before it), starts at level 1-6 and levels
// from then on. Most newcomers (latecomers and the 8% who start at 5-12) barely play, so about 5% of the pool stays at
// 12 or under; over a year the pool settles at about half past level 60.
static double arrival(uint64_t key) { return unit(key + 73) < 0.15 ? unit(key + 74) * 730 : 0; }

static unsigned level_now(uint64_t key) {
    double late = arrival(key), days = sim_roster_days() - late;
    unsigned start = late > 0 ? between(key + 75, 1, 6) : make_level(key);
    if (days <= 0) return start;
    double u = unit(key + 70), pace;
    unsigned top;
    if (start <= 12 && unit(key + 76) < 0.6) {   // most newcomers barely play: low levels stay on Mira (about 5%)
        top = between(key + 71, 14, 30), pace = 200 + unit(key + 72) * 600;
    } else {
        top = u < 0.40 ? between(key + 71, 30, 50) : u < 0.75 ? between(key + 71, 50, 75) : between(key + 71, 75, 99);
        pace = 40 + unit(key + 72) * 120;
    }
    if (top <= start) return start;
    double lv = start + (top - start) * (1 - exp(-days / pace));
    return lv > 99 ? 99 : (unsigned)lv;
}

// What a BLADE's name follows (sim_roster.c make_name): the level it is headed for (its ceiling, or its start if that
// is higher: how dedicated a player it is) and whether its profile line is a quoted phrase (sim_build_put). From the
// build key alone, so a name never changes as the days go by.
void sim_build_name_traits(int id, unsigned *lv, int *quote) {
    uint64_t key;
    int hint;
    sim_roster_look_key(id, &key, &hint);
    key ^= 0xB1D5EEDull;
    double late = arrival(key);
    unsigned start = late > 0 ? between(key + 75, 1, 6) : make_level(key), top;
    double u = unit(key + 70);
    if (start <= 12 && unit(key + 76) < 0.6) top = between(key + 71, 14, 30);
    else top = u < 0.40 ? between(key + 71, 30, 50) : u < 0.75 ? between(key + 71, 50, 75) : between(key + 71, 75, 99);
    *lv = top > start ? top : start;
    *quote = unit(key + 60) < 0.35;
}

// The best level of a weapon or armor piece of this list one can wear at level lv, then one at most ten below it;
// casual clothes only when fashion is asked for (then any level up to lv); only pieces with a model for the wearer's
// body (sex: 1 male, 2 female; a piece without one doesn't show at all).
static const Item *an_item(const Item *list, int n, unsigned lv, uint64_t x, int fashion, int sex) {
#define FITS(it) ((fashion || !(it).casual) && ((it).sexes & sex))
    unsigned top = 0;
    for (int k = 0; k < n; k++)
        if (FITS(list[k]) && list[k].lv <= lv && list[k].lv > top) top = list[k].lv;
    unsigned lo = fashion ? 0 : top > 10 ? top - 10 : 0, m = 0;
    for (int k = 0; k < n; k++) m += FITS(list[k]) && list[k].lv <= top && list[k].lv >= lo;
    unsigned want = pick(x, m);
    for (int k = 0; k < n; k++)
        if (FITS(list[k]) && list[k].lv <= top && list[k].lv >= lo && want-- == 0) return &list[k];
    return NULL;
#undef FITS
}

// The piece of the body's own set: a set is five rows in a row in the armor table, head, body, right arm, left arm,
// legs (e.g. a head at 1945, its body at 1946, the arms at 1947 and 1948, the legs at 1949), so the piece of type t
// sits at the body's row plus -1, 0, 1, 2, 3. NULL when that row is not of that type or has no model for this body.
static const Item *same_set(int type, const Item *body, int sex) {
    static const int off[6] = {0, -1, 0, 1, 2, 3};
    unsigned want = (unsigned)body->id + (unsigned)off[type];
    for (int k = 0; k < narmor[type]; k++)
        if (armor[type][k].id == want) return (armor[type][k].sexes & sex) ? &armor[type][k] : NULL;
    return NULL;
}

static void put_slot(uint8_t *avatar, int slot, uint16_t id) {
    uint8_t *s = avatar + 0x50 + 0x34 * slot;
    memset(s, 0, 0x34);
    s[0] = (uint8_t)id, s[1] = (uint8_t)(id >> 8);
    if (id) memset(s + 0x0e, 0xff, 12);   // empty augment slots
}

// A head piece that barely shows, for the fashion head slot (a fashion piece replaces the armor's helmet on screen and
// none can be hidden): mostly the plain starter headset (an earpiece), else glasses, a small bandage or, for some
// female players, a hair flower. AMR_PcList rows; only rows in the armor list with a model for this body; 0 if none.
static uint16_t minimal_head(int sex, uint64_t x) {
    static const struct { uint16_t row; uint8_t weight, sexes; } heads[] = {
        {5, 55, 3},      // Prototype Headset
        {2989, 8, 3},    // Glasses
        {3023, 6, 3},    // Halfrim Glasses
        {3037, 5, 3},    // Round Glasses
        {3030, 5, 3},    // Browline Glasses
        {3010, 4, 3},    // Sport Glasses
        {2996, 4, 3},    // Sunglasses
        {3094, 5, 3},    // Adhesive Bandage
        {3432, 8, 2},    // Youthful Hibiscus
    };
    unsigned sum = 0;
    for (size_t i = 0; i < sizeof heads / sizeof *heads; i++) sum += (heads[i].sexes & sex) ? heads[i].weight : 0;
    unsigned want = pick(x, sum);
    for (size_t i = 0; i < sizeof heads / sizeof *heads; i++) {
        if (!(heads[i].sexes & sex)) continue;
        if (want >= heads[i].weight) {
            want -= heads[i].weight;
            continue;
        }
        for (int k = 0; k < narmor[1]; k++)
            if (armor[1][k].id == heads[i].row && (armor[1][k].sexes & sex)) return heads[i].row;
        break;
    }
    for (int k = 0; k < narmor[1]; k++)   // the headset, if the pick is not in the list
        if (armor[1][k].id == 5 && (armor[1][k].sexes & sex)) return 5;
    return 0;
}

// Ground armor (first_slot 2) or fashion (7): the body's whole set (same_set) where it has every piece, else pieces
// one by one. Fashion may leave a slot empty (shows the ground piece there) and may be casual clothes.
static void put_armor(uint8_t *avatar, int first_slot, unsigned lv, int as_set, uint64_t x) {
    static const int slot_type[5] = {2, 1, 3, 4, 5};   // body, head, arm, arm, legs
    int fashion = first_slot == 7, sex = avatar[0x30] == 2 ? 2 : 1;   // the look is put first (sim_online.c fill_record)
    const Item *body = an_item(armor[2], narmor[2], lv, x, fashion, sex);
    for (int k = 0; k < 5; k++) {
        int type = slot_type[k];
        const Item *it = type == 2 ? body : as_set && body ? same_set(type, body, sex) : NULL;
        if (!it && fashion && unit(x + 9 + (uint64_t)k) < 0.4) it = NULL;   // left as the ground piece
        else if (!it) it = an_item(armor[type], narmor[type], lv, x + 1 + (uint64_t)k, fashion, sex);
        put_slot(avatar, first_slot + k, it ? it->id : 0);
    }
}

static void put_arts(uint8_t *avatar, int near, int far, uint64_t x) {
    uint16_t chosen[8] = {0};
    int n = 0;
    for (int side = 0; side < 2; side++) {
        int type = side ? far : near, want = 3 + (unit(x + 7 * (uint64_t)side) < 0.5);
        for (int tries = 0; want && tries < 40 && n < 8; tries++) {
            uint16_t a = arts[type][pick(x + 100 + 13 * (uint64_t)side + (uint64_t)tries, (unsigned)narts[type])];
            int dup = 0;
            for (int k = 0; k < n; k++) dup |= chosen[k] == a;
            if (!dup) chosen[n++] = a, want--;
        }
    }
    for (int k = 0; k < 8; k++) avatar[0x2c4 + 2 * k] = (uint8_t)chosen[k], avatar[0x2c5 + 2 * k] = (uint8_t)(chosen[k] >> 8);
}

// A BLADE's level (the same one sim_build_put gives its record).
int sim_build_ready(void) { return ready; }

int sim_build_level(int id) {
    uint64_t key;
    int hint;
    sim_roster_look_key(id, &key, &hint);
    return (int)level_now(key ^ 0xB1D5EEDull);
}

// 1 once a BLADE is on Mira (latecomers arrive on a day of their own, see arrival).
int sim_build_arrived(int id) {
    uint64_t key;
    int hint;
    sim_roster_look_key(id, &key, &hint);
    return sim_roster_days() >= arrival(key ^ 0xB1D5EEDull);
}

// How far a BLADE has trained its arts and skills (BP spent): 0 at level 8 or under, 1 at about level 63; those on
// Mira longer get a little more. Each art or skill then lands near 1 + 4 * that, spread a level or so either way, so
// veterans show MAX on most and rookies level 1 or 2.
static double mastery(unsigned lv, double days_on_mira) {
    double m = ((double)lv - 8) / 55;
    m += days_on_mira > 0 ? (days_on_mira > 600 ? 0.12 : days_on_mira / 5000) : 0;
    return m < 0 ? 0 : m;
}
static uint8_t trained_level(double m, uint64_t x) {
    double v = m * 4 + (unit(x) - 0.5) * 1.8;
    return (uint8_t)(v < 0.5 ? 1 : v >= 3.5 ? 5 : 1 + (int)(v + 0.5));
}

// The classes a BLADE has ranked, with the rank reached in each (a class at rank 10 is mastered).
typedef struct { uint8_t cls, rank; } Ranked;

// The parent class of k (the one whose promotions list it), 0 for Drifter.
static int parent_class(int k) {
    for (int p = 1; p <= N_CLASSES; p++)
        for (int j = 0; j < 3; j++)
            if (classes[p].promo[j] == k) return p;
    return 0;
}

// Ranked class k at rank (1..10; less than 1: not reached), and the classes that led to it, mastered.
static void add_line(Ranked *rk, int *n, int k, int rank) {
    for (; k >= 1 && k <= N_CLASSES && rank >= 1; k = parent_class(k), rank = 10) {
        int i = 0;
        while (i < *n && rk[i].cls != k) i++;
        if (i == *n && *n < 16) rk[(*n)++] = (Ranked){(uint8_t)k, 0};
        if (i < *n && rk[i].rank < rank) rk[i].rank = (uint8_t)(rank > 10 ? 10 : rank);
    }
}

// Skill slots a class opens (CHR_ClassInfo Slot, 1..5; see the area note for how the Status screen shows them).
static int slots_of(int cls) {
    int n = cls >= 1 && cls <= N_CLASSES ? class_slots[cls] : 0;
    return n < 1 ? 1 : n > 5 ? 5 : n;
}

// What each skill is good for (BTL_SkillClass row -> the soul voice styles it suits, bit 1 << style: 1 clutch, 2
// support, 3 debuffs, 4 buffs, 5 auras, 6 melee, 7 ranged; bit 0 useful to anyone). Our own reading of the skills.
#define T_C (1 << 1)
#define T_S (1 << 2)
#define T_D (1 << 3)
#define T_B (1 << 4)
#define T_A (1 << 5)
#define T_M (1 << 6)
#define T_R (1 << 7)
#define T_G 1
static const uint8_t skill_tags[95] = {
    0,
    T_S | T_G, T_C | T_S, T_R, T_M, T_M, T_M | T_R,                       // 1-6 Striker
    T_R, T_R, T_R, T_R | T_D, T_R, T_R | T_M, T_M, T_A,                   // 7-14 Commando
    T_B, T_R, T_S, T_B | T_S, T_S, T_A | T_B,                             // 15-20 Enforcer
    T_M, T_M, T_M, T_A | T_S, T_S, T_M, T_M | T_R, T_M | T_C,             // 21-28 Samurai Gunner
    T_S, T_D, T_S, T_S, T_D, T_S | T_C, T_D, T_S,                         // 29-36 Shield Trooper
    T_M, T_M | T_C, T_R, T_C | T_S, T_B, T_M | T_C,                       // 37-42 Winged Viper
    T_R, T_S, T_R, T_D, T_G, T_G,                                         // 43-48 Partisan Eagle
    T_D, T_S, T_S, T_D, T_S, T_D, T_D, T_D | T_M,                         // 49-56 Psycorruptor
    T_R | T_A, T_M, T_A | T_M, T_A, T_B, T_M,                             // 57-62 Blast Fencer
    T_M, T_S, T_S, T_M,                                                   // 63-66 Duelist
    T_R, T_R, T_S | T_M, T_S,                                             // 67-70 Bastion Warrior
    T_R | T_C, T_C, T_C, T_C, T_C | T_M, T_C,                             // 71-76 Full Metal Jaguar
    T_R, T_S, T_R, T_R | T_D, T_S, T_B,                                   // 77-82 Astral Crusader
    T_S, T_D | T_R, T_S, T_D, T_S, T_D, T_B, T_B | T_A,                   // 83-90 Mastermind
    T_S, T_A | T_B, T_M | T_A, T_A,                                       // 91-94 Galactic Knight
};

// How seriously a BLADE plays (the ceiling its leveling aims for, level_now): 0 casual, 1 steady, 2 dedicated. Builds
// get tighter with it.
static int play_tier(uint64_t key) {
    double u = unit(key + 70);
    return u < 0.40 ? 0 : u < 0.75 ? 1 : 2;
}

// Where a player puts their points (selective, not even): n arts or skills, each from level 1, get
// about mastery * 4 * n upgrade steps in all (a dedicated player 90% of that, steady 75%, casual 60%), spent in order of
// what they value: top[i] marks those (their theme, their favorites); the valued ones are maxed first, in an order of
// their own, then the rest. Out: lv[0..n-1], 1..5.
static void invest(uint8_t *lv, const uint8_t *top, int n, double m, int tier, uint64_t x) {
    static const double share[3] = {0.60, 0.75, 0.90};
    int steps = (int)(m * 4 * n * share[tier < 0 ? 0 : tier > 2 ? 2 : tier] + 0.5), order[8], no = 0;
    if (steps > 4 * n) steps = 4 * n;
    for (int pass = 1; pass >= 0; pass--) {   // the valued ones first, then the rest, each group in its own order
        int first = no;
        for (int k = 0; k < n && k < 8; k++)
            if ((top[k] != 0) == pass) order[no++] = k;
        for (int i = no - 1; i > first; i--) {
            int j = first + (int)pick(x + 1000 + (uint64_t)i, (unsigned)(i - first + 1)), t = order[i];
            order[i] = order[j], order[j] = t;
        }
    }
    for (int i = 0; i < no; i++) {
        int add = steps > 4 ? 4 : steps;
        lv[order[i]] = (uint8_t)(1 + add), steps -= add;
    }
}

// Up to n skills from what the ranked classes taught, favoring the current class's own and then its line's; each at a
// trained level. A skill row only ever comes from skill_rank (read from the game's tables).
static void put_skills(uint8_t *avatar, const Ranked *rk, int nrk, int cur, int n, double m, int style, int tier,
                       uint64_t x) {
    uint8_t have[MAX_SKILL + 1] = {0}, weight[MAX_SKILL + 1] = {0};
    int total = 0;
    for (int i = 0; i < nrk; i++)
        for (unsigned r = 1; r <= MAX_SKILL; r++)
            if (skill_class[r] == rk[i].cls && skill_rank[r] && skill_rank[r] <= rk[i].rank && !have[r]) {
                have[r] = 1, total++;
                weight[r] = rk[i].cls == cur ? 4 : i < 4 ? 2 : 1;   // the first four: the current class's own line
                if (style >= 1 && style <= 7 && (skill_tags[r <= 94 ? r : 0] & (1 << style)))   // the build's theme
                    weight[r] = (uint8_t)(weight[r] + (tier == 2 ? 12 : tier == 1 ? 6 : 2));
                else if (skill_tags[r <= 94 ? r : 0] & T_G) weight[r]++;
            }
    for (int k = 0; k < 5; k++) avatar[0x2d4 + 2 * k] = avatar[0x2d5 + 2 * k] = 0;
    for (int k = 0; k < n && k < total; k++) {
        unsigned sum = 0;
        for (unsigned r = 1; r <= MAX_SKILL; r++) sum += have[r] ? weight[r] : 0;
        unsigned want = pick(x + 200 + (uint64_t)k, sum);
        for (unsigned r = 1; r <= MAX_SKILL; r++) {
            if (!have[r]) continue;
            if (want < weight[r]) {
                avatar[0x2d4 + 2 * k] = (uint8_t)r;
                have[r] = 0;
                break;
            }
            want -= weight[r];
        }
    }
    // skill levels: the ones that suit the build get the points first
    uint8_t lv[5] = {0}, top[5] = {0};
    int ns = 0;
    for (; ns < 5 && avatar[0x2d4 + 2 * ns]; ns++) {
        unsigned r = avatar[0x2d4 + 2 * ns];
        top[ns] = style >= 1 && style <= 7 && (skill_tags[r <= 94 ? r : 0] & (1 << style));
    }
    invest(lv, top, ns, m - 0.05, tier, x + 300);
    for (int k = 0; k < ns; k++) avatar[0x2d5 + 2 * k] = lv[k];
}

// Soul voice focus. The Status screen's chart counts the lines by SoulCode (corners: 1 melee, 2 ranged, 3 debuffs,
// 5 buffs, 6 auras, 7 clutch; 4 is never used) and names a focus by MNU_SoulVoiceStyle's rules, first match wins: 8+
// ranged lines Ranged, 7+ melee Melee, 7+ buffs Buffs, 6+ auras Auras, 5+ debuffs Debuffs, 3+ debuffs with 5+ buffs
// Support, 3+ clutch Clutch, else Balanced (measured on creator avatars). Styles are numbered as that table's texts: 1 Clutch,
// 2 Support, 3 Debuffs, 4 Buffs, 5 Auras, 6 Melee, 7 Ranged, 8 Balanced.
enum { S_CLUTCH = 1, S_SUPPORT, S_DEBUFFS, S_BUFFS, S_AURAS, S_MELEE, S_RANGED, S_BALANCED };
static const uint8_t style_codes[9][2] = {{0, 0}, {7, 7}, {5, 3}, {3, 3}, {5, 5}, {6, 6}, {1, 1}, {2, 2}, {0, 0}};
// The two styles a class's players lean to (by class row; Drifter none).
static const uint8_t class_styles[N_CLASSES + 1][2] = {
    {0, 0}, {0, 0},
    {S_MELEE, S_RANGED}, {S_MELEE, S_CLUTCH}, {S_MELEE, S_CLUTCH},          // Striker, Samurai Gunner, Duelist
    {S_SUPPORT, S_BUFFS}, {S_SUPPORT, S_BUFFS},                             // Shield Trooper, Bastion Warrior
    {S_RANGED, S_MELEE}, {S_MELEE, S_RANGED}, {S_CLUTCH, S_RANGED},         // Commando, Winged Viper, Full Metal Jaguar
    {S_RANGED, S_DEBUFFS}, {S_RANGED, S_BUFFS},                             // Partisan Eagle, Astral Crusader
    {S_SUPPORT, S_BUFFS}, {S_DEBUFFS, S_AURAS}, {S_DEBUFFS, S_AURAS},       // Enforcer, Psycorruptor, Mastermind
    {S_AURAS, S_MELEE}, {S_AURAS, S_MELEE},                                 // Blast Fencer, Galactic Knight
};

// A BLADE's style: mostly one their class leans to, sometimes their own whim, and newcomers (and some who never
// cared) pick lines as they like (Balanced).
static int soul_style(int cls, unsigned lv, uint64_t x) {
    double u = unit(x);
    if (lv < 12 || cls < 2 || cls > N_CLASSES || u < 0.15) return S_BALANCED;
    if (u < 0.32) return 1 + (int)pick(x + 1, 7);
    return class_styles[cls][unit(x + 2) < 0.6 ? 0 : 1];
}

// How far a set of lines is from showing style as the chart's Focus (0: it shows it). The chart's rules go in order and
// the first that holds names the focus, so every earlier rule must fail and the style's own must hold.
static int focus_gap(const uint16_t *line, int style) {
    int n[8] = {0};
    for (int k = 0; k < 16; k++) n[line[k] && line[k] <= N_SDATA ? line_code[line[k]] : 0]++;
    static const struct { int style, code, min; } rule[] = {
        {S_RANGED, 2, 8}, {S_MELEE, 1, 7}, {S_BUFFS, 5, 7}, {S_AURAS, 6, 6}, {S_DEBUFFS, 3, 5}};
    int gap = 0;
    for (size_t r = 0; r < sizeof rule / sizeof *rule; r++) {
        if (rule[r].style == style) return gap + (n[rule[r].code] < rule[r].min ? rule[r].min - n[rule[r].code] : 0);
        if (n[rule[r].code] >= rule[r].min) gap += n[rule[r].code] - rule[r].min + 1;
    }
    int d = n[3] < 3 ? 3 - n[3] : 0, b = n[5] < 5 ? 5 - n[5] : 0;   // Support: 3+ debuffs and 5+ buffs
    if (style == S_SUPPORT) return gap + d + b;
    if (!d && !b) gap += n[3] - 2 < n[5] - 4 ? n[3] - 2 : n[5] - 4;
    if (style == S_CLUTCH) return gap + (n[7] < 3 ? 3 - n[7] : 0);
    return gap + (n[7] >= 3 ? n[7] - 2 : 0);   // Balanced: no rule holds
}

// One line for each of the twelve fixed triggers and up to four extra triggers, a line of the style's codes far more
// likely than another (so the chart shows the style where the lines allow it). Extras come with play: none under level
// 10, then one, two, three, all four from level 35; the Skell triggers (26-28) only from level 30 (a Skell license).
// Every trigger and line comes from trig_line (read from the game's tables).
static void put_souls(uint8_t *avatar, unsigned lv, int style, int exact, int tier, uint64_t x) {
    uint16_t trig[4] = {0}, line[16] = {0};
    style = style >= 1 && style <= 8 ? style : S_BALANCED;
    int extras = lv < 10 ? 0 : lv < 18 ? 1 : lv < 25 ? 2 : lv < 35 ? 3 : 4;
    if (extras && unit(x + 450) < 0.15) extras--;   // some never bother
    // half the casual players never open the soul voice menu: the game's default set (each trigger's first line), and
    // only the extra triggers the story hands out, kept on their first line too
    int as_given = tier == 0 && unit(x + 460) < 0.5;
    if (as_given) extras = extras > 2 ? 2 : extras, exact = 0, style = S_BALANCED;
    const uint8_t *fav = style_codes[style];
#define FAV(v) (fav[0] && (line_code[v] == fav[0] || line_code[v] == fav[1]))
    for (int k = 0; k < extras; k++) {   // extra triggers: those with the most lines of the style's codes first
        int best = 0, best_score = -1;
        for (int t = N_FIXED + 1; t <= N_TRIG; t++) {
            int dup = t >= SKELL_TRIG && lv < 30;
            for (int i = 0; i < k; i++) dup |= trig[i] == t;
            if (dup) continue;
            int score = (int)(unit(x + 500 + 37 * (uint64_t)k + (uint64_t)t) * 3);
            for (int j = 0; j < 3; j++) score += FAV(trig_line[t][j]) ? 3 : 0;
            if (score > best_score) best_score = score, best = t;
        }
        trig[k] = (uint16_t)best;
    }
    for (int i = 0; i < N_FIXED + extras; i++) {
        int t = i < N_FIXED ? i + 1 : trig[i - N_FIXED];
        unsigned w[3], sum = 0, j = 0;
        for (int c = 0; c < 3; c++) w[c] = FAV(trig_line[t][c]) ? 12 : 1, sum += w[c];
        unsigned want = pick(x + 400 + (uint64_t)i, sum);
        while (j < 2 && want >= w[j]) want -= w[j++];
        line[i] = trig_line[t][as_given ? 0 : j];
    }
#undef FAV
    // then, line by line, the swap that brings the chart closest to the style, until it shows it (or no swap helps);
    // a Balanced member keeps what came
    for (int step = 0; exact && step < 16; step++) {
        int gap = focus_gap(line, style), best = gap, bi = -1, bj = 0;
        for (int i = 0; i < N_FIXED + extras && gap; i++) {
            int t = i < N_FIXED ? i + 1 : trig[i - N_FIXED];
            uint16_t keep = line[i];
            for (int j = 0; j < 3; j++) {
                line[i] = trig_line[t][(j + (int)pick(x + 800 + (uint64_t)i, 3)) % 3];
                int g = focus_gap(line, style);
                if (g < best) best = g, bi = i, bj = line[i];
            }
            line[i] = keep;
        }
        if (bi < 0) break;
        line[bi] = (uint16_t)bj;
    }
    for (int k = 0; k < 4; k++) memcpy(avatar + 0x2e4 + 2 * k, &trig[k], 2);
    for (int k = 0; k < 16; k++) memcpy(avatar + 0x2ec + 2 * k, &line[k], 2);
    memset(avatar + 0x2e0, 0, 4);   // as the player's; rows with it set showed no change
}

// 1 if a BLADE knows art r: a class art from its class at the rank that teaches it; a classless art (a follower's: the
// game teaches them through affinity with the recruitable followers) by how far they have played
// and how much they care: none before level 15, then more with level, most for dedicated players. type: unused for
// class arts (the palette only offers arts of the current class's two weapons anyway).
static int knows_art(unsigned r, int type, const Ranked *rk, int nrk, unsigned lv, int tier, uint64_t x) {
    (void)type;
    if (r > MAX_ART) return 0;
    if (art_free[r]) {
        static const double care[3] = {0.45, 0.75, 0.95};
        double reach = lv <= 15 ? 0 : lv >= 60 ? 1 : (lv - 15) / 45.0;
        return unit(x + 2000 + r) < reach * care[tier < 0 ? 0 : tier > 2 ? 2 : tier];
    }
    for (int i = 0; i < nrk; i++)
        if (art_class[r] && rk[i].cls == art_class[r] && rk[i].rank >= art_rank[r]) return 1;
    return 0;
}

// The arts palette as a player would build it: from the arts they know for their current class's two weapons, a
// damage art per weapon first (so any build can fight), one or two favorites of their own (casual players two), then
// the rest leaning to their style's kind of art (dedicated players hard, casual ones barely) and to the follower arts
// (some of the game's best); always a full palette when they know eight (no player leaves a slot open). Points go to
// the valued arts first (invest).
static void put_build_arts(uint8_t *avatar, const Ranked *rk, int nrk, int cls, int style, int tier, double m,
                           unsigned lv, uint64_t x) {
    static const uint8_t art_codes[9][2] = {{0, 0}, {1, 2}, {5, 3}, {3, 3}, {5, 5}, {6, 6}, {1, 1}, {2, 2}, {0, 0}};
    const uint8_t *want = art_codes[style >= 1 && style <= 8 ? style : S_BALANCED];
    uint16_t cand[2 * MAX_ARTS], chosen[8] = {0};
    uint8_t side[2 * MAX_ARTS], theme[8] = {0};
    int nc = 0, n = 0;
    for (int sd = 0; sd < 2; sd++) {
        int type = sd ? classes[cls].far : classes[cls].near;
        for (int k = 0; k < narts[type] && nc < 2 * MAX_ARTS; k++)
            if (knows_art(arts[type][k] - 256u, type, rk, nrk, lv, tier, x)) cand[nc] = arts[type][k], side[nc++] = (uint8_t)sd;
    }
#define ON(a) (want[0] && (art_code[(a) - 256] == want[0] || art_code[(a) - 256] == want[1]))
    int goal = nc < 8 ? nc : 8;
    for (int step = 0; n < goal; step++) {
        unsigned w[2 * MAX_ARTS], sum = 0;
        for (int k = 0; k < nc; k++) {
            int dup = 0;
            for (int i = 0; i < n; i++) dup |= chosen[i] == cand[k];
            unsigned code = art_code[cand[k] - 256];
            if (dup) w[k] = 0;
            else if (step < 2) w[k] = side[k] == step && (code == 1 || code == 2) ? 1 + 4 * ON(cand[k]) : 0;   // core
            else if (step < 2 + (tier == 0 ? 2 : 1)) w[k] = 1;                                            // favorites
            else w[k] = 1 + (ON(cand[k]) ? (tier == 2 ? 10u : tier == 1 ? 5u : 1u) : 0) +
                        (art_free[cand[k] - 256] ? (tier == 2 ? 6u : tier == 1 ? 3u : 1u) : 0);   // follower arts: prized
            sum += w[k];
        }
        if (!sum) {
            if (step < 4) continue;   // no damage art known for that weapon: go on
            break;
        }
        unsigned pk = pick(x + 910 + (uint64_t)step, sum);
        for (int k = 0; k < nc; k++) {
            if (pk < w[k]) {
                theme[n] = (uint8_t)(ON(cand[k]) || art_free[cand[k] - 256] || step < 2 + (tier == 0 ? 2 : 1));
                chosen[n++] = cand[k];
                break;
            }
            pk -= w[k];
        }
    }
#undef ON
    uint8_t lvs[8] = {0};
    invest(lvs, theme, n, m, tier, x + 80);   // points go to the valued arts first
    for (int k = 0; k < 8; k++)
        avatar[0x2c4 + 2 * k] = (uint8_t)chosen[k], avatar[0x2c5 + 2 * k] = !chosen[k] ? 0 : lvs[k];
}

void sim_build_put(uint8_t *block, uint64_t key) {
    if (!ready) return;
    uint8_t *avatar = block + 0x48;
    unsigned lv = level_now(key);
    // class ranks earned so far, then the path through the classes
    int ranks = (int)(lv * 0.75 + (unit(key + 10) - 0.5) * 8);
    if (ranks < 1) ranks = 1;
    int t1 = classes[1].promo[pick(key + 11, 3)];
    int t2 = classes[t1].promo[classes[t1].promo[1] ? pick(key + 12, 2) : 0];
    int t3 = classes[t2].promo[0] ? classes[t2].promo[0] : t2;
    int cls, rank;
    if (ranks < 10) cls = 1, rank = ranks;
    else if (ranks < 20) cls = t1, rank = ranks - 9;
    else if (ranks < 30) cls = t2, rank = ranks - 19;
    else if (ranks < 40) cls = t3, rank = ranks - 29;
    else cls = t3, rank = 10;
    // a class just maxed: most players move up at once (rank 1 of the next on their path); about one in three, the
    // casual ones who have not noticed, stay
    if (ranks < 40 && rank == 10 && cls != t3 && unit(key + 15) < 0.7) {
        cls = cls == t1 ? t2 : t3, rank = 1;
        ranks++;   // the path reads the next class as reached
    }
    // Past their path's last class, veterans go on collecting other classes' skills and arts (not
    // everyone sits at MAX): 45% are part-way through another class (its rank from the ranks they have past the path),
    // 30% settled back in a class they mastered, the rest stay in their path's last class.
    if (ranks >= 40) {
        double u = unit(key + 13);
        int other = 2 + (int)pick(key + 14, N_CLASSES - 1);
        if (other == t1 || other == t2 || other == t3) other = other % N_CLASSES + 2 > N_CLASSES ? 2 : other % N_CLASSES + 2;
        if (u < 0.45) cls = other, rank = 1 + (ranks - 40) % 10;
        else if (u < 0.75) cls = other, rank = 10;
    }
    if (rank > 10) rank = 10;
    avatar[0x4a] = (uint8_t)lv, avatar[0x4b] = (uint8_t)cls, avatar[0x2c0] = (uint8_t)rank;
    // weapons (slot 0 ranged, slot 1 melee), armor, fashion, arts
    const Item *far = an_item(weapons[classes[cls].far], nweapons[classes[cls].far], lv, key + 20, 0, 3);
    const Item *near = an_item(weapons[classes[cls].near], nweapons[classes[cls].near], lv, key + 21, 0, 3);
    put_slot(avatar, 0, far ? far->id : 0), put_slot(avatar, 1, near ? near->id : 0);
    put_armor(avatar, 2, lv, unit(key + 30) < 0.6, key + 31);
    double fashion = 0.10 + 0.30 * (lv <= 30 ? 0 : lv >= 60 ? 1 : (lv - 30) / 30.0);
    if (unit(key + 40) < fashion) put_armor(avatar, 7, lv, 1, key + 41);
    else
        for (int k = 7; k < 12; k++) put_slot(avatar, k, 0);
    // Head gear covers most looks (use it sparingly, only where it adds): the fashion head slot gets
    // a piece that barely shows; about one player in eight shows their helmet.
    if (unit(key + 42) < 0.88) put_slot(avatar, 8, minimal_head(avatar[0x30] == 2 ? 2 : 1, key + 43));
    // arts levels, skills and soul voices (+0x2c4 arts and +0x2d4 the five skill slots, each level * 256 + its row;
    // +0x2e4 soul voices): what their classes taught, trained as far as their level and days on Mira go
    double days = sim_roster_days() - arrival(key), m = mastery(lv, days);
    int style = soul_style(cls, lv, key + 110), tier = play_tier(key);
    Ranked rk[16];
    int nrk = 0;
    add_line(rk, &nrk, cls, rank);   // the current class (and the line that led to it)
    add_line(rk, &nrk, t3, ranks - 29), add_line(rk, &nrk, t2, ranks - 19), add_line(rk, &nrk, t1, ranks - 9);
    for (int e = 0; e < (ranks - 40) / 12; e++) {   // more mastered classes (never the one they are ranking now)
        int k = 2 + (int)pick(key + 90 + (uint64_t)e, N_CLASSES - 1);
        if (k != cls) add_line(rk, &nrk, k, 10);
    }
    // the arts palette (one build with the skills and soul voices: the style); the old pick when the arts tables are
    // missing
    if (arts_ready) put_build_arts(avatar, rk, nrk, cls, style, tier, m, lv, key + 50);
    else {
        put_arts(avatar, classes[cls].near, classes[cls].far, key + 50);
        for (int k = 0; k < 8; k++)
            if (avatar[0x2c4 + 2 * k]) avatar[0x2c5 + 2 * k] = trained_level(m, key + 80 + (uint64_t)k);
    }
    if (skills_ready) put_skills(avatar, rk, nrk, cls, slots_of(cls), m, style, tier, key);
    else
        for (int k = 0; k < 5; k++) avatar[0x2d4 + 2 * k] = avatar[0x2d5 + 2 * k] = 0;
    if (souls_ready) put_souls(avatar, lv, style, style != S_BALANCED, tier, key);
    // the profile line: an adjective and a noun, or a quoted phrase and the star
    if (cmt_ready) {
        uint32_t first, second;
        if (unit(key + 60) < 0.35) first = quotes[pick(key + 61, (unsigned)nquote)], second = star;
        else first = adjectives[pick(key + 62, (unsigned)nadj)], second = nouns[pick(key + 63, (unsigned)nnoun)];
        memcpy(block + 0x354, &first, 4), memcpy(block + 0x358, &second, 4);
    }
}
