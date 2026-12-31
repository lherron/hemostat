#include "sensors.h"
#include "calc.h"
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <mach/mach.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <sys/time.h>

// ---- IOReport (private, in libIOReport) ----

typedef struct IOReportSubscription *IOReportSubscriptionRef;
CFDictionaryRef IOReportCopyChannelsInGroup(CFStringRef group, CFStringRef subgroup, uint64_t, uint64_t, uint64_t);
IOReportSubscriptionRef IOReportCreateSubscription(void *, CFMutableDictionaryRef, CFMutableDictionaryRef *, uint64_t, CFTypeRef);
CFDictionaryRef IOReportCreateSamples(IOReportSubscriptionRef, CFMutableDictionaryRef, CFTypeRef);
CFDictionaryRef IOReportCreateSamplesDelta(CFDictionaryRef before, CFDictionaryRef now, CFTypeRef);
CFStringRef IOReportChannelGetGroup(CFDictionaryRef);
CFStringRef IOReportChannelGetChannelName(CFDictionaryRef);
CFStringRef IOReportChannelGetUnitLabel(CFDictionaryRef);
int IOReportStateGetCount(CFDictionaryRef);
int64_t IOReportStateGetResidency(CFDictionaryRef, int);
int64_t IOReportSimpleGetIntegerValue(CFDictionaryRef, int *);

enum { MAX_CLOCKS = 32 };
typedef struct { double ghz[MAX_CLOCKS]; size_t n; } clock_table;
typedef struct {
    IOReportSubscriptionRef sub;
    CFMutableDictionaryRef channels;
    CFDictionaryRef before;
    int deltas;
    bool open;
} ioreport_sub;

static ioreport_sub g_cpu_sub, g_gpu_sub;
static clock_table g_e_clocks, g_p_clocks, g_gpu_clocks;
static bool g_clocks_loaded;

static clock_table read_clocks(io_registry_entry_t pmgr, CFStringRef key) {
    clock_table t = { .n = 0 };
    CFDataRef data = IORegistryEntryCreateCFProperty(pmgr, key, NULL, 0);
    if (!data) return t;
    if (CFGetTypeID(data) == CFDataGetTypeID()) {
        // (clock in Hz, voltage) pairs
        const uint8_t *p = CFDataGetBytePtr(data);
        size_t pairs = (size_t)CFDataGetLength(data) / 8;
        for (; t.n < pairs && t.n < MAX_CLOCKS; t.n++) {
            uint32_t hz;
            memcpy(&hz, p + t.n * 8, 4);
            t.ghz[t.n] = hz / 1e9;
        }
    }
    CFRelease(data);
    return t;
}

static void ensure_clocks(void) {
    if (g_clocks_loaded) return;
    g_clocks_loaded = true;
    io_iterator_t it;
    if (IOServiceGetMatchingServices(kIOMainPortDefault, IOServiceNameMatching("pmgr"), &it)) return;
    for (io_object_t o; (o = IOIteratorNext(it)); IOObjectRelease(o)) {
        if (g_p_clocks.n) continue;
        g_e_clocks = read_clocks(o, CFSTR("voltage-states1-sram"));
        g_p_clocks = read_clocks(o, CFSTR("voltage-states5-sram"));
        g_gpu_clocks = read_clocks(o, CFSTR("voltage-states9-sram"));
    }
    IOObjectRelease(it);
}

static void close_sub(ioreport_sub *sub) {
    if (sub->before) CFRelease(sub->before);
    if (sub->channels) CFRelease(sub->channels);
    if (sub->sub) CFRelease(sub->sub);
    *sub = (ioreport_sub){ 0 };
}

static void add_channels(CFMutableDictionaryRef *template_out, CFMutableArrayRef channels,
                         CFStringRef group, CFStringRef subgroup, bool (*keep)(CFStringRef)) {
    CFDictionaryRef found = IOReportCopyChannelsInGroup(group, subgroup, 0, 0, 0);
    if (!found) return;
    CFArrayRef list = CFDictionaryGetValue(found, CFSTR("IOReportChannels"));
    for (CFIndex i = 0; list && i < CFArrayGetCount(list); i++) {
        CFDictionaryRef channel = CFArrayGetValueAtIndex(list, i);
        CFStringRef name = IOReportChannelGetChannelName(channel);
        if (name && keep(name)) CFArrayAppendValue(channels, channel);
    }
    if (!*template_out) *template_out = CFDictionaryCreateMutableCopy(NULL, 0, found);
    CFRelease(found);
}

