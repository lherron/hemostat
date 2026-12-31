#include "calc.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

double ps_calc_share(uint64_t before, uint64_t now, double capacity) {
    if (now < before || !(capacity > 0)) return NAN;
    return (double)(now - before) / capacity;
}

double ps_calc_clock(const int64_t *residency, const double *clocks, size_t n) {
    double weighted = 0, total = 0;
    for (size_t i = 0; i < n; i++) {
        weighted += (double)residency[i] * clocks[i];
        total += (double)residency[i];
    }
    return total > 0 ? weighted / total : 0;
}

double ps_calc_active(const int64_t *residency, size_t n) {
    double total = 0;
    for (size_t i = 0; i < n; i++) total += (double)residency[i];
    return total > 0 ? 1 - (double)residency[0] / total : NAN;
}

double ps_calc_temperature(const float *readings, size_t n) {
    double sum = 0;
    size_t used = 0;
    for (size_t i = 0; i < n; i++) {
        if (readings[i] >= 20 && readings[i] <= 130) { sum += readings[i]; used++; }
    }
    return used ? sum / (double)used : NAN;
}

size_t ps_calc_top(const double *shares, size_t n, uint32_t *out, size_t k) {
    size_t found = 0;
    for (size_t i = 0; i < n; i++) {
        if (!(shares[i] > 0)) continue;
        size_t at = found;
        while (at > 0 && shares[out[at - 1]] < shares[i]) at--;
        if (at >= k) continue;
        if (found < k) found++;
        memmove(out + at + 1, out + at, (found - at - 1) * sizeof *out);
        out[at] = (uint32_t)i;
    }
    return found;
}

double ps_calc_cpu_time(const char *text) {
    double total = 0;
    for (;;) {
        char *end;
        double part = strtod(text, &end);
        if (end == text || part < 0) return -1;
        total += part;
        if (*end == '\0') return total;
        if (*end == '-') total *= 24;
        else if (*end == ':') total *= 60;
        else return -1;
        text = end + 1;
    }
}

void ps_calc_icon_path(const char *executable, char *out, size_t out_size) {
    const char *app = strstr(executable, ".app/");
    size_t len = app ? (size_t)(app - executable) + 4 : strlen(executable);
    if (len >= out_size) len = 0;
    memcpy(out, executable, len);
    out[len] = '\0';
}

double ps_calc_disk_remainder(double total_bps, double visible_bps) {
    if (isnan(total_bps) || total_bps < 0) return NAN;
    double vis = visible_bps > 0 ? visible_bps : 0;
    double rem = total_bps - vis;
    return rem > 0 ? rem : 0;
}

double ps_calc_volume_used_fraction(double used_bytes, double total_bytes) {
    if (isnan(used_bytes) || isnan(total_bytes) || !(total_bytes > 0) || used_bytes < 0) return NAN;
    double f = used_bytes / total_bytes;
    if (f < 0) return 0;
    if (f > 1) return 1;
    return f;
}

void ps_calc_mount_label(const char *mount_path, char *out, size_t out_size) {
    if (!out_size) return;
    if (!mount_path || !*mount_path) { out[0] = '\0'; return; }
    size_t end = strlen(mount_path);
    while (end > 1 && mount_path[end - 1] == '/') end--;
    if (end == 1 && mount_path[0] == '/') {
        strlcpy(out, "/", out_size);
        return;
    }
    size_t start = end;
    while (start > 0 && mount_path[start - 1] != '/') start--;
    size_t len = end - start;
    if (len >= out_size) len = out_size - 1;
    memcpy(out, mount_path + start, len);
    out[len] = '\0';
}
