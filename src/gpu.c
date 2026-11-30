/* See LICENSE file for copyright and license details. */

#define _POSIX_C_SOURCE 200809L

#include <dirent.h>
#include <dlfcn.h>
#include <glob.h>
#include <stdio.h>
#include <string.h>

#include "gpu.h"
#include "utils.h"

/* Overridable so the test build can use a fake sysfs tree and a fake NVML. */
#ifndef SYSFS
#define SYSFS "/sys"
#endif

#ifndef NVML_LIB
#define NVML_LIB "libnvidia-ml.so.1"
#endif

#define PCI_DEVICES SYSFS "/bus/pci/devices"

/* The few NVML declarations used, so that neither nvml.h nor the NVIDIA
 * driver is needed to build, and the program runs without them.
 */
typedef int nvmlReturn_t;
typedef struct nvmlDevice_st *nvmlDevice_t;

enum {
	NVML_SUCCESS = 0,
	NVML_ERROR_INVALID_ARGUMENT = 2,
	NVML_ERROR_NOT_SUPPORTED = 3,
	NVML_ERROR_NO_PERMISSION = 4,
};

enum {
	NVML_CLOCK_GRAPHICS = 0,
	NVML_CLOCK_MEM = 2,
};

static nvmlReturn_t (*nvml_init)(void);
static nvmlReturn_t (*nvml_shutdown)(void);
static nvmlReturn_t (*nvml_by_bus)(const char *, nvmlDevice_t *);
static nvmlReturn_t (*nvml_max_clock)(nvmlDevice_t, int, unsigned *);
static nvmlReturn_t (*nvml_cur_clock)(nvmlDevice_t, int, unsigned *);
static nvmlReturn_t (*nvml_lock_core)(nvmlDevice_t, unsigned, unsigned);
static nvmlReturn_t (*nvml_reset_core)(nvmlDevice_t);
static nvmlReturn_t (*nvml_lock_mem)(nvmlDevice_t, unsigned, unsigned);
static nvmlReturn_t (*nvml_reset_mem)(nvmlDevice_t);
static const char  *(*nvml_strerror)(nvmlReturn_t);

static void *lib;
static nvmlDevice_t dev;

static const char *
domain(GpuClock c)
{
	return c == GPU_MEM ? "memory" : "core";
}

static int
type(GpuClock c)
{
	return c == GPU_MEM ? NVML_CLOCK_MEM : NVML_CLOCK_GRAPHICS;
}

static int
fail(nvmlReturn_t r, GpuClock c, char *err, size_t errsz)
{
	switch (r) {
	case NVML_ERROR_NOT_SUPPORTED:
		snprintf(err, errsz, "this GPU or driver cannot lock the %s clock", domain(c));
		break;
	case NVML_ERROR_NO_PERMISSION:
		snprintf(err, errsz, "locking the %s clock needs root", domain(c));
		break;
	case NVML_ERROR_INVALID_ARGUMENT:
		snprintf(err, errsz, "the %s clock range is outside what this GPU supports",
		         domain(c));
		break;
	default:
		snprintf(err, errsz, "%s clock: %s", domain(c), nvml_strerror(r));
	}

	return -1;
}

int
gpu_find(char *slot, size_t slotsz)
{
	const struct dirent *de;
	char path[320], vendor[16], class[16];
	DIR *d;
	int found = 0;

	if (!(d = opendir(PCI_DEVICES)))
		return -1;

	while (!found && (de = readdir(d))) {
		if (de->d_name[0] == '.')
			continue;

		snprintf(path, sizeof(path), PCI_DEVICES "/%s/vendor", de->d_name);
		if (readfile(path, vendor, sizeof(vendor)) < 0 || strcmp(vendor, "0x10de") != 0)
			continue;

		/* display controller: VGA (0x0300) or 3D (0x0302) */
		snprintf(path, sizeof(path), PCI_DEVICES "/%s/class", de->d_name);
		if (readfile(path, class, sizeof(class)) < 0 || strncmp(class, "0x03", 4) != 0)
			continue;

		snprintf(slot, slotsz, "%s", de->d_name);
		found = 1;
	}
	closedir(d);

	return found ? 0 : -1;
}

int
gpu_awake(const char *slot)
{
	char path[320], st[32];

	snprintf(path, sizeof(path), PCI_DEVICES "/%s/power/runtime_status", slot);

	/* no runtime PM means it is always on */
	return readfile(path, st, sizeof(st)) < 0 || strncmp(st, "suspend", 7) != 0;
}