static void finish_sub(ioreport_sub *sub, CFMutableDictionaryRef dict, CFMutableArrayRef channels) {
    sub->open = true;
    if (dict && CFArrayGetCount(channels) > 0) {
        CFDictionarySetValue(dict, CFSTR("IOReportChannels"), channels);
        CFMutableDictionaryRef subscribed = NULL;
        sub->sub = IOReportCreateSubscription(NULL, dict, &subscribed, 0, NULL);
        sub->channels = subscribed;
    }
    if (dict) CFRelease(dict);
    CFRelease(channels);
}

static bool want_cpu_channel(CFStringRef name) {
    return CFStringHasPrefix(name, CFSTR("ECPU")) || CFStringHasPrefix(name, CFSTR("PCPU"));
}

static bool want_gpu_channel(CFStringRef name) {
    return CFEqual(name, CFSTR("GPUPH")) || CFEqual(name, CFSTR("GPU Energy"));
}

static void ensure_cpu_sub(void) {
    if (g_cpu_sub.open) return;
    CFMutableDictionaryRef dict = NULL;
    CFMutableArrayRef channels = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    add_channels(&dict, channels, CFSTR("CPU Stats"), CFSTR("CPU Core Performance States"), want_cpu_channel);
    finish_sub(&g_cpu_sub, dict, channels);
}

static void ensure_gpu_sub(void) {
    if (g_gpu_sub.open) return;
    CFMutableDictionaryRef dict = NULL;
    CFMutableArrayRef channels = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    add_channels(&dict, channels, CFSTR("GPU Stats"), CFSTR("GPU Performance States"), want_gpu_channel);
    add_channels(&dict, channels, CFSTR("Energy Model"), NULL, want_gpu_channel);
    finish_sub(&g_gpu_sub, dict, channels);
}

static size_t residencies(CFDictionaryRef channel, int first, size_t limit, int64_t *out) {
    int count = IOReportStateGetCount(channel);
    size_t n = 0;
    for (int i = first; i < count && n < limit; i++) out[n++] = IOReportStateGetResidency(channel, i);
    return n;
}

static CFDictionaryRef take_delta(ioreport_sub *sub, double elapsed) {
    if (!sub->sub) return NULL;
    CFDictionaryRef now = IOReportCreateSamples(sub->sub, sub->channels, NULL);
    CFDictionaryRef delta = now && sub->before && elapsed > 0 ? IOReportCreateSamplesDelta(sub->before, now, NULL) : NULL;
    if (sub->before) CFRelease(sub->before);
    sub->before = now;
    if (delta) sub->deltas++;
    return delta;
}

static void sample_cpu_ioreport(ps_snapshot *s, double elapsed) {
    s->cpu_ghz = NAN;
    ensure_clocks();
    ensure_cpu_sub();
    CFDictionaryRef delta = take_delta(&g_cpu_sub, elapsed);
    if (!delta) return;

    // Every state of every core, as one weighted mean.
    int64_t time[PS_MAX_CORES * MAX_CLOCKS];
    double clock[PS_MAX_CORES * MAX_CLOCKS];
    size_t used = 0, cores = 0;

    CFArrayRef list = CFDictionaryGetValue(delta, CFSTR("IOReportChannels"));
    for (CFIndex i = 0; list && i < CFArrayGetCount(list); i++) {
        CFDictionaryRef channel = CFArrayGetValueAtIndex(list, i);
        CFStringRef group = IOReportChannelGetGroup(channel), name = IOReportChannelGetChannelName(channel);
        if (!group || !name || !CFEqual(group, CFSTR("CPU Stats"))) continue;
        bool e = CFStringHasPrefix(name, CFSTR("ECPU"));
        if ((!e && !CFStringHasPrefix(name, CFSTR("PCPU"))) || cores == PS_MAX_CORES) continue;
        const clock_table *t = e ? &g_e_clocks : &g_p_clocks;
        size_t n = residencies(channel, 2, t->n, time + used); // after DOWN and IDLE
        memcpy(clock + used, t->ghz, n * sizeof *clock);
        used += n;
        cores++;
    }
    if (used) s->cpu_ghz = ps_calc_clock(time, clock, used);
    CFRelease(delta);
}

