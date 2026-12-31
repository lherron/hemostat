// The sampler thread: one complete snapshot a second, published under a lock.
#include "memdisk.h"
#include "processes.h"
#include "sensors.h"
#include <mach/mach_time.h>
#include <math.h>
#include <pthread.h>
#include <string.h>

enum { SLOW_EVERY = 5 }; // samples between readings that are costly and slow to change

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_wake = PTHREAD_COND_INITIALIZER;
static pthread_t g_thread;
static bool g_running;          // guarded by g_lock
static uint32_t g_groups;       // guarded by g_lock
static ps_snapshot g_published; // guarded by g_lock

static double seconds_now(void) {
    static mach_timebase_info_data_t tb;
    if (tb.denom == 0) mach_timebase_info(&tb);
    return (double)mach_absolute_time() * tb.numer / tb.denom / 1e9;
}

static void push_history(double *history, double value) {
    memmove(history, history + 1, (PS_HISTORY - 1) * sizeof *history);
    history[PS_HISTORY - 1] = value;
}

static void clear_cpu_history(ps_snapshot *s) {
    for (int i = 0; i < PS_HISTORY; i++) s->history_user[i] = s->history_system[i] = NAN;
    for (int i = 0; i < PS_MAX_CORES * PS_HISTORY; i++) s->history_cores[i] = NAN;
}

static void clear_disk_history(ps_snapshot *s) {
    for (int i = 0; i < PS_HISTORY; i++) s->history_disk_read[i] = s->history_disk_write[i] = NAN;
}

static void blank(ps_snapshot *s) {
    memset(s, 0, sizeof *s);
    s->user = s->system = NAN;
    s->cpu_ghz = s->cpu_temp_c = NAN;
    s->gpu_load = s->gpu_watts = s->gpu_ghz = s->gpu_max_ghz = s->gpu_temp_c = NAN;
    s->load[0] = s->load[1] = s->load[2] = NAN;
    s->uptime_s = NAN;
    s->e_load = s->p_load = NAN;
    s->mem_total = s->mem_app = s->mem_wired = s->mem_compressed = s->mem_free = NAN;
    s->mem_pressure = NAN;
    s->mem_pageins_bps = s->mem_pageouts_bps = NAN;
    s->swap_used = s->swap_total = NAN;
    s->disk_read_bps = s->disk_write_bps = NAN;
    for (int i = 0; i < PS_MAX_CORES; i++) s->cores[i] = NAN;
    clear_cpu_history(s);
    clear_disk_history(s);
}

