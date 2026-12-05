// Explicit developer input queue. It supplies native game input, never OS events.
#pragma once
#include <stdint.h>

typedef struct InputLive InputLive;
typedef struct InputLiveStats {
    uint64_t accepted, rejected, io_errors, polls, last_sequence;
    unsigned active;
} InputLiveStats;

// NULL or an empty path disables the queue. Creation does not open the file.
InputLive *input_live_create(const char *path);
void input_live_close(InputLive *live);

// Poll at most every 100 ms using a monotonic clock supplied by the caller.
// Complete newline-terminated commands in a file of at most 64 KiB:
//   sequence BUTTON hold_ms
//   sequence LSTICK|RSTICK x y hold_ms
// BUTTON names: A B X Y LCLICK RCLICK L R ZL ZR PLUS MINUS LEFT UP RIGHT DOWN.
// Sequences are positive decimal uint64 values; holds are 10..5000 ms and axes
// are -32767..32767. Up to 16 events overlap. Buttons OR into the supplied bits;
// the newest still-active command for each stick overrides that stick only.
// Holds begin when accepted, and expire even between file polls. Clock rollback,
// file truncation/replacement, or unreadable/oversized input releases all holds.
// A complete valid sequence token reserves its high-water mark even when the
// command is malformed or capacity is full. Corrections need a higher sequence.
// Incomplete lines reserve nothing. Truncation/replacement never resets marks.
// The context is owned by the input thread; a NULL context performs no I/O.
void input_live_apply(InputLive *live, uint64_t now_ms, uint64_t *buttons,
                      int32_t left[2], int32_t right[2]);
const InputLiveStats *input_live_stats(const InputLive *live);