static void sample_gpu_ioreport(ps_snapshot *s, double elapsed) {
    s->gpu_ghz = s->gpu_watts = s->gpu_load = s->gpu_max_ghz = NAN;
    ensure_clocks();
    for (size_t i = 0; i < g_gpu_clocks.n; i++) s->gpu_max_ghz = fmax(s->gpu_max_ghz, g_gpu_clocks.ghz[i]);
    ensure_gpu_sub();
    CFDictionaryRef delta = take_delta(&g_gpu_sub, elapsed);
    if (!delta) return;

    CFArrayRef list = CFDictionaryGetValue(delta, CFSTR("IOReportChannels"));
    for (CFIndex i = 0; list && i < CFArrayGetCount(list); i++) {
        CFDictionaryRef channel = CFArrayGetValueAtIndex(list, i);
        CFStringRef group = IOReportChannelGetGroup(channel), name = IOReportChannelGetChannelName(channel);
        if (!group || !name) continue;
        if (CFEqual(group, CFSTR("GPU Stats"))) {
            if (!CFEqual(name, CFSTR("GPUPH"))) continue;
            // Load is the time not spent OFF. The driver's own "Device Utilization %" is reset by
            // every reader, so it reads 0 just after another monitor has looked.
            int64_t states[MAX_CLOCKS];
            s->gpu_load = ps_calc_active(states, residencies(channel, 0, MAX_CLOCKS, states));
            if (g_gpu_clocks.n < 2) continue;
            // State 0 is OFF and table entry 0 is 0 Hz; the two line up from there.
            int64_t gpu[MAX_CLOCKS];
            size_t n = residencies(channel, 1, g_gpu_clocks.n - 1, gpu);
            s->gpu_ghz = ps_calc_clock(gpu, g_gpu_clocks.ghz + 1, n);
        } else if (CFEqual(name, CFSTR("GPU Energy"))) {
            // The first two readings after subscribing split their energy unevenly.
            CFStringRef unit = IOReportChannelGetUnitLabel(channel);
            int64_t nanojoules = IOReportSimpleGetIntegerValue(channel, NULL);
            if (g_gpu_sub.deltas > 2 && nanojoules >= 0 && unit && CFStringHasPrefix(unit, CFSTR("nJ")))
                s->gpu_watts = (double)nanojoules / 1e9 / elapsed;
        }
    }
    CFRelease(delta);
}

// ---- SMC temperatures ----

typedef struct {
    uint32_t key;
    struct { uint8_t major, minor, build, reserved; uint16_t release; } version;
    struct { uint16_t version, length; uint32_t cpu, gpu, memory; } limits;
    struct { uint32_t size, type; uint8_t attributes; } info;
    uint8_t result, status, command;
    uint32_t index;
    uint8_t bytes[32];
} smc_message;

enum { SMC_CALL = 2, SMC_READ = 5, SMC_KEY_AT = 8, SMC_INFO = 9, MAX_TEMPS = 256 };
typedef struct { uint32_t key, size; bool gpu; } smc_sensor;

static io_connect_t g_smc;
static smc_sensor g_temps[MAX_TEMPS];
static size_t g_temp_count;
static bool g_smc_loaded;

static bool smc_call(const smc_message *in, smc_message *out) {
    size_t size = sizeof *out;
    return IOConnectCallStructMethod(g_smc, SMC_CALL, in, sizeof *in, out, &size) == KERN_SUCCESS && out->result == 0;
}

