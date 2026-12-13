// Collectopedia pictures for mods: the game's sheets of the By Region banners and of the collectibles' pictures, grown
// with the mods' cells (collect_sheets.c).
#pragma once
#include <stddef.h>
#include <stdint.h>

// ---- the sheet itself (no runtime: tests build it on its own with COLLECT_SHEETS_CORE_ONLY)
typedef struct {
    uint32_t size, align, w, h, fmt, mips;   // the footer's
    uint32_t base, sec;                      // the texture data's offset, the texture section's
    uint32_t count, cols, rows, cw, ch;      // the cell table's, and a cell's size
} CollectSheetInfo;
int collect_sheet_parse(const uint8_t *d, size_t n, CollectSheetInfo *s);   // 0 = a sheet this can grow
// The mips in which a cell covers whole 4x4 blocks (80x80 cells: 3, sizes 80, 40 and 20): the ones a picture fills.
uint32_t collect_sheet_whole_mips(const CollectSheetInfo *s);
// One cell to put in: a picture's mips (BC7 blocks, row by row), the largest first; or, solid, the plain block over the
// whole cell in the mips a picture fills (a cell that must not stay empty): a cell of its own, which no picture shares.
typedef struct { uint32_t cell; int solid; const uint8_t *mip[16]; uint32_t nmips; } CollectSheetPic;
// A DDS file of one w x h BC7 picture: its mips into mip (pointers into d), how many. 0, or -1 unreadable, -2 another
// size, -3 another format.
int collect_sheet_dds(const uint8_t *d, size_t n, uint32_t w, uint32_t h, const uint8_t **mip, uint32_t *nmips);
// The sheet src with room for cells cells (at least its own) and pics put in, each in its own cell: a malloc'd file of
// *out_n bytes, or NULL when src isn't a sheet this can grow, would be taller than 16384 pixels, or memory runs out.
uint8_t *collect_sheet_grow(const uint8_t *src, size_t n, uint32_t cells, const CollectSheetPic *pics, int npics,
                            size_t *out_n);
extern const uint8_t collect_sheet_plain[16];
// The banner sheet's plan: the five continents' banners are cells 0..4. Of n regions (numbers, whether its mod ships a
// banner), a mod region (24 and up) with a banner gets cell 5 + i (the i-th such region, in the order given), every
// other mod region the plain cell after those, a region under 24 -1. Returns the plain cell, -1 when no region is a
// mod region (then the sheet needs no cell of its own).
#define COLLECT_GAME_BANNERS 5u
int collect_banner_plan(const uint32_t *region, const int *has_banner, int n, int *cell);

// ---- the runtime
// The path to open for a rom:/ path the game opens: 1 and the grown sheet's host path in out (when out is not NULL) for
// the banner sheet while mod regions exist (they need at least the plain banner) and for the collectibles' picture
// sheet while an enabled mod has pictures for it; 0 = the game opens what it would have.
int collect_sheets_file(const char *path, char *out, size_t cap);
// For romfs_mods_claim_also: 1 for a lookup key (lowercase, no mount) the game should open through rom:/ because a
// grown sheet is served for it.
int collect_sheets_claims(const char *key);
// 1 when the grown sheet holds a mod picture for this ITM_CollectList row (in cell row - 1).
int collect_sheets_has_icon(uint32_t row);
// The banner cell of a mod region's page (by its region number): its mod's banner, else the plain cell; -1 when no
// mod.json names a mod region (the page then has no cell of its own).
int collect_sheets_banner_cell(uint32_t region);
