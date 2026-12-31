#include "processes.h"
#include "calc.h"
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <fcntl.h>
#include <libproc.h>
#include <mach/mach_time.h>
#include <math.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

// ---- CPU, Memory, Disk (shared single proc_pid_rusage pass) ----

enum {
    RUSAGE_GROUPS = PS_GROUP_CPU_PROCS | PS_GROUP_MEM_PROCS | PS_GROUP_DISK_PROCS,
    DENIED_GROUPS = PS_GROUP_CPU_PROCS | PS_GROUP_MEM_PROCS,
};

// One process's cumulative counters. pid plus start time is the identity, so a reused pid is new.
typedef struct {
    pid_t pid;
    uint64_t start;
    uint64_t cpu;           // mach ticks from rusage, centiseconds from ps
    uint64_t mem_bytes;     // ri_phys_footprint from rusage, rss*1024 from ps
    uint64_t disk_read;     // ri_diskio_bytesread
    uint64_t disk_write;    // ri_diskio_byteswritten
    double cpu_share;       // of the whole machine since previous reading, NaN without one
    double disk_read_bps;   // bytes/sec since previous reading, NaN without one
    double disk_write_bps;  // bytes/sec since previous reading, NaN without one
    bool denied;
} usage;
typedef struct { usage *items; size_t n, cap; } usages;

static usages g_now, g_before;      // rusage, every second, sorted by pid
static usages g_ps, g_ps_before;    // ps, every five seconds, sorted by pid
static double g_ps_when;
static uint64_t g_prev_abstime;
static bool g_cpu_primed;
static bool g_disk_rusage_primed;

static usage *add(usages *u) {
    if (u->n == u->cap) {
        size_t cap = u->cap ? u->cap * 2 : 2048;
        usage *grown = realloc(u->items, cap * sizeof *grown);
        if (!grown) return NULL;
        u->items = grown;
        u->cap = cap;
    }
    return memset(&u->items[u->n++], 0, sizeof(usage));
}

static int by_pid(const void *a, const void *b) {
    pid_t x = ((const usage *)a)->pid, y = ((const usage *)b)->pid;
    return (x > y) - (x < y);
}

static const usage *find(const usages *u, pid_t pid) {
    usage key = { .pid = pid };
    return u->n ? bsearch(&key, u->items, u->n, sizeof key, by_pid) : NULL;
}

static void swap(usages *a, usages *b) { usages t = *a; *a = *b; *b = t; }

static double core_count(void) { return (double)sysconf(_SC_NPROCESSORS_ONLN); }

