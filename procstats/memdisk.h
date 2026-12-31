// System memory, swap, physical disk throughput and volumes. Sampler thread only.
#pragma once
#include "procstats.h"

// Fills memory and disk throughput fields of `s` for whichever of PS_GROUP_MEMORY and PS_GROUP_DISK are set.
void ps_memdisk_sample(ps_snapshot *s, double elapsed, uint32_t groups);
// Refreshes the mounted volume list in `s` (never touches network volume paths).
void ps_memdisk_sample_volumes(ps_snapshot *s);
void ps_memdisk_close(void);
