// The arithmetic, free of system calls so fixtures can test it.
#pragma once
#include <stddef.h>
#include <stdint.h>

// (now - before) / capacity. NaN when the counter went backwards or capacity is not positive.
double ps_calc_share(uint64_t before, uint64_t now, double capacity);
// Mean clock weighted by the time spent at each. 0 when no time was spent at any.
double ps_calc_clock(const int64_t *residency, const double *clocks, size_t n);
// Share of time outside state 0, 0..1. NaN if no time was recorded.
double ps_calc_active(const int64_t *residency, size_t n);
// Mean of the readings between 20 and 130 degrees C. NaN when there are none.
double ps_calc_temperature(const float *readings, size_t n);
// Writes the indexes of the largest positive shares, largest first. Returns how many.
size_t ps_calc_top(const double *shares, size_t n, uint32_t *out, size_t k);
// `ps` cumulative time ("294:07.18", "1-02:03:04") in seconds. Negative when malformed.
double ps_calc_cpu_time(const char *text);
// The outermost ".app" bundle in an executable path, or the path itself.
void ps_calc_icon_path(const char *executable, char *out, size_t out_size);
// Disk remainder for system-owned processes: total - visible, never below 0. NaN if total is NaN.
double ps_calc_disk_remainder(double total_bps, double visible_bps);
// Clamped 0..1 fraction of a volume's used bytes over its total bytes. NaN if invalid.
double ps_calc_volume_used_fraction(double used_bytes, double total_bytes);
// Last path component for a mount point ("/Users/alice/nas" -> "nas", "/" -> "/").
void ps_calc_mount_label(const char *mount_path, char *out, size_t out_size);
