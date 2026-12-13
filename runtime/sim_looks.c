// Simulated online: the squad members' looks, made the way a player makes an avatar in the creator.
//
// Everything comes from the game's own creator tables, read once through the game's table reader (sim_table_cell):
// the 14 player faces with their limits (MNU_AvatarCharList), the hairstyles each face offers (ITM_AvatarHairList,
// AvtChrID = the face's set; NPC hair is never used), the voices (ITM_AvatarVoiceList) and the creator's 28 presets
// (DEF_PcList rows 109..136, which also pair each face with its hair set and give the natural colors). So a squad
// member can only look like something a player could have made, and never like a story character.
//
// The mix: about 40% a preset with one or two changes, 45% mixed from parts, 15% bold (unusual
// hair or eye colors, face paint, the ends of the height range). Body type follows the name where the first name
// clearly suggests one, otherwise even. Each look is fixed per BLADE (made from the pool seed).
//
// The look goes into the avatar block (main+0x4e742c's layout, sim_online.c pack_avatar) at these offsets (the
// names are DEF_PcList's columns):
//   +0x24 FaceID, +0x26 HairBaseID, +0x28 HairOptionID, +0x2a Mole, +0x2b Freckle, +0x2c Rouge, +0x2d Scar,
//   +0x2e face paint (TexB), +0x2f EyeTex, +0x30 Sex (1/2), +0x31 Family, +0x32 Scale (%), +0x33 VoiceID,
//   +0x34.. Color0..7 (u16: skin, -, lips, eyes, -, hair, highlight, -), +0x44 Beard, +0x45.. BustScale X/Y/Z,
//   +0x48 Material.
// A value outside the creator's lists can crash the game when the model loads, so nothing here is made up.
#include "host.h"
#include "cfg.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The tables, by their name hash (the game's table reader wants its own list number, found by scanning that list)
#define H_DEF_PC 0xB9F05EBBu   // DEF_PcList
#define H_HAIR 0xB81DF083u     // ITM_AvatarHairList
#define H_VOICE 0x3FA0F7DDu    // ITM_AvatarVoiceList
#define H_FACE 0x14380249u     // MNU_AvatarCharList
static unsigned T_DEF_PC, T_HAIR, T_VOICE, T_FACE;

#define PRESET_FIRST 109u
#define N_PRESETS 28
#define N_FACES 14        // MNU_AvatarCharList rows 0..13: the player faces (the rest are story characters)
#define N_HAIR_ROWS 141u
#define N_VOICE_ROWS 20u

typedef struct {
    uint16_t res;       // FaceID
    uint8_t female, beard_type, eye_max, freckle_max, rouge_max, scar_max, mole_max, paint_max;
    uint8_t scale_min, scale_max, bust_min, bust_max;
    int set;            // its hair set (AvtChrID), from the presets
} Face;

typedef struct {
    uint16_t face, hair, hair_opt, color[8];
    uint8_t mole, freckle, rouge, scar, paint, eye, female, scale, bust[3], beard, voice;
} Look;

static Face faces[N_FACES];
static struct { uint16_t res, opt; uint8_t set; } hairs[N_HAIR_ROWS];
static int nhairs;
static uint8_t voices[2][16];
static int nvoices[2];
static Look presets[N_PRESETS];
static int ready, tried;


int sim_looks_ready(void) { return ready; }