static void ensure_smc(void) {
    if (g_smc_loaded) return;
    g_smc_loaded = true;
    io_service_t service = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("AppleSMC"));
    if (!service) return;
    kern_return_t kr = IOServiceOpen(service, mach_task_self(), 0, &g_smc);
    IOObjectRelease(service);
    if (kr) { g_smc = 0; return; }

    smc_message in = { .key = '#KEY', .command = SMC_READ, .info.size = 4 }, out;
    if (!smc_call(&in, &out)) return;
    uint32_t count = (uint32_t)out.bytes[0] << 24 | (uint32_t)out.bytes[1] << 16 | (uint32_t)out.bytes[2] << 8 | out.bytes[3];
    for (uint32_t i = 0; i < count && g_temp_count < MAX_TEMPS; i++) {
        in = (smc_message){ .command = SMC_KEY_AT, .index = i };
        if (!smc_call(&in, &out)) continue;
        uint32_t key = out.key, prefix = key >> 16;
        bool gpu = prefix == 'Tg';
        if (!gpu && prefix != 'Tp' && prefix != 'Te') continue;
        in = (smc_message){ .key = key, .command = SMC_INFO };
        if (!smc_call(&in, &out) || out.info.type != 'flt ') continue;
        g_temps[g_temp_count++] = (smc_sensor){ key, out.info.size, gpu };
    }
}

void ps_sensors_sample_temperatures(ps_snapshot *s, uint32_t groups) {
    bool want_cpu = (groups & PS_GROUP_CPU_SENSORS) != 0;
    bool want_gpu = (groups & PS_GROUP_GPU) != 0;
    if (!want_cpu && !want_gpu) return;
    ensure_smc();
    float cpu[MAX_TEMPS], gpu[MAX_TEMPS];
    size_t cpus = 0, gpus = 0;
    for (size_t i = 0; i < g_temp_count; i++) {
        if (g_temps[i].gpu ? !want_gpu : !want_cpu) continue;
        smc_message in = { .key = g_temps[i].key, .command = SMC_READ, .info.size = g_temps[i].size }, out;
        if (!smc_call(&in, &out)) continue;
        memcpy(g_temps[i].gpu ? &gpu[gpus++] : &cpu[cpus++], out.bytes, sizeof(float));
    }
    if (want_cpu) s->cpu_temp_c = ps_calc_temperature(cpu, cpus);
    if (want_gpu) s->gpu_temp_c = ps_calc_temperature(gpu, gpus);
}

// ---- CPU ticks ----

typedef struct { uint64_t user, system, idle; } core_ticks;

static core_ticks g_ticks[PS_MAX_CORES];
static uint32_t g_tick_cores;
static bool g_is_e[PS_MAX_CORES];
static bool g_cores_loaded;

static void ensure_cores(void) {
    if (g_cores_loaded) return;
    g_cores_loaded = true;
    io_iterator_t it;
    if (IOServiceGetMatchingServices(kIOMainPortDefault, IOServiceMatching("IOPlatformDevice"), &it)) return;
    for (io_object_t o; (o = IOIteratorNext(it)); IOObjectRelease(o)) {
        CFDataRef type = IORegistryEntryCreateCFProperty(o, CFSTR("cluster-type"), NULL, 0);
        CFNumberRef id = IORegistryEntryCreateCFProperty(o, CFSTR("logical-cpu-id"), NULL, 0);
        int cpu = -1;
        if (id && CFGetTypeID(id) == CFNumberGetTypeID()) CFNumberGetValue(id, kCFNumberIntType, &cpu);
        if (type && CFGetTypeID(type) == CFDataGetTypeID() && CFDataGetLength(type) > 0 && cpu >= 0 && cpu < PS_MAX_CORES)
            g_is_e[cpu] = CFDataGetBytePtr(type)[0] == 'E';
        if (type) CFRelease(type);
        if (id) CFRelease(id);
    }
    IOObjectRelease(it);
}

