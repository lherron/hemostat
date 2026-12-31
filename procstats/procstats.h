// The snapshot `procstats.blood` reads, field for field. An unreadable number is NaN.
#pragma once
#include <stdint.h>

enum {
    PS_MAX_CORES = 32,
    PS_HISTORY = 68,
    PS_CPU_TOP = 10,
    PS_GPU_TOP = 10,
    PS_MEM_TOP = 10,
    PS_DISK_TOP = 10,
    PS_MAX_VOLUMES = 8,
    PS_NAME = 64,
    PS_PATH = 1024,
};

enum {
    PS_GROUP_CPU_TICKS   = 1u << 0,  // host_processor_info
    PS_GROUP_CPU_SENSORS = 1u << 1,  // IOReport CPU channels, SMC Tp* and Te*
    PS_GROUP_GPU         = 1u << 2,  // IOReport GPU states and Energy, SMC Tg*
    PS_GROUP_CPU_PROCS   = 1u << 3,  // proc_pid_rusage, /bin/ps
    PS_GROUP_GPU_PROCS   = 1u << 4,  // IOAccelerator clients
    PS_GROUP_LOAD        = 1u << 5,  // getloadavg
    PS_GROUP_UPTIME      = 1u << 6,  // kern.boottime
    PS_GROUP_MEMORY      = 1u << 7,  // host_statistics64, kern.memorystatus_level, vm.swapusage
    PS_GROUP_MEM_PROCS   = 1u << 8,  // proc_pid_rusage footprint, /bin/ps rss
    PS_GROUP_DISK        = 1u << 9,  // IOBlockStorageDriver physical disks, getmntinfo volumes
    PS_GROUP_DISK_PROCS  = 1u << 10, // proc_pid_rusage diskio + macOS remainder
};

typedef struct {
    double share;           // 0..1 (CPU/GPU), or bytes (memory)
    char name[PS_NAME];     // NUL-terminated UTF-8
    char icon[PS_PATH];     // app bundle, or the executable when it has none
} ps_process;

typedef struct {
    double read_bps;        // bytes per second read
    double write_bps;       // bytes per second written
    char name[PS_NAME];     // NUL-terminated UTF-8
    char icon[PS_PATH];     // app bundle, or the executable when it has none
} ps_disk_process;

typedef struct {
    double avail_bytes;     // bytes available
    double used_fraction;   // 0..1 of the volume's own use, NaN if unreadable
    uint32_t is_network;    // 1 if mounted network volume, 0 if local APFS
    uint32_t pad;           // explicit 8-byte alignment
    char name[PS_NAME];     // NUL-terminated UTF-8 display name
} ps_volume;

typedef struct {
    uint64_t seq;           // samples published so far; 0 means nothing yet
    double user, system;    // 0..1 of the whole machine
    double cpu_ghz, cpu_temp_c;
    double gpu_load, gpu_watts, gpu_ghz, gpu_max_ghz, gpu_temp_c;
    double load[3];
    double uptime_s;
    double e_load, p_load;
    double mem_total, mem_app, mem_wired, mem_compressed, mem_free; // bytes
    double mem_pressure;                    // 0..1
    double mem_pageins_bps, mem_pageouts_bps; // bytes per second
    double swap_used, swap_total;           // bytes
    double disk_read_bps, disk_write_bps;   // bytes per second
    double cores[PS_MAX_CORES];             // E cores first
    double history_cores[PS_MAX_CORES * PS_HISTORY]; // [core * PS_HISTORY + t], oldest first, NaN when absent
    double history_user[PS_HISTORY];        // oldest first, NaN before the first sample
    double history_system[PS_HISTORY];
    double history_disk_read[PS_HISTORY];   // bytes/s, oldest first, NaN before first sample
    double history_disk_write[PS_HISTORY];
    uint32_t core_count, e_count;
    uint32_t cpu_top_count, gpu_top_count;
    uint32_t mem_top_count, disk_top_count;
    uint32_t volume_count, pad_counts;
    ps_process cpu_top[PS_CPU_TOP];
    ps_process gpu_top[PS_GPU_TOP];
    ps_process mem_top[PS_MEM_TOP];
    ps_disk_process disk_top[PS_DISK_TOP];
    ps_volume volumes[PS_MAX_VOLUMES];
} ps_snapshot;

// Starts the sampler thread with the requested group bitmask. Returns 0, or an errno.
int32_t ps_start(uint32_t groups);
// Changes which groups the sampler polls. Takes effect on the next tick.
void ps_set_groups(uint32_t groups);
// sizeof(ps_snapshot), so a test can hold the Blood mirror to it.
uint64_t ps_snapshot_size(void);
// Copies the latest complete snapshot.
void ps_read(ps_snapshot *out);
// Stops and joins the sampler thread.
void ps_stop(void);