static void *run(void *unused) {
    (void)unused;
    pthread_setname_np("procstats");

    static ps_snapshot next;    // too big for a comfortable stack frame
    blank(&next);
    double previous = 0, deadline = seconds_now();
    uint32_t prev_groups = 0;
    uint64_t cpu_temp_ticks = 0, gpu_temp_ticks = 0, denied_procs_ticks = 0, volume_ticks = 0;

    for (uint64_t tick = 0;; tick++) {
        pthread_mutex_lock(&g_lock);
        uint32_t groups = g_groups;
        pthread_mutex_unlock(&g_lock);

        double now = seconds_now();
        double elapsed = tick ? now - previous : 0;
        previous = now;

        ps_sensors_sample(&next, elapsed, groups);
        ps_memdisk_sample(&next, elapsed, groups);

        if (groups & PS_GROUP_DISK) {
            if (!(prev_groups & PS_GROUP_DISK) || volume_ticks % SLOW_EVERY == 0)
                ps_memdisk_sample_volumes(&next);
            volume_ticks++;
        } else {
            volume_ticks = 0;
        }

        uint32_t temp_groups = 0;
        if (groups & PS_GROUP_CPU_SENSORS) {
            if (!(prev_groups & PS_GROUP_CPU_SENSORS) || cpu_temp_ticks % SLOW_EVERY == 0)
                temp_groups |= PS_GROUP_CPU_SENSORS;
            cpu_temp_ticks++;
        } else {
            cpu_temp_ticks = 0;
        }
        if (groups & PS_GROUP_GPU) {
            if (!(prev_groups & PS_GROUP_GPU) || gpu_temp_ticks % SLOW_EVERY == 0)
                temp_groups |= PS_GROUP_GPU;
            gpu_temp_ticks++;
        } else {
            gpu_temp_ticks = 0;
        }
        if (temp_groups) ps_sensors_sample_temperatures(&next, temp_groups);

        ps_processes_sample(&next, elapsed, groups);

        if (groups & PS_GROUP_CPU_TICKS) {
            if (tick) {
                push_history(next.history_user, next.user);
                push_history(next.history_system, next.system);
                for (int c = 0; c < PS_MAX_CORES; c++) {
                    double v = (uint32_t)c < next.core_count ? next.cores[c] : NAN;
                    push_history(next.history_cores + c * PS_HISTORY, v);
                }
            }
        } else if (prev_groups & PS_GROUP_CPU_TICKS) {
            clear_cpu_history(&next);
        }

        if (groups & PS_GROUP_DISK) {
            if (tick && (!isnan(next.disk_read_bps) || !isnan(next.disk_write_bps))) {
                push_history(next.history_disk_read, next.disk_read_bps);
                push_history(next.history_disk_write, next.disk_write_bps);
            }
        } else if (prev_groups & PS_GROUP_DISK) {
            clear_disk_history(&next);
        }

        // The first pass only sets baselines; there is nothing to show until the second.
        if (tick) {
            next.seq = tick;
            pthread_mutex_lock(&g_lock);
            g_published = next;
            pthread_mutex_unlock(&g_lock);
        }

        uint32_t denied = groups & (PS_GROUP_CPU_PROCS | PS_GROUP_MEM_PROCS);
        uint32_t prev_denied = prev_groups & (PS_GROUP_CPU_PROCS | PS_GROUP_MEM_PROCS);
        if (denied) {
            // Refresh immediately when either CPU or memory process list newly enables, then every SLOW_EVERY.
            if ((denied & ~prev_denied) || denied_procs_ticks % SLOW_EVERY == 0)
                ps_processes_refresh_denied(denied);
            denied_procs_ticks++;
        } else {
            denied_procs_ticks = 0;
        }

        prev_groups = groups;

        deadline += 1;
        now = seconds_now();
        if (deadline < now) deadline = now; // overran: carry on from here rather than bunch up
        pthread_mutex_lock(&g_lock);
        while (g_running && (now = seconds_now()) < deadline) {
            double wait = deadline - now;
            struct timespec ts = { (time_t)wait, (long)((wait - floor(wait)) * 1e9) };
            pthread_cond_timedwait_relative_np(&g_wake, &g_lock, &ts);
        }
        bool running = g_running;
        pthread_mutex_unlock(&g_lock);
        if (!running) break;
    }
    ps_processes_close();
    ps_memdisk_close();
    ps_sensors_close();
    return NULL;
}

int32_t ps_start(uint32_t groups) {
    pthread_mutex_lock(&g_lock);
    int err = 0;
    if (!g_running) {
        blank(&g_published);
        g_groups = groups;
        g_running = true;
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_set_qos_class_np(&attr, QOS_CLASS_UTILITY, 0);
        err = pthread_create(&g_thread, &attr, run, NULL);
        pthread_attr_destroy(&attr);
        if (err) g_running = false;
    }
    pthread_mutex_unlock(&g_lock);
    return err;
}

void ps_set_groups(uint32_t groups) {
    pthread_mutex_lock(&g_lock);
    g_groups = groups;
    pthread_mutex_unlock(&g_lock);
}

uint64_t ps_snapshot_size(void) { return sizeof(ps_snapshot); }

void ps_read(ps_snapshot *out) {
    pthread_mutex_lock(&g_lock);
    *out = g_published;
    pthread_mutex_unlock(&g_lock);
}

void ps_stop(void) {
    pthread_mutex_lock(&g_lock);
    bool was = g_running;
    g_running = false;
    pthread_cond_signal(&g_wake);
    pthread_mutex_unlock(&g_lock);
    if (was) pthread_join(g_thread, NULL);
}