void sim_looks_init(Cpu *c) {
    if (tried || !rt_world_loaded()) return;
    tried = 1;
    T_DEF_PC = sim_table_number(H_DEF_PC), T_HAIR = sim_table_number(H_HAIR);
    T_VOICE = sim_table_number(H_VOICE), T_FACE = sim_table_number(H_FACE);
    rt_log("sim looks: table list numbers %u %u %u %u", T_DEF_PC, T_HAIR, T_VOICE, T_FACE);
    if (T_DEF_PC == ~0u || T_HAIR == ~0u || T_VOICE == ~0u || T_FACE == ~0u) {
        rt_log("sim looks: the creator's tables were not found; the Player List stays the game's");
        return;
    }
    for (unsigned r = 0; r < N_FACES; r++) {   // this table's row ids start at 0
        Face *f = &faces[r];
        f->res = (uint16_t)sim_table_cell(c, T_FACE, "ResourceID", r);
        f->female = sim_table_cell(c, T_FACE, "SexType", r) == 1;
        f->beard_type = (uint8_t)sim_table_cell(c, T_FACE, "HigeType", r);
        f->eye_max = (uint8_t)sim_table_cell(c, T_FACE, "EyeMax", r);
        f->freckle_max = (uint8_t)sim_table_cell(c, T_FACE, "FreckleMax", r);
        f->rouge_max = (uint8_t)sim_table_cell(c, T_FACE, "RougeMax", r);
        f->scar_max = (uint8_t)sim_table_cell(c, T_FACE, "ScarMax", r);
        f->mole_max = (uint8_t)sim_table_cell(c, T_FACE, "MoleMax", r);
        f->paint_max = (uint8_t)sim_table_cell(c, T_FACE, "FacepaintMax", r);
        f->scale_min = (uint8_t)sim_table_cell(c, T_FACE, "ScaleMin", r);
        f->scale_max = (uint8_t)sim_table_cell(c, T_FACE, "ScaleMax", r);
        f->bust_min = (uint8_t)sim_table_cell(c, T_FACE, "BustScaleXMin", r);
        f->bust_max = (uint8_t)sim_table_cell(c, T_FACE, "BustScaleXMax", r);
        f->set = -1;
    }
    for (unsigned r = 1; r <= N_HAIR_ROWS; r++) {
        unsigned set = sim_table_cell(c, T_HAIR, "AvtChrID", r), res = sim_table_cell(c, T_HAIR, "ResourceID", r);
        if (set >= N_FACES || !res) continue;   // story characters' hair
        hairs[nhairs].res = (uint16_t)res, hairs[nhairs].set = (uint8_t)set;
        hairs[nhairs++].opt = (uint16_t)sim_table_cell(c, T_HAIR, "AppResourceID", r);
    }
    for (unsigned r = 1; r <= N_VOICE_ROWS; r++) {
        unsigned sex = sim_table_cell(c, T_VOICE, "Sex", r), id = sim_table_cell(c, T_VOICE, "VoiceID", r);
        if ((sex == 1 || sex == 2) && id && nvoices[sex - 1] < 16) voices[sex - 1][nvoices[sex - 1]++] = (uint8_t)id;
    }
    static const char *const color_col[8] = {"Color0", "Color1", "Color2", "Color3",
                                             "Color4", "Color5", "Color6", "Color7"};
    for (unsigned k = 0; k < N_PRESETS; k++) {
        unsigned r = PRESET_FIRST + k;
        Look *p = &presets[k];
        p->face = (uint16_t)sim_table_cell(c, T_DEF_PC, "FaceID", r);
        p->hair = (uint16_t)sim_table_cell(c, T_DEF_PC, "HairBaseID", r);
        p->hair_opt = (uint16_t)sim_table_cell(c, T_DEF_PC, "HairOptionID", r);
        p->mole = (uint8_t)sim_table_cell(c, T_DEF_PC, "TexA_Mole", r);
        p->freckle = (uint8_t)sim_table_cell(c, T_DEF_PC, "TexA_Freckle", r);
        p->rouge = (uint8_t)sim_table_cell(c, T_DEF_PC, "TexA_Rouge", r);
        p->scar = (uint8_t)sim_table_cell(c, T_DEF_PC, "TexA_Scar", r);
        p->paint = (uint8_t)sim_table_cell(c, T_DEF_PC, "TexB_ID", r);
        p->eye = (uint8_t)sim_table_cell(c, T_DEF_PC, "EyeTex_ID", r);
        p->female = sim_table_cell(c, T_DEF_PC, "Sex", r) == 2;
        p->scale = (uint8_t)sim_table_cell(c, T_DEF_PC, "Scale", r);
        p->bust[0] = (uint8_t)sim_table_cell(c, T_DEF_PC, "BustScaleX", r);
        p->bust[1] = (uint8_t)sim_table_cell(c, T_DEF_PC, "BustScaleY", r);
        p->bust[2] = (uint8_t)sim_table_cell(c, T_DEF_PC, "BustScaleZ", r);
        p->beard = (uint8_t)sim_table_cell(c, T_DEF_PC, "Beard", r);
        p->voice = (uint8_t)sim_table_cell(c, T_DEF_PC, "VoiceID", r);
        for (int j = 0; j < 8; j++) p->color[j] = (uint16_t)sim_table_cell(c, T_DEF_PC, color_col[j], r);
        for (int f = 0; f < N_FACES; f++)   // the face's hair set: the set of the preset's own hairstyle
            if (faces[f].res == p->face)
                for (int h = 0; h < nhairs; h++)
                    if (hairs[h].res == p->hair) faces[f].set = hairs[h].set;
    }
    int ok = nhairs > 0 && nvoices[0] && nvoices[1];
    for (int f = 0; f < N_FACES && ok; f++) ok = faces[f].res && faces[f].set >= 0 && faces[f].scale_max;
    for (int k = 0; k < N_PRESETS && ok; k++) {   // each preset's face is one of the player faces read above
        ok = presets[k].face && presets[k].hair && presets[k].voice;
        int found = 0;
        for (int f = 0; f < N_FACES && ok && !found; f++) found = faces[f].res == presets[k].face;
        ok = ok && found;
    }
    int per_sex[2] = {0, 0};   // a mixed look picks one of the first N_FACES / 2 faces of its body type
    for (int f = 0; f < N_FACES; f++) per_sex[faces[f].female ? 1 : 0]++;
    ok = ok && per_sex[0] >= N_FACES / 2 && per_sex[1] >= N_FACES / 2;
    ready = ok;
    if (!ok)   // which table did not answer
        rt_log("sim looks: face 1 %u (sets %d), preset 1 face %u hair %u, hair row 1 %u/%u, row 2 %u, voice row 1 %u/%u",
               faces[0].res, faces[0].set, presets[0].face, presets[0].hair, sim_table_cell(c, T_HAIR, "ResourceID", 1),
               sim_table_cell(c, T_HAIR, "AvtChrID", 1), sim_table_cell(c, T_HAIR, "ResourceID", 2),
               sim_table_cell(c, T_VOICE, "Sex", 1), sim_table_cell(c, T_VOICE, "VoiceID", 1));
    rt_log("sim looks: %s (14 faces, %d hairstyles, %d + %d voices, 28 presets)",
           ok ? "the creator's lists read" : "the creator's lists look wrong; the Player List stays the game's", nhairs,
           nvoices[0], nvoices[1]);
}

