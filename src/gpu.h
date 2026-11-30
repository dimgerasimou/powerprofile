/* See LICENSE file for copyright and license details. */

#ifndef POWERPROFILE_GPU_H
#define POWERPROFILE_GPU_H

#include <stddef.h>

/* NVIDIA clock domains, the two that can be locked. */
typedef enum {
	GPU_CORE = 0,
	GPU_MEM,
} GpuClock;

/*
 * Finds the NVIDIA GPU in sysfs and puts its PCI address ("0000:01:00.0")
 * in slot. Reads sysfs only, so it never wakes the GPU.
 *
 * Returns 0 if found, -1 if there is none.
 */
int gpu_find(char *slot, size_t slotsz);

/*
 * Is the GPU at slot powered? A GPU suspended by runtime PM is not, and
 * anything that opens it through the driver wakes it up.
 */
int gpu_awake(const char *slot);

/* Is a display other than a built-in panel connected to the GPU at slot? */
int gpu_has_display(const char *slot);

/*
 * Loads NVML from the NVIDIA driver at run time and opens the GPU at slot.
 * Wakes the GPU: check gpu_awake() first.
 *
 * Returns 0 on success, -1 with the reason in err.
 */
int gpu_open(const char *slot, char *err, size_t errsz);

/* Releases what gpu_open() set up. */
void gpu_close(void);

/* The highest clock the GPU supports in that domain, in MHz. */
int gpu_max(GpuClock c, unsigned *mhz, char *err, size_t errsz);

/* The current clock, in MHz. */
int gpu_clock(GpuClock c, unsigned *mhz);

/*
 * Keeps the clock within [lo, hi] MHz, or lets the driver choose again.
 * Needs root. The driver keeps a lock only while the GPU stays initialized.
 *
 * Return 0 on success, -1 with the reason in err.
 */
int gpu_lock(GpuClock c, unsigned lo, unsigned hi, char *err, size_t errsz);
int gpu_unlock(GpuClock c, char *err, size_t errsz);

#endif /* POWERPROFILE_GPU_H */