int
gpu_has_display(const char *slot)
{
	char pattern[320], st[32];
	int found = 0;
	glob_t g;

	snprintf(pattern, sizeof(pattern),
	         PCI_DEVICES "/%s/drm/card*/card*-*/status", slot);
	if (glob(pattern, 0, NULL, &g) != 0)
		return 0;

	for (size_t i = 0; !found && i < g.gl_pathc; i++) {
		if (strstr(g.gl_pathv[i], "-eDP-") || strstr(g.gl_pathv[i], "-LVDS-")
		    || strstr(g.gl_pathv[i], "-DSI-"))
			continue;
		found = readfile(g.gl_pathv[i], st, sizeof(st)) == 0
		        && strcmp(st, "connected") == 0;
	}
	globfree(&g);

	return found;
}

int
gpu_open(const char *slot, char *err, size_t errsz)
{
	const struct { void *fn; const char *sym; } t[] = {
		{ &nvml_init,       "nvmlInit_v2" },
		{ &nvml_shutdown,   "nvmlShutdown" },
		{ &nvml_by_bus,     "nvmlDeviceGetHandleByPciBusId_v2" },
		{ &nvml_max_clock,  "nvmlDeviceGetMaxClockInfo" },
		{ &nvml_cur_clock,  "nvmlDeviceGetClockInfo" },
		{ &nvml_lock_core,  "nvmlDeviceSetGpuLockedClocks" },
		{ &nvml_reset_core, "nvmlDeviceResetGpuLockedClocks" },
		{ &nvml_lock_mem,   "nvmlDeviceSetMemoryLockedClocks" },
		{ &nvml_reset_mem,  "nvmlDeviceResetMemoryLockedClocks" },
		{ &nvml_strerror,   "nvmlErrorString" },
	};
	nvmlReturn_t r;

	if (!(lib = dlopen(NVML_LIB, RTLD_NOW | RTLD_LOCAL))) {
		snprintf(err, errsz, "cannot load NVML (%s, from the NVIDIA driver)", NVML_LIB);
		return -1;
	}

	/* POSIX's way to store dlsym's object pointer into a function pointer */
	for (size_t i = 0; i < sizeof(t) / sizeof(*t); i++) {
		if (!(*(void **)t[i].fn = dlsym(lib, t[i].sym))) {
			snprintf(err, errsz, "%s has no %s; driver too old?", NVML_LIB, t[i].sym);
			dlclose(lib);
			lib = NULL;
			return -1;
		}
	}

	if ((r = nvml_init()) != NVML_SUCCESS) {
		snprintf(err, errsz, "NVML: %s", nvml_strerror(r));
		dlclose(lib);
		lib = NULL;
		return -1;
	}

	if ((r = nvml_by_bus(slot, &dev)) != NVML_SUCCESS) {
		snprintf(err, errsz, "NVML has no GPU at %s: %s", slot, nvml_strerror(r));
		gpu_close();
		return -1;
	}

	return 0;
}

void
gpu_close(void)
{
	if (!lib)
		return;

	nvml_shutdown();
	dlclose(lib);
	lib = NULL;
	dev = NULL;
}

int
gpu_max(GpuClock c, unsigned *mhz, char *err, size_t errsz)
{
	nvmlReturn_t r = nvml_max_clock(dev, type(c), mhz);

	if (r != NVML_SUCCESS) {
		snprintf(err, errsz, "cannot read the highest %s clock: %s", domain(c),
		         nvml_strerror(r));
		return -1;
	}

	return 0;
}

int
gpu_clock(GpuClock c, unsigned *mhz)
{
	return nvml_cur_clock(dev, type(c), mhz) == NVML_SUCCESS ? 0 : -1;
}

int
gpu_lock(GpuClock c, unsigned lo, unsigned hi, char *err, size_t errsz)
{
	nvmlReturn_t r = c == GPU_MEM ? nvml_lock_mem(dev, lo, hi) : nvml_lock_core(dev, lo, hi);

	return r == NVML_SUCCESS ? 0 : fail(r, c, err, errsz);
}

int
gpu_unlock(GpuClock c, char *err, size_t errsz)
{
	nvmlReturn_t r = c == GPU_MEM ? nvml_reset_mem(dev) : nvml_reset_core(dev);

	return r == NVML_SUCCESS ? 0 : fail(r, c, err, errsz);
}