static void sample_usage(double elapsed, uint32_t groups) {
    static pid_t *pids;
    static int cap;
    swap(&g_now, &g_before);
    g_now.n = 0;
    int n = proc_listallpids(NULL, 0);
    if (n + 64 > cap) {
        pid_t *grown = realloc(pids, (size_t)(n + 512) * sizeof *pids);
        if (!grown) return;
        pids = grown;
        cap = n + 512;
    }
    n = proc_listallpids(pids, cap * (int)sizeof *pids);
    bool need_v4 = (groups & (PS_GROUP_MEM_PROCS | PS_GROUP_DISK_PROCS)) != 0;
    for (int i = 0; i < n; i++) {
        usage *u = add(&g_now);
        if (!u) return;
        u->pid = pids[i];
        u->cpu_share = NAN;
        u->disk_read_bps = NAN;
        u->disk_write_bps = NAN;
        if (need_v4) {
            struct rusage_info_v4 r;
            bool ok = proc_pid_rusage(pids[i], RUSAGE_INFO_V4, (rusage_info_t *)&r) == 0;
            u->denied = !ok;
            if (ok) {
                u->start = r.ri_proc_start_abstime;
                u->cpu = r.ri_user_time + r.ri_system_time;
                u->mem_bytes = r.ri_phys_footprint;
                u->disk_read = r.ri_diskio_bytesread;
                u->disk_write = r.ri_diskio_byteswritten;
            }
        } else {
            struct rusage_info_v0 r;
            bool ok = proc_pid_rusage(pids[i], RUSAGE_INFO_V0, (rusage_info_t *)&r) == 0;
            u->denied = !ok;
            if (ok) {
                u->start = r.ri_proc_start_abstime;
                u->cpu = r.ri_user_time + r.ri_system_time;
            }
        }
    }

    qsort(g_now.items, g_now.n, sizeof *g_now.items, by_pid);

    bool want_cpu = (groups & PS_GROUP_CPU_PROCS) != 0;
    bool want_mem = (groups & PS_GROUP_MEM_PROCS) != 0;
    bool want_disk = (groups & PS_GROUP_DISK_PROCS) != 0;

    double cpu_cap = 0;
    if (want_cpu && g_cpu_primed) {
        // rusage times are mach ticks on Apple Silicon, not nanoseconds.
        mach_timebase_info_data_t tb;
        mach_timebase_info(&tb);
        cpu_cap = elapsed * 1e9 * tb.denom / tb.numer * core_count();
    }

    uint64_t sample_abstime = mach_absolute_time();
    for (size_t i = 0; i < g_now.n; i++) {
        usage *u = &g_now.items[i];
        const usage *old = find(&g_before, u->pid);
        bool same = old && !old->denied && !u->denied && old->start == u->start;
        bool fresh = !u->denied && !same && g_prev_abstime > 0 && u->start >= g_prev_abstime;
        if (want_cpu && g_cpu_primed) {
            if (same) u->cpu_share = ps_calc_share(old->cpu, u->cpu, cpu_cap);
            else if (fresh) u->cpu_share = ps_calc_share(0, u->cpu, cpu_cap);
        }
        if (want_disk && g_disk_rusage_primed) {
            if (same) {
                u->disk_read_bps = ps_calc_share(old->disk_read, u->disk_read, elapsed);
                u->disk_write_bps = ps_calc_share(old->disk_write, u->disk_write, elapsed);
            } else if (fresh) {
                u->disk_read_bps = ps_calc_share(0, u->disk_read, elapsed);
                u->disk_write_bps = ps_calc_share(0, u->disk_write, elapsed);
            }
        }
        if (u->denied && (want_cpu || want_mem)) {
            const usage *ps = find(&g_ps, u->pid);
            if (ps) {
                if (want_cpu) u->cpu_share = ps->cpu_share;
                if (want_mem) u->mem_bytes = ps->mem_bytes;
            }
        }
    }

    g_prev_abstime = sample_abstime;
    g_cpu_primed = want_cpu;
    g_disk_rusage_primed = want_disk;
}

static uint64_t hash(const char *text) {
    uint64_t h = 14695981039346656037u;
    for (; *text; text++) h = (h ^ (uint8_t)*text) * 1099511628211u;
    return h;
}