static uint64_t mix(uint64_t x) {   // splitmix64
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull, x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}
static double unit(uint64_t x) { return (double)(mix(x) >> 11) / 9007199254740992.0; }
static unsigned pick(uint64_t x, unsigned n) { return n ? (unsigned)(mix(x) % n) : 0; }
static unsigned between(uint64_t x, unsigned lo, unsigned hi) { return hi > lo ? lo + pick(x, hi - lo + 1) : lo; }
// Mostly the middle of lo..hi (two draws averaged), the ends now and then.
static unsigned middling(uint64_t x, unsigned lo, unsigned hi) {
    return hi > lo ? lo + (unsigned)((unit(x) + unit(x + 1)) / 2 * (hi - lo) + 0.5) : lo;
}

static const Face *face_of(uint16_t res) {
    for (int f = 0; f < N_FACES; f++)
        if (faces[f].res == res) return &faces[f];
    return NULL;
}

static const Look *a_preset(uint64_t x, int female) {
    unsigned n = 0, want = pick(x, N_PRESETS / 2);
    for (int k = 0; k < N_PRESETS; k++)
        if (presets[k].female == female && n++ == want) return &presets[k];
    return &presets[0];
}

// Hair colors. The values index a palette whose neighbors are unrelated colors (448 brown,
// 480 dark green, 512 blue), so values are never nudged. The creator's presets use 25 hair and highlight pairs, most
// of them vivid (pinks, reds, purple, mint, yellow); these are the ones that looked natural in game, judged from
// pictures of each (dark blond, copper, ash brown, black, near-black, grays, silver, auburn, navy-black).
static const uint16_t natural_hairs[][2] = {
    {453, 885}, {447, 879}, {340, 772}, {336, 768}, {335, 767}, {334, 766}, {332, 764}, {331, 763}, {556, 988}, {413, 845},
};
static int natural_hair_color(uint16_t c) {
    for (size_t k = 0; k < sizeof natural_hairs / sizeof *natural_hairs; k++)
        if (natural_hairs[k][0] == c) return 1;
    return 0;
}
static void natural_hair(Look *l, uint64_t x) {
    unsigned k = pick(x, (unsigned)(sizeof natural_hairs / sizeof *natural_hairs));
    l->color[5] = natural_hairs[k][0], l->color[6] = natural_hairs[k][1];
}

