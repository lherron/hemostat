#include "memdisk.h"
#include "calc.h"
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <mach/mach.h>
#include <math.h>
#include <stdbool.h>
#include <string.h>
#include <sys/attr.h>
#include <sys/mount.h>
#include <sys/sysctl.h>
#include <unistd.h>

// ---- Memory ----

static uint64_t g_memsize;
static bool g_mem_primed;
static uint64_t g_prev_pageins;
static uint64_t g_prev_pageouts;

static void clear_memory(ps_snapshot *s) {
    s->mem_total = s->mem_app = s->mem_wired = s->mem_compressed = s->mem_free = NAN;
    s->mem_pressure = NAN;
    s->mem_pageins_bps = s->mem_pageouts_bps = NAN;
    s->swap_used = s->swap_total = NAN;
}

static void sample_memory(ps_snapshot *s, double elapsed) {
    clear_memory(s);
    if (!g_memsize) {
        size_t len = sizeof g_memsize;
        if (sysctlbyname("hw.memsize", &g_memsize, &len, NULL, 0)) g_memsize = 0;
    }

    static mach_port_t host;
    if (!host) host = mach_host_self();
    vm_statistics64_data_t v;
    mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
    if (host_statistics64(host, HOST_VM_INFO64, (host_info64_t)&v, &count) == KERN_SUCCESS && g_memsize > 0) {
        double page = (double)vm_kernel_page_size;
        uint64_t app_pages = v.internal_page_count >= v.purgeable_count
            ? v.internal_page_count - v.purgeable_count : 0;
        s->mem_total = (double)g_memsize;
        s->mem_app = (double)app_pages * page;
        s->mem_wired = (double)v.wire_count * page;
        s->mem_compressed = (double)v.compressor_page_count * page;
        double free_b = s->mem_total - s->mem_app - s->mem_wired - s->mem_compressed;
        s->mem_free = free_b > 0 ? free_b : 0;

        if (g_mem_primed && elapsed > 0) {
            double pi = ps_calc_share(g_prev_pageins, v.pageins, elapsed);
            double po = ps_calc_share(g_prev_pageouts, v.pageouts, elapsed);
            s->mem_pageins_bps = isnan(pi) ? NAN : pi * page;
            s->mem_pageouts_bps = isnan(po) ? NAN : po * page;
        }
        g_prev_pageins = v.pageins;
        g_prev_pageouts = v.pageouts;
        g_mem_primed = true;
    }

    int level = -1;
    size_t len = sizeof level;
    if (!sysctlbyname("kern.memorystatus_level", &level, &len, NULL, 0) && level >= 0 && level <= 100) {
        s->mem_pressure = (double)(100 - level) / 100.0;
    }

    struct xsw_usage sw;
    len = sizeof sw;
    if (!sysctlbyname("vm.swapusage", &sw, &len, NULL, 0)) {
        s->swap_used = (double)sw.xsu_used;
        s->swap_total = (double)sw.xsu_total;
    }
}

// ---- Physical disk throughput ----

static bool g_disk_primed;
static uint64_t g_prev_disk_read;
static uint64_t g_prev_disk_write;

static bool is_virtual_disk(io_registry_entry_t driver) {
    bool virt = false;
    CFTypeRef proto = IORegistryEntrySearchCFProperty(
        driver, kIOServicePlane, CFSTR("Protocol Characteristics"),
        NULL, kIORegistryIterateRecursively | kIORegistryIterateParents);
    if (proto) {
        if (CFGetTypeID(proto) == CFDictionaryGetTypeID()) {
            CFTypeRef pi = CFDictionaryGetValue((CFDictionaryRef)proto, CFSTR("Physical Interconnect"));
            if (pi && CFGetTypeID(pi) == CFStringGetTypeID() && CFEqual(pi, CFSTR("Virtual Interface"))) {
                virt = true;
            }
        }
        CFRelease(proto);
    }
    if (virt) return true;

    CFTypeRef vf = IORegistryEntrySearchCFProperty(
        driver, kIOServicePlane, CFSTR("Virtual Interface"),
        NULL, kIORegistryIterateRecursively | kIORegistryIterateParents);
    if (vf) {
        if (CFGetTypeID(vf) == CFBooleanGetTypeID() && CFBooleanGetValue((CFBooleanRef)vf)) virt = true;
        CFRelease(vf);
    }
    return virt;
}

