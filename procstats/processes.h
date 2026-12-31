// Per-process CPU, GPU, memory and disk use. Sampler thread only.
#pragma once
#include "procstats.h"
#include <stdbool.h>

// Fills cpu_top, gpu_top, mem_top and disk_top of `s` for enabled process groups.
// `elapsed` as in ps_sensors_sample. Expects s->disk_read_bps/disk_write_bps already set when PS_GROUP_DISK_PROCS is on.
void ps_processes_sample(ps_snapshot *s, double elapsed, uint32_t groups);
// Reads processes that refuse proc_pid_rusage from /bin/ps for enabled CPU/memory process groups. Slow: call after publishing.
void ps_processes_refresh_denied(uint32_t groups);
void ps_processes_close(void);