void ps_processes_refresh_denied(uint32_t groups) {
    bool want_cpu = (groups & PS_GROUP_CPU_PROCS) != 0;
    bool want_mem = (groups & PS_GROUP_MEM_PROCS) != 0;
    if (!want_cpu && !want_mem) return;

    int fds[2];
    if (pipe(fds)) return;
    posix_spawn_file_actions_t files;
    posix_spawnattr_t attr;
    posix_spawn_file_actions_init(&files);
    posix_spawn_file_actions_adddup2(&files, fds[1], STDOUT_FILENO);
    posix_spawn_file_actions_addopen(&files, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
    posix_spawnattr_init(&attr);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_CLOEXEC_DEFAULT);

    char *fmt = want_cpu && want_mem ? "pid=,rss=,time=,lstart="
              : want_cpu ? "pid=,time=,lstart="
              : "pid=,rss=";
    char *argv[] = { "ps", "-axo", fmt, NULL }, *env[] = { "LC_ALL=C", NULL };
    pid_t child;
    int err = posix_spawn(&child, "/bin/ps", &files, &attr, argv, env);
    posix_spawn_file_actions_destroy(&files);
    posix_spawnattr_destroy(&attr);
    close(fds[1]);
    FILE *out = err ? NULL : fdopen(fds[0], "r");
    if (!out) {
        close(fds[0]);
        if (!err) waitpid(child, NULL, 0);
        return;
    }

    swap(&g_ps, &g_ps_before);
    g_ps.n = 0;
    double when = (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9;
    char line[256], used[32];
    while (fgets(line, sizeof line, out)) {
        int pid = 0, rest = 0;
        unsigned long long rss_kb = 0;
        double seconds = -1;
        if (want_cpu && want_mem) {
            if (sscanf(line, "%d %llu %31s %n", &pid, &rss_kb, used, &rest) != 3 || !rest) continue;
            seconds = ps_calc_cpu_time(used);
        } else if (want_cpu) {
            if (sscanf(line, "%d %31s %n", &pid, used, &rest) != 2 || !rest) continue;
            seconds = ps_calc_cpu_time(used);
        } else {
            if (sscanf(line, "%d %llu", &pid, &rss_kb) != 2) continue;
        }
        const usage *known = find(&g_now, pid);
        if (known && !known->denied) continue;
        if (want_cpu && !want_mem && seconds < 0) continue;
        usage *u = add(&g_ps);
        if (!u) break;
        u->pid = pid;
        u->cpu_share = NAN;
        if (want_mem) u->mem_bytes = (uint64_t)rss_kb * 1024u;
        if (want_cpu && seconds >= 0) {
            u->start = hash(line + rest);
            u->cpu = (uint64_t)llround(seconds * 100);
        }
    }
    fclose(out);
    waitpid(child, NULL, 0);

    qsort(g_ps.items, g_ps.n, sizeof *g_ps.items, by_pid);
    if (want_cpu) {
        double cap = g_ps_when > 0 ? (when - g_ps_when) * 100 * core_count() : 0;
        for (size_t i = 0; i < g_ps.n; i++) {
            usage *u = &g_ps.items[i];
            const usage *old = find(&g_ps_before, u->pid);
            u->cpu_share = old && old->start && old->start == u->start
                ? ps_calc_share(old->cpu, u->cpu, cap) : NAN;
        }
        g_ps_when = when;
    } else {
        g_ps_when = 0;
    }
}

// ---- GPU ----

// One GPU client. Registry ids are never reused, so a client's id is its identity.
typedef struct { uint64_t id; pid_t pid; int64_t time; } gpu_client;
enum { MAX_CLIENTS = 1024 };

static gpu_client g_clients[MAX_CLIENTS];
static size_t g_client_count;
static bool g_gpu_primed;

static int64_t gpu_time(io_registry_entry_t client) {
    CFArrayRef apps = IORegistryEntryCreateCFProperty(client, CFSTR("AppUsage"), NULL, 0);
    if (!apps) return -1;
    int64_t total = 0;
    for (CFIndex i = 0; i < CFArrayGetCount(apps); i++) {
        CFNumberRef n = CFDictionaryGetValue(CFArrayGetValueAtIndex(apps, i), CFSTR("accumulatedGPUTime"));
        int64_t t = 0;
        if (n && CFNumberGetValue(n, kCFNumberSInt64Type, &t)) total += t;
    }
    CFRelease(apps);
    return total;
}

static pid_t gpu_pid(io_registry_entry_t client) {
    CFStringRef creator = IORegistryEntryCreateCFProperty(client, CFSTR("IOUserClientCreator"), NULL, 0);
    char text[128] = "";
    int pid = 0;
    if (creator) {
        CFStringGetCString(creator, text, sizeof text, kCFStringEncodingUTF8);
        CFRelease(creator);
    }
    return sscanf(text, "pid %d", &pid) == 1 ? pid : 0;
}

typedef struct { pid_t pid; double share; } gpu_share;

static size_t sample_gpu_shares(gpu_share *shares, double elapsed) {
    static gpu_client next[MAX_CLIENTS];
    size_t count = 0, found = 0;
    io_service_t gpu = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("IOAccelerator"));
    io_iterator_t it;
    if (!gpu || IORegistryEntryGetChildIterator(gpu, kIOServicePlane, &it)) {
        if (gpu) IOObjectRelease(gpu);
        g_client_count = 0;
        g_gpu_primed = false;
        return 0;
    }
    bool primed = g_gpu_primed;
    for (io_object_t o; (o = IOIteratorNext(it)); IOObjectRelease(o)) {
        gpu_client c = { .time = gpu_time(o) };
        if (c.time < 0 || count == MAX_CLIENTS || IORegistryEntryGetRegistryEntryID(o, &c.id)) continue;
        const gpu_client *old = NULL;
        for (size_t i = 0; i < g_client_count && !old; i++) if (g_clients[i].id == c.id) old = &g_clients[i];
        c.pid = old ? old->pid : gpu_pid(o);
        next[count++] = c;
        if (!primed) continue;
        // A client seen for the first time was opened within this second, so all its time is new.
        int64_t used = c.time - (old ? old->time : 0);
        if (elapsed <= 0 || used <= 0 || !c.pid) continue;
        size_t at = 0;
        while (at < found && shares[at].pid != c.pid) at++;
        if (at == found) shares[found++] = (gpu_share){ c.pid, 0 };
        shares[at].share += (double)used / (elapsed * 1e9);
    }
    IOObjectRelease(it);
    IOObjectRelease(gpu);
    memcpy(g_clients, next, count * sizeof *next);
    g_client_count = count;
    g_gpu_primed = true;
    return found;
}