static void sample_disk_io(ps_snapshot *s, double elapsed) {
    s->disk_read_bps = s->disk_write_bps = NAN;
    io_iterator_t it;
    if (IOServiceGetMatchingServices(kIOMainPortDefault, IOServiceMatching("IOBlockStorageDriver"), &it)) return;

    uint64_t total_read = 0, total_write = 0;
    size_t physical = 0;
    for (io_object_t o; (o = IOIteratorNext(it)); IOObjectRelease(o)) {
        if (is_virtual_disk(o)) continue;
        CFTypeRef stats = IORegistryEntryCreateCFProperty(o, CFSTR("Statistics"), NULL, 0);
        if (!stats) continue;
        if (CFGetTypeID(stats) == CFDictionaryGetTypeID()) {
            int64_t r = 0, w = 0;
            CFTypeRef nr = CFDictionaryGetValue((CFDictionaryRef)stats, CFSTR("Bytes (Read)"));
            CFTypeRef nw = CFDictionaryGetValue((CFDictionaryRef)stats, CFSTR("Bytes (Write)"));
            if (nr && CFGetTypeID(nr) == CFNumberGetTypeID()) CFNumberGetValue((CFNumberRef)nr, kCFNumberSInt64Type, &r);
            if (nw && CFGetTypeID(nw) == CFNumberGetTypeID()) CFNumberGetValue((CFNumberRef)nw, kCFNumberSInt64Type, &w);
            if (r >= 0) total_read += (uint64_t)r;
            if (w >= 0) total_write += (uint64_t)w;
            physical++;
        }
        CFRelease(stats);
    }
    IOObjectRelease(it);

    if (!physical) return;
    if (g_disk_primed && elapsed > 0) {
        s->disk_read_bps = ps_calc_share(g_prev_disk_read, total_read, elapsed);
        s->disk_write_bps = ps_calc_share(g_prev_disk_write, total_write, elapsed);
    }
    g_prev_disk_read = total_read;
    g_prev_disk_write = total_write;
    g_disk_primed = true;
}

// ---- Volumes ----

static bool read_local_vol_used(const char *path, double *out_used) {
    struct attrlist al = { .bitmapcount = ATTR_BIT_MAP_COUNT, .volattr = ATTR_VOL_INFO | ATTR_VOL_SPACEUSED };
    struct __attribute__((packed)) { uint32_t len; off_t used; } buf = { 0 };
    if (getattrlist(path, &al, &buf, sizeof buf, FSOPT_NOFOLLOW) != 0 || buf.used < 0) return false;
    *out_used = (double)buf.used;
    return true;
}

static bool read_local_vol_name(const char *path, char *out, size_t out_size) {
    struct attrlist al = { .bitmapcount = ATTR_BIT_MAP_COUNT, .volattr = ATTR_VOL_INFO | ATTR_VOL_NAME };
    struct { uint32_t len; attrreference_t ref; char data[256]; } buf;
    memset(&buf, 0, sizeof buf);
    if (getattrlist(path, &al, &buf, sizeof buf, FSOPT_NOFOLLOW) != 0) return false;
    if (buf.ref.attr_dataoffset < 0 || buf.ref.attr_length == 0) return false;
    const char *base = (const char *)&buf.ref + buf.ref.attr_dataoffset;
    const char *end = (const char *)&buf + sizeof buf;
    if (base < (const char *)&buf || base >= end) return false;
    size_t max_len = (size_t)(end - base);
    size_t copy_len = buf.ref.attr_length < max_len ? buf.ref.attr_length : max_len;
    if (copy_len >= out_size) copy_len = out_size - 1;
    memcpy(out, base, copy_len);
    out[copy_len] = '\0';
    return out[0] != '\0';
}