static void new_hair(Look *l, const Face *f, uint64_t x) {
    unsigned n = 0, want;
    for (int h = 0; h < nhairs; h++) n += hairs[h].set == f->set;
    want = pick(x, n), n = 0;
    for (int h = 0; h < nhairs; h++)
        if (hairs[h].set == f->set && n++ == want) {
            l->hair = hairs[h].res;
            l->hair_opt = hairs[h].opt && unit(x + 1) < 0.2 ? hairs[h].opt : 0;   // the style's alternative piece
        }
}

// Fill a look for key (a BLADE of the pool) and sex hint (0 none, 1 male name, 2 female name).
static void make(Look *l, uint64_t key, int hint) {
    int female = hint ? hint == 2 : unit(key + 1) < 0.5;
    double style = unit(key + 2);
    *l = *a_preset(key + 3, female);
    const Face *f = face_of(l->face);
    if (style < 0.40) {   // a preset with one or two changes; unusual hair colors are left to the bold ones
        if (!natural_hair_color(l->color[5])) natural_hair(l, key + 9);
        int changes = 1 + (unit(key + 4) < 0.4);
        for (int k = 0; k < changes; k++) {
            uint64_t x = key + 10 + 10 * (uint64_t)k;
            switch (pick(x, 5)) {
            case 0: new_hair(l, f, x + 1); break;
            case 1: natural_hair(l, x + 1); break;
            case 2: l->color[3] = a_preset(x + 1, female)->color[3]; break;
            case 3: l->mole = (uint8_t)between(x + 1, 1, f->mole_max); break;
            default: l->scale = (uint8_t)middling(x + 1, f->scale_min, f->scale_max); break;
            }
        }
        return;
    }
    // mixed from parts (and the bold ones on top): face, hair, colors from the presets, marks now and then
    unsigned want = pick(key + 5, N_FACES / 2), n = 0;
    for (int k = 0; k < N_FACES; k++)
        if (faces[k].female == female && n++ == want) f = &faces[k];
    l->face = f->res;
    new_hair(l, f, key + 6);
    for (int j = 0; j < 4; j++)   // skin, lips and eyes from the presets of that body type
        if (j != 1) l->color[j] = a_preset(key + 20 + (uint64_t)j, female)->color[j];
    natural_hair(l, key + 25);
    l->mole = unit(key + 30) < 0.25 ? (uint8_t)between(key + 31, 1, f->mole_max) : 0;
    l->freckle = unit(key + 32) < 0.15 ? (uint8_t)between(key + 33, 1, f->freckle_max) : 0;
    l->rouge = unit(key + 34) < (female ? 0.30 : 0.08) ? (uint8_t)between(key + 35, 1, f->rouge_max) : 0;
    l->scar = unit(key + 36) < (female ? 0.04 : 0.10) ? (uint8_t)between(key + 37, 1, f->scar_max) : 0;
    l->paint = unit(key + 38) < 0.04 ? (uint8_t)between(key + 39, 1, f->paint_max) : 0;
    l->beard = !female && f->beard_type && unit(key + 40) < 0.4 ? (uint8_t)between(key + 41, 1, 3) : 0;
    l->eye = unit(key + 42) < 0.75 ? l->eye : (uint8_t)between(key + 43, 1, f->eye_max);
    l->scale = (uint8_t)middling(key + 44, f->scale_min, f->scale_max);
    if (female) {
        unsigned lo = f->bust_min > 80 ? f->bust_min : 80, hi = f->bust_max < 125 ? f->bust_max : 125;
        l->bust[0] = (uint8_t)middling(key + 46, lo, hi), l->bust[1] = l->bust[2] = l->bust[0];
    }
    l->voice = voices[female][pick(key + 48, (unsigned)nvoices[female])];
    if (style < 0.85) return;
    // bold: an unusual hair color (a vivid preset's, or anywhere in the palette), maybe eyes too, face paint more
    // often, the ends of the height range
    const Look *v = &presets[pick(key + 49, N_PRESETS)];
    if (!natural_hair_color(v->color[5]) && unit(key + 50) < 0.6) l->color[5] = v->color[5], l->color[6] = v->color[6];
    else l->color[5] = (uint16_t)pick(key + 51, 1536), l->color[6] = (uint16_t)(l->color[5] + 432);   // presets' step
    if (unit(key + 52) < 0.4) l->color[3] = (uint16_t)pick(key + 53, 2048);
    if (unit(key + 54) < 0.35) l->paint = (uint8_t)between(key + 55, 1, f->paint_max);
    if (unit(key + 56) < 0.5) l->scale = unit(key + 57) < 0.5 ? f->scale_min : f->scale_max;
}