// ---- Names ----

static void describe_name_icon(pid_t pid, char *out_name, size_t name_size, char *out_icon, size_t icon_size) {
    char path[PROC_PIDPATHINFO_MAXSIZE] = "", name[PS_NAME] = "";
    proc_pidpath(pid, path, sizeof path);
    proc_name(pid, name, sizeof name);
    // proc_name is refused for system processes and cut at 32 bytes; the executable's name is neither.
    const char *slash = strrchr(path, '/'), *base = slash ? slash + 1 : path;
    if (*base && !strncmp(base, name, strlen(name))) strlcpy(name, base, sizeof name);
    if (!*name) snprintf(name, sizeof name, "pid %d", pid);
    strlcpy(out_name, name, name_size);
    ps_calc_icon_path(path, out_icon, icon_size);
}

static void describe(ps_process *out, pid_t pid, double share) {
    out->share = share;
    describe_name_icon(pid, out->name, sizeof out->name, out->icon, sizeof out->icon);
}

typedef struct {
    pid_t pid;
    double read_bps;
    double write_bps;
    bool is_macos;
} disk_cand;

enum { MAX_PROCS = 8192 };

void ps_processes_sample(ps_snapshot *s, double elapsed, uint32_t groups) {
    static double shares[MAX_PROCS + 1];
    static disk_cand disk_cands[MAX_PROCS + 1];
    static gpu_share gpu[MAX_CLIENTS];
    uint32_t top[PS_CPU_TOP]; // all top limits are 10

    bool disk_was_primed = g_disk_rusage_primed;
    if (groups & RUSAGE_GROUPS) {
        sample_usage(elapsed, groups);
    } else {
        g_now.n = g_before.n = 0;
        g_prev_abstime = 0;
        g_cpu_primed = false;
        g_disk_rusage_primed = false;
    }

    if (!(groups & DENIED_GROUPS)) {
        g_ps.n = g_ps_before.n = 0;
        g_ps_when = 0;
    }

    size_t n = g_now.n < MAX_PROCS ? g_now.n : MAX_PROCS;

    if (groups & PS_GROUP_CPU_PROCS) {
        for (size_t i = 0; i < n; i++) shares[i] = g_now.items[i].cpu_share;
        s->cpu_top_count = (uint32_t)ps_calc_top(shares, n, top, PS_CPU_TOP);
        for (uint32_t i = 0; i < s->cpu_top_count; i++) describe(&s->cpu_top[i], g_now.items[top[i]].pid, shares[top[i]]);
    } else {
        s->cpu_top_count = 0;
        g_cpu_primed = false;
        g_ps_when = 0;
    }

    if (groups & PS_GROUP_MEM_PROCS) {
        for (size_t i = 0; i < n; i++) shares[i] = (double)g_now.items[i].mem_bytes;
        s->mem_top_count = (uint32_t)ps_calc_top(shares, n, top, PS_MEM_TOP);
        for (uint32_t i = 0; i < s->mem_top_count; i++) describe(&s->mem_top[i], g_now.items[top[i]].pid, shares[top[i]]);
    } else {
        s->mem_top_count = 0;
    }

    if (groups & PS_GROUP_DISK_PROCS) {
        size_t count = 0;
        double vis_read = 0, vis_write = 0;
        if (disk_was_primed) {
            for (size_t i = 0; i < n; i++) {
                const usage *u = &g_now.items[i];
                if (u->denied) continue;
                double r = isnan(u->disk_read_bps) ? 0.0 : u->disk_read_bps;
                double w = isnan(u->disk_write_bps) ? 0.0 : u->disk_write_bps;
                vis_read += r;
                vis_write += w;
                if (r + w > 0) {
                    disk_cands[count] = (disk_cand){ .pid = u->pid, .read_bps = r, .write_bps = w, .is_macos = false };
                    shares[count] = r + w;
                    count++;
                }
            }
            double mr = ps_calc_disk_remainder(s->disk_read_bps, vis_read);
            double mw = ps_calc_disk_remainder(s->disk_write_bps, vis_write);
            if (!isnan(mr) && !isnan(mw) && (mr + mw) > 0 && count <= MAX_PROCS) {
                disk_cands[count] = (disk_cand){ .pid = 0, .read_bps = mr, .write_bps = mw, .is_macos = true };
                shares[count] = mr + mw;
                count++;
            }
        }
        s->disk_top_count = (uint32_t)ps_calc_top(shares, count, top, PS_DISK_TOP);
        for (uint32_t i = 0; i < s->disk_top_count; i++) {
            const disk_cand *c = &disk_cands[top[i]];
            ps_disk_process *out = &s->disk_top[i];
            out->read_bps = c->read_bps;
            out->write_bps = c->write_bps;
            if (c->is_macos) {
                strlcpy(out->name, "macOS", sizeof out->name);
                strlcpy(out->icon, "/System/Library/CoreServices/Finder.app", sizeof out->icon);
            } else {
                describe_name_icon(c->pid, out->name, sizeof out->name, out->icon, sizeof out->icon);
            }
        }
    } else {
        s->disk_top_count = 0;
        g_disk_rusage_primed = false;
    }

    if (groups & PS_GROUP_GPU_PROCS) {
        size_t gn = sample_gpu_shares(gpu, elapsed);
        for (size_t i = 0; i < gn; i++) shares[i] = gpu[i].share;
        s->gpu_top_count = (uint32_t)ps_calc_top(shares, gn, top, PS_GPU_TOP);
        for (uint32_t i = 0; i < s->gpu_top_count; i++) describe(&s->gpu_top[i], gpu[top[i]].pid, shares[top[i]]);
    } else {
        s->gpu_top_count = 0;
        g_client_count = 0;
        g_gpu_primed = false;
    }
}

void ps_processes_close(void) {
    usages *all[] = { &g_now, &g_before, &g_ps, &g_ps_before };
    for (size_t i = 0; i < 4; i++) { free(all[i]->items); *all[i] = (usages){ 0 }; }
    g_client_count = 0;
    g_gpu_primed = false;
    g_cpu_primed = false;
    g_disk_rusage_primed = false;
    g_prev_abstime = 0;
    g_ps_when = 0;
}