static void add_local_volume(ps_snapshot *s, const struct statfs *fs, bool has_data_used, double data_used) {
    if (s->volume_count >= PS_MAX_VOLUMES) return;
    ps_volume *v = &s->volumes[s->volume_count++];
    memset(v, 0, sizeof *v);
    v->is_network = 0;
    v->avail_bytes = (double)fs->f_bavail * (double)fs->f_bsize;
    double total = (double)fs->f_blocks * (double)fs->f_bsize;
    double used = 0;
    if (read_local_vol_used(fs->f_mntonname, &used)) {
        if (strcmp(fs->f_mntonname, "/") == 0 && has_data_used) used += data_used;
        v->used_fraction = ps_calc_volume_used_fraction(used, total);
    } else {
        v->used_fraction = NAN;
    }
    if (!read_local_vol_name(fs->f_mntonname, v->name, sizeof v->name)) {
        ps_calc_mount_label(fs->f_mntonname, v->name, sizeof v->name);
    }
}

void ps_memdisk_sample_volumes(ps_snapshot *s) {
    s->volume_count = 0;
    struct statfs *mounts = NULL;
    int n = getmntinfo(&mounts, MNT_NOWAIT);
    if (n <= 0 || !mounts) return;

    // Locate the startup Data volume (local APFS) so `/` reports its combined usage.
    bool has_data_used = false;
    double data_used = 0;
    for (int i = 0; i < n; i++) {
        if ((mounts[i].f_flags & MNT_LOCAL) &&
            strcmp(mounts[i].f_fstypename, "apfs") == 0 &&
            strcmp(mounts[i].f_mntonname, "/System/Volumes/Data") == 0) {
            has_data_used = read_local_vol_used(mounts[i].f_mntonname, &data_used);
            break;
        }
    }

    // 1. Startup volume `/` first, if local browsable APFS.
    for (int i = 0; i < n; i++) {
        if ((mounts[i].f_flags & MNT_LOCAL) &&
            !(mounts[i].f_flags & MNT_DONTBROWSE) &&
            strcmp(mounts[i].f_fstypename, "apfs") == 0 &&
            strcmp(mounts[i].f_mntonname, "/") == 0) {
            add_local_volume(s, &mounts[i], has_data_used, data_used);
        }
    }

    // 2. Other local browsable APFS volumes.
    for (int i = 0; i < n; i++) {
        if ((mounts[i].f_flags & MNT_LOCAL) &&
            !(mounts[i].f_flags & MNT_DONTBROWSE) &&
            strcmp(mounts[i].f_fstypename, "apfs") == 0 &&
            strcmp(mounts[i].f_mntonname, "/") != 0) {
            add_local_volume(s, &mounts[i], false, 0);
        }
    }

    // 3. Mounted network volumes only. Never stat, open, list or getattrlist any network path.
    for (int i = 0; i < n && s->volume_count < PS_MAX_VOLUMES; i++) {
        if (mounts[i].f_flags & MNT_LOCAL) continue;
        if (mounts[i].f_flags & MNT_DONTBROWSE) continue;
        if (strcmp(mounts[i].f_fstypename, "autofs") == 0) continue;
        if (strcmp(mounts[i].f_fstypename, "devfs") == 0) continue;
        ps_volume *v = &s->volumes[s->volume_count++];
        memset(v, 0, sizeof *v);
        v->is_network = 1;
        double total = (double)mounts[i].f_blocks * (double)mounts[i].f_bsize;
        double bfree = (double)mounts[i].f_bfree * (double)mounts[i].f_bsize;
        v->avail_bytes = (double)mounts[i].f_bavail * (double)mounts[i].f_bsize;
        v->used_fraction = ps_calc_volume_used_fraction(total - bfree, total);
        ps_calc_mount_label(mounts[i].f_mntonname, v->name, sizeof v->name);
    }
}

void ps_memdisk_sample(ps_snapshot *s, double elapsed, uint32_t groups) {
    if (groups & PS_GROUP_MEMORY) {
        sample_memory(s, elapsed);
    } else {
        g_mem_primed = false;
        clear_memory(s);
    }

    if (groups & PS_GROUP_DISK) {
        sample_disk_io(s, elapsed);
    } else {
        g_disk_primed = false;
        s->disk_read_bps = s->disk_write_bps = NAN;
        s->volume_count = 0;
    }
}

void ps_memdisk_close(void) {
    g_mem_primed = false;
    g_disk_primed = false;
    g_prev_pageins = g_prev_pageouts = 0;
    g_prev_disk_read = g_prev_disk_write = 0;
}
