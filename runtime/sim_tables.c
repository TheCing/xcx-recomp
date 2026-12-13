// Simulated online's reads of the game's data tables, through the game's own reader: main+0x34bbb0 gives a table by
// its index in the game's table list, main+0x3ddbcc a cell by column name and row id. sim_looks.c reads the avatar
// creator's tables with it, sim_build.c the class, gear, arts and skill tables.
#include "host.h"
#include <stdio.h>
#include <string.h>

#define TABLE_FN 0x34bbb0ull      // main+: a data table by its index in the game's table list
#define CELL_FN 0x3ddbccull       // main+: a cell (table, column name, row id)
#define TABLE_LIST 0x1d55a10ull   // main+: the game's table list object (main+0x34bbb0 reads it)
#define TABLE_SLOTS 0x4c50u       // its table pointers, one per list number (main+0x342d24)
#define N_TABLE_SLOTS 388u        // list numbers 0..0x183

static uint64_t call(Cpu *c, uint64_t fn, int n, uint64_t a, uint64_t b, uint64_t d) {
    const RtLoaded *m = ldr_module(0);
    Cpu saved = *c;
    uint64_t r = rt_call(c, m->base + fn, n, a, b, d);
    *c = saved;
    return r;
}

// A cell of table (its index in the game's table list), column col, row id: its low 16 bits (0 when the table is not
// there).
unsigned sim_table_cell(Cpu *c, unsigned table, const char *col, unsigned id) {
    static char names[16][24];   // column names in host memory the guest reads (the address space is shared)
    static unsigned nn;
    char *nm = names[nn++ % 16];
    snprintf(nm, sizeof names[0], "%s", col);
    uint64_t t = call(c, TABLE_FN, 1, table, 0, 0);
    if (!t) return 0;
    return (unsigned)(call(c, CELL_FN, 3, t, (uint64_t)(uintptr_t)nm, id) & 0xffff);
}

// A table's number in the game's table list by its name hash (~0u when it isn't there). The list's slots point at
// the tables as they are in the file: "BDAT", the string table offset at +40, the table's name hash at string table
// + 1 (the same layout the BDAT merge reads).
unsigned sim_table_number(uint32_t hash) {
    const RtLoaded *m = ldr_module(0);
    uint64_t lp = m ? *(const uint64_t *)(uintptr_t)(m->base + TABLE_LIST) : 0;
    uint64_t list = lp ? *(const uint64_t *)(uintptr_t)lp : 0;
    for (unsigned i = 0; list && i < N_TABLE_SLOTS; i++) {
        uint64_t t = *(const uint64_t *)(uintptr_t)(list + TABLE_SLOTS + 8ull * i);
        if (!t || memcmp((const void *)(uintptr_t)t, "BDAT", 4)) continue;
        uint32_t so, h;
        memcpy(&so, (const void *)(uintptr_t)(t + 40), 4);
        memcpy(&h, (const void *)(uintptr_t)(t + so + 1), 4);
        if (h == hash) return i;
    }
    return ~0u;
}