static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v, p[1] = (uint8_t)(v >> 8); }

// The avatar's beard byte (+0x44, the save's look +0x57) holds the creator's two switches: 0x40 the beard, 0x20 the
// mustache (creator avatars with the beard alone have 0x40, with both 0x60; low values draw nothing). DEF_PcList's Beard column counts them as bit 0 beard, bit 1 mustache (presets
// give 3, both, or 1). A face offers what its HigeType allows: 0 nothing (every female face, and M1), 1 the beard
// only (M2, M3), 2 both (M4 to M7), as the creator's Hair page shows.
static uint8_t beard_byte(const Face *f, unsigned v) {
    if (!f || f->female || !f->beard_type) return 0;
    uint8_t b = (uint8_t)((v & 1 ? 0x40 : 0) | (v & 2 ? 0x20 : 0));
    return f->beard_type == 1 ? b & 0x40 : b;
}

void sim_look_put(uint8_t *avatar, uint64_t key, int hint) {
    if (!ready) return;
    Look l;
    make(&l, key, hint);
    put16(avatar + 0x24, l.face), put16(avatar + 0x26, l.hair), put16(avatar + 0x28, l.hair_opt);
    avatar[0x2a] = l.mole, avatar[0x2b] = l.freckle, avatar[0x2c] = l.rouge, avatar[0x2d] = l.scar;
    avatar[0x2e] = l.paint, avatar[0x2f] = l.eye, avatar[0x30] = l.female ? 2 : 1, avatar[0x31] = 0;
    avatar[0x32] = l.scale, avatar[0x33] = l.voice;
    for (int j = 0; j < 8; j++) put16(avatar + 0x34 + 2 * j, l.color[j]);
    avatar[0x44] = beard_byte(face_of(l.face), l.beard), avatar[0x45] = l.bust[0], avatar[0x46] = l.bust[1], avatar[0x47] = l.bust[2];
    avatar[0x48] = 1;
}
