// CPU ticks, clocks, temperatures and GPU counters. Sampler thread only.
#pragma once
#include "procstats.h"

// Fills the machine-wide fields of `s` except temperatures, sampling only enabled `groups`.
// `elapsed` is seconds since the previous call, 0 on the first.
void ps_sensors_sample(ps_snapshot *s, double elapsed, uint32_t groups);
// Reads SMC temperatures for whichever of PS_GROUP_CPU_SENSORS and PS_GROUP_GPU are set in `groups`.
void ps_sensors_sample_temperatures(ps_snapshot *s, uint32_t groups);
void ps_sensors_close(void);