static void sample_cores(ps_snapshot *s) {
    ensure_cores();
    s->user = s->system = s->e_load = s->p_load = NAN;
    s->core_count = s->e_count = 0;
    natural_t count;
    processor_cpu_load_info_t info;
    mach_msg_type_number_t words;
    static mach_port_t host;
    if (!host) host = mach_host_self();
    if (host_processor_info(host, PROCESSOR_CPU_LOAD_INFO, &count, (processor_info_array_t *)&info, &words)) return;
    if (count > PS_MAX_CORES) count = PS_MAX_CORES;

    double user = 0, system = 0, total = 0, load[PS_MAX_CORES];
    for (natural_t i = 0; i < count; i++) {
        const unsigned *t = info[i].cpu_ticks;
        core_ticks now = { (uint64_t)t[CPU_STATE_USER] + t[CPU_STATE_NICE], t[CPU_STATE_SYSTEM], t[CPU_STATE_IDLE] };
        // The kernel's counters are 32-bit and wrap, so difference them at that width.
        double u = (uint32_t)(now.user - g_ticks[i].user), y = (uint32_t)(now.system - g_ticks[i].system);
        double all = u + y + (uint32_t)(now.idle - g_ticks[i].idle);
        load[i] = all > 0 ? (u + y) / all : NAN;
        user += u; system += y; total += all;
        g_ticks[i] = now;
    }
    vm_deallocate(mach_task_self(), (vm_address_t)info, words * sizeof(integer_t));

    bool first = g_tick_cores != count;
    g_tick_cores = count;
    if (first || !(total > 0)) return;
    s->user = user / total;
    s->system = system / total;
    double sum[2] = { 0, 0 };
    for (int e = 1; e >= 0; e--) {
        uint32_t n = 0;
        for (natural_t i = 0; i < count; i++) {
            if (g_is_e[i] != (bool)e) continue;
            s->cores[s->core_count++] = load[i];
            sum[e] += load[i];
            n++;
        }
        if (e) s->e_count = n;
        if (n) *(e ? &s->e_load : &s->p_load) = sum[e] / n;
    }
}

// ---- Load and uptime ----

static void sample_load(ps_snapshot *s) {
    if (getloadavg(s->load, 3) != 3) s->load[0] = s->load[1] = s->load[2] = NAN;
}

static void sample_uptime(ps_snapshot *s) {
    struct timeval boot, now;
    size_t size = sizeof boot;
    s->uptime_s = NAN;
    if (!sysctlbyname("kern.boottime", &boot, &size, NULL, 0) && !gettimeofday(&now, NULL))
        s->uptime_s = (double)(now.tv_sec - boot.tv_sec);
}

void ps_sensors_sample(ps_snapshot *s, double elapsed, uint32_t groups) {
    if (groups & PS_GROUP_CPU_TICKS) {
        sample_cores(s);
    } else {
        g_tick_cores = 0;
        s->user = s->system = s->e_load = s->p_load = NAN;
        s->core_count = s->e_count = 0;
    }

    if (groups & PS_GROUP_CPU_SENSORS) {
        sample_cpu_ioreport(s, elapsed);
    } else {
        close_sub(&g_cpu_sub);
        s->cpu_ghz = s->cpu_temp_c = NAN;
    }

    if (groups & PS_GROUP_GPU) {
        sample_gpu_ioreport(s, elapsed);
    } else {
        close_sub(&g_gpu_sub);
        s->gpu_load = s->gpu_watts = s->gpu_ghz = s->gpu_max_ghz = s->gpu_temp_c = NAN;
    }

    if (groups & PS_GROUP_LOAD) {
        sample_load(s);
    } else {
        s->load[0] = s->load[1] = s->load[2] = NAN;
    }

    if (groups & PS_GROUP_UPTIME) {
        sample_uptime(s);
    } else {
        s->uptime_s = NAN;
    }
}

void ps_sensors_close(void) {
    close_sub(&g_cpu_sub);
    close_sub(&g_gpu_sub);
    if (g_smc) IOServiceClose(g_smc);
    g_smc = 0;
    g_temp_count = 0;
    g_tick_cores = 0;
    g_clocks_loaded = false;
    g_smc_loaded = false;
    g_cores_loaded = false;
    g_e_clocks.n = g_p_clocks.n = g_gpu_clocks.n = 0;
}
