/* powerprofile
 * Copyright (c) 2026 Dimitris Gerasimou
 * Licensed under the GNU General Public License v3.
 *
 * Power profile switcher for MSI laptops. One config file, any number of
 * profiles; a profile sets CPU EPP, turbo and RAPL limits, PCIe ASPM,
 * Wi-Fi power saving, the embedded controller (through the msi-ec driver),
 * nvidia-powerd, the NVIDIA GPU's clock locks (through NVML), and the screen
 * brightness.
 *
 * Applying runs as root and never touches the display: the refresh rate is
 * set by `powerprofile watch` in the user's session, which follows the
 * profile name recorded in LAST_PATH (watch.c).
 *
 * To understand everything, start reading main().
 */

#define _POSIX_C_SOURCE 200809L

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <glob.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include "ec.h"
#include "gpu.h"
#include "ini.h"
#include "serve.h"
#include "utils.h"
#include "watch.h"

#ifndef VERSION
#define VERSION "unknown"
#endif

/* Overridable so the test build can point at a fake tree and run without
 * privileges.
 */
#ifndef SYSFS
#define SYSFS "/sys"
#endif

#ifndef REQUIRE_ROOT
#define REQUIRE_ROOT 1
#endif

/* the user's choice, one per power source, and the one a hook asks for */
#define CHOICE(ac)     ((ac) ? STATEDIR "/choice-ac" : STATEDIR "/choice-bat")
#define REQUEST_PATH   STATEDIR "/request"
#define RAPL_SAVE_PATH STATEDIR "/rapl"
#define LOCK_PATH      STATEDIR "/lock"
/* the backlight device, the brightness set here, and the one it replaced */
#define BRIGHT_PATH    STATEDIR "/brightness"

#define CPU_EPP      SYSFS "/devices/system/cpu/cpu[0-9]*/cpufreq/energy_performance_preference"
#define CPU0_EPP     SYSFS "/devices/system/cpu/cpu0/cpufreq/energy_performance_preference"
#define CPU0_DRIVER  SYSFS "/devices/system/cpu/cpu0/cpufreq/scaling_driver"
#define CPU_GOV      SYSFS "/devices/system/cpu/cpu[0-9]*/cpufreq/scaling_governor"
#define CPU0_GOV     SYSFS "/devices/system/cpu/cpu0/cpufreq/scaling_governor"
#define CPU0_GOVS    SYSFS "/devices/system/cpu/cpu0/cpufreq/scaling_available_governors"
#define CPU_EPB      SYSFS "/devices/system/cpu/cpu[0-9]*/power/energy_perf_bias"
#define CPU0_EPB     SYSFS "/devices/system/cpu/cpu0/power/energy_perf_bias"
#define PSTATE_MODE  SYSFS "/devices/system/cpu/intel_pstate/status"
#define NO_TURBO     SYSFS "/devices/system/cpu/intel_pstate/no_turbo"
#define MAX_PERF     SYSFS "/devices/system/cpu/intel_pstate/max_perf_pct"
#define ASPM         SYSFS "/module/pcie_aspm/parameters/policy"
#define BACKLIGHT    SYSFS "/class/backlight"
#define POWER_SUPPLY SYSFS "/class/power_supply"
#define NET_CLASS    SYSFS "/class/net"
#define RAPL_DOMAIN  SYSFS "/class/powercap/intel-rapl:0"
#define RAPL_PL1     RAPL_DOMAIN "/constraint_0_power_limit_uw"
#define RAPL_PL2     RAPL_DOMAIN "/constraint_1_power_limit_uw"

#define MAXPROFILES 16
#define MAXWIFI     8

/* EC attributes a profile may set, named as in the table in ec.c. */
#define NEC 7
static const char *const ec_keys[NEC] = {
	"shift_mode", "fan_mode", "cooler_boost", "super_battery",
	"charge_start", "charge_end", "kbd_backlight",
};

typedef enum {
	STATUS = 0,
	LIST,
	AUTO,
	PROFILE,
	RESET,
	REQUEST,
	RELEASE,
	WATCH,
	SERVE,
} Action;

enum {
	OPT_DRYRUN = 1000,
	OPT_CONFIG,
	OPT_ONCE,
	OPT_OUTPUT,
	OPT_EXEC,
	OPT_PORCELAIN,
	OPT_VERBOSE,
	OPT_VERSION,
	OPT_HELP,
};

typedef struct {
	Action a;
	const char *cmd;     /* as given */
	const char *profile; /* set, request or release */
	const char *config;  /* --config */
	const char *output;  /* watch --output */
	const char *exec;    /* watch --exec */
	int once;            /* watch --once */
	int porcelain;       /* status --porcelain */
} Options;

static const struct {
	const char *name;
	Action a;
	int arg;
} commands[] = {
	{ "status",  STATUS,  0 },
	{ "list",    LIST,    0 },
	{ "auto",    AUTO,    0 },
	{ "set",     PROFILE, 1 },
	{ "reset",   RESET,   0 },
	{ "request", REQUEST, 1 },
	{ "release", RELEASE, 1 },
	{ "watch",   WATCH,   0 },
	{ "serve",   SERVE,   0 }, /* for the socket unit */
};

typedef struct {
	char name[32];
	char epp[32];
	char governor[32];
	char epb[24];
	char aspm[32];
	char turbo[8];
	char max_perf[8];
	char pl1[16];            /* watts, empty = firmware default */
	char pl2[16];
	char nvidia_powerd[8];
	char clocks_without_display[8];
	char gpu_clock[24];      /* "auto", "MHZ" or "MIN-MAX", MAX may be "max" */
	char mem_clock[24];
	char wifi_powersave[8];
	char brightness[8];      /* % of max */
	char refresh[16];        /* read by watch, ignored here */
	char only[8];            /* "ac", "bat" or empty */
	char run[256];           /* extra shell command, run as root */
	char ec[NEC][32];        /* values for ec_keys, empty = leave alone */
} Profile;

typedef enum {
	F_STR = 0,
	F_ONOFF,
	F_INT,
	F_NUM,
	F_ENUM,
	F_CLOCK,
} Kind;

typedef struct {
	const char *key;
	size_t off, len;              /* where the value lives in a Profile */
	Kind kind;
	long min, max;                /* F_INT bounds, inclusive */
	const char *const *values;    /* F_ENUM words, F_NUM keywords */
} Field;

static const char *const epp_values[]       = { "performance", "balance_performance",
                                                "balance_power", "power", NULL };
static const char *const epb_values[]       = { "performance", "balance-performance", "normal",
                                                "balance-power", "power", NULL };
static const char *const aspm_values[]      = { "default", "powersave", "powersupersave", NULL };
static const char *const only_values[]      = { "ac", "bat", NULL };
static const char *const refresh_keywords[] = { "max", "min", NULL };

#define FIELD(k, m, kind, lo, hi, v) \
	{ k, offsetof(Profile, m), sizeof(((Profile *)0)->m), kind, lo, hi, v }

static const Field fields[] = {
	FIELD("epp",            epp,            F_ENUM,  0,   0, epp_values),
	FIELD("governor",       governor,       F_STR,   0,   0, NULL),
	FIELD("epb",            epb,            F_ENUM,  0,   0, epb_values),
	FIELD("aspm",           aspm,           F_ENUM,  0,   0, aspm_values),
	FIELD("turbo",          turbo,          F_ONOFF, 0,   0, NULL),
	FIELD("max_perf",       max_perf,       F_INT,   1, 100, NULL),
	FIELD("pl1",            pl1,            F_NUM,   0,   0, NULL),
	FIELD("pl2",            pl2,            F_NUM,   0,   0, NULL),
	FIELD("nvidia_powerd",  nvidia_powerd,  F_ONOFF, 0,   0, NULL),
	FIELD("gpu_clock",      gpu_clock,      F_CLOCK, 0,   0, NULL),
	FIELD("mem_clock",      mem_clock,      F_CLOCK, 0,   0, NULL),
	FIELD("wifi_powersave", wifi_powersave, F_ONOFF, 0,   0, NULL),
	FIELD("brightness",     brightness,     F_INT,   1, 100, NULL),
	FIELD("refresh",        refresh,        F_NUM,   0,   0, refresh_keywords),
	FIELD("only",           only,           F_ENUM,  0,   0, only_values),
	FIELD("clocks_without_display", clocks_without_display, F_ONOFF, 0, 0, NULL),
	FIELD("run",            run,            F_STR,   0,   0, NULL),
};

static Profile profiles[MAXPROFILES];
static Profile defaults; /* the [default] section, inherited by every profile */
static Profile *cur;     /* the section being read */
static int nprof, have_defaults;
static char backlight[64];
/* The profiles `auto` applies. The defaults are the names this program
 * always used, so a config that never mentions them keeps working. */
static char on_battery[32] = "bat";
static char on_ac[32]      = "ac";
static int dry;

static int         in_list(const char *const *list, const char *word);
static void        join_list(const char *const *list, char *buf, size_t bufsz);
static int         clock_range(const char *val, unsigned *lo, unsigned *hi);
static int         field_check(const Field *f, const char *val, char *err, size_t errsz);
static void        setstr(char *dst, size_t len, const char *key, const char *val);
static const Profile *find(const char *name);
static int         conf_cb(void *user, const char *sec, const char *key, const char *val);
static void        inherit(Profile *p);
static void        load(const char *path);
static int         wr(const char *path, const char *val);
static void        run_shell(const char *cmd);
static int         run_argv(char *const argv[], char *out, size_t outsz);
static void        show_argv(char *const argv[]);
static int         ac_online(void);
static void        save(const char *path, const char *val);
static int         fits(const Profile *p, int ac);
static int         usable(const char *name, int ac);
static void        take_lock(void);
static void        load_name(const char *path, char *buf, size_t bufsz);
static void        rapl_defaults(char *pl1, char *pl2);
static const char *limit(const char *watts, const char *def, char *buf, size_t bufsz);
static int         backlight_dev(char *dev, size_t devsz, long *max);
static void        apply_brightness(const char *pct);
static int         word_in(const char *list, const char *word);
static size_t      wr_glob(const char *pattern, const char *val);
static void        apply_cpu(const Profile *p);
static void        apply_rapl(const Profile *p);
static void        apply_ec(const Profile *p);
static void        apply_gpu(const Profile *p);
static void        nm_uuid(const char *list, const char *ifname, char *uuid, size_t uuidsz);
static void        apply_wifi(int on);
static void        apply(const Profile *p, int first);
static int         action_status(int porcelain);
static int         action_list(void);
static int         action_apply(const Options *o);
static int         action_serve(void);
static int         remote_needed(void);
static void        usage(void);
static void        options_parse(Options *o, int argc, char *argv[]);

static int
in_list(const char *const *list, const char *word)
{
	if (!list)
		return 0;

	for (; *list; list++)
		if (strcmp(*list, word) == 0)
			return 1;

	return 0;
}

static void
join_list(const char *const *list, char *buf, size_t bufsz)
{
	size_t off = 0;

	buf[0] = '\0';
	for (; *list; list++) {
		int n = snprintf(buf + off, bufsz - off, "%s%s", off ? ", " : "", *list);

		if (n < 0 || (size_t)n >= bufsz - off)
			break;
		off += (size_t)n;
	}
}

/* Parses a clock lock, "MHZ" or "MIN-MAX", into lo and hi; hi is 0 for a
 * MAX of "max", which only the GPU can tell. Returns -1 if malformed.
 */
static int
clock_range(const char *val, unsigned *lo, unsigned *hi)
{
	unsigned long a, b;
	char *end;

	if (!isdigit((unsigned char)val[0]))
		return -1;

	errno = 0;
	a = strtoul(val, &end, 10);
	if (errno != 0 || a == 0 || a > 100000)
		return -1;

	if (*end == '\0') {
		b = a;
	} else if (*end != '-') {
		return -1;
	} else if (strcmp(end + 1, "max") == 0) {
		b = 0;
	} else {
		const char *h = end + 1;

		if (!isdigit((unsigned char)h[0]))
			return -1;
		b = strtoul(h, &end, 10);
		if (errno != 0 || *end != '\0' || b < a || b > 100000)
			return -1;
	}

	*lo = (unsigned)a;
	*hi = (unsigned)b;
	return 0;
}

/* Checks a config value against what its key accepts. Returns 0 if fine,
 * -1 with an explanation in err.
 */
static int
field_check(const Field *f, const char *val, char *err, size_t errsz)
{
	char *end;
	long l;
	double d;
	unsigned lo, hi;

	switch (f->kind) {
	case F_ONOFF:
		if (strcmp(val, "on") != 0 && strcmp(val, "off") != 0) {
			snprintf(err, errsz, "takes on or off, not \"%s\"", val);
			return -1;
		}
		break;

	case F_INT:
		errno = 0;
		l = strtol(val, &end, 10);
		if (errno != 0 || end == val || *end != '\0' || l < f->min || l > f->max) {
			snprintf(err, errsz, "takes an integer in [%ld, %ld], not \"%s\"",
			         f->min, f->max, val);
			return -1;
		}
		break;

	case F_NUM:
		if (in_list(f->values, val))
			break;
		d = strtod(val, &end);
		if (end == val || *end != '\0' || d <= 0) {
			char words[64] = "";

			if (f->values)
				join_list(f->values, words, sizeof(words));
			snprintf(err, errsz, "takes a positive number%s%s, not \"%s\"",
			         f->values ? " or " : "", words, val);
			return -1;
		}
		break;

	case F_ENUM:
		if (!in_list(f->values, val)) {
			char words[128];

			join_list(f->values, words, sizeof(words));
			snprintf(err, errsz, "takes one of %s, not \"%s\"", words, val);
			return -1;
		}
		break;

	case F_CLOCK:
		if (strcmp(val, "auto") != 0 && clock_range(val, &lo, &hi) < 0) {
			snprintf(err, errsz, "takes auto, a clock in MHz, or MIN-MAX with MAX "
			         "a clock or max, not \"%s\"", val);
			return -1;
		}
		break;

	case F_STR:
		break;
	}

	return 0;
}

static void
setstr(char *dst, size_t len, const char *key, const char *val)
{
	int n = snprintf(dst, len, "%s", val);

	if (n < 0 || (size_t)n >= len)
		warn("value of \"%s\" is too long, truncated", key);
}

static const Profile *
find(const char *name)
{
	for (int i = 0; i < nprof; i++)
		if (strcmp(profiles[i].name, name) == 0)
			return &profiles[i];

	return NULL;
}

static int
conf_cb(void *user, const char *sec, const char *key, const char *val)
{
	char err[192];

	(void)user;

	if (!key) { /* section header */
		if (strcmp(sec, "default") == 0) {
			if (have_defaults) {
				warn("cannot use section [default] twice");
				return INI_ERROR;
			}
			have_defaults = 1;
			cur = &defaults;
			return INI_OK;
		}

		if (!sec[0] || nprof == MAXPROFILES || find(sec)) {
			warn("cannot use section [%s]", sec);
			return INI_ERROR;
		}
		setstr(profiles[nprof].name, sizeof(profiles[nprof].name), "section", sec);
		cur = &profiles[nprof++];
		return INI_OK;
	}

	if (!sec[0]) { /* before the first section: global settings */
		if (strcmp(key, "backlight") == 0)
			setstr(backlight, sizeof(backlight), key, val);
		else if (strcmp(key, "on_battery") == 0)
			setstr(on_battery, sizeof(on_battery), key, val);
		else if (strcmp(key, "on_ac") == 0)
			setstr(on_ac, sizeof(on_ac), key, val);
		else
			return INI_UNKNOWN;
		return INI_OK;
	}

	for (size_t i = 0; i < sizeof(fields) / sizeof(*fields); i++) {
		if (strcmp(key, fields[i].key) != 0)
			continue;
		if (cur == &defaults && strcmp(key, "only") == 0) {
			warn("[default] cannot set only: it would restrict every profile");
			return INI_ERROR;
		}
		if (field_check(&fields[i], val, err, sizeof(err)) < 0) {
			warn("[%s] %s %s", sec, key, err);
			return INI_ERROR;
		}
		setstr((char *)cur + fields[i].off, fields[i].len, key, val);
		return INI_OK;
	}

	/* EC values depend on the firmware; they are checked when applied. */
	for (size_t i = 0; i < NEC; i++) {
		if (ec_keys[i] && strcmp(key, ec_keys[i]) == 0) {
			setstr(cur->ec[i], sizeof(cur->ec[i]), key, val);
			return INI_OK;
		}
	}

	return INI_UNKNOWN;
}

/* Fills every setting the profile leaves out from [default], so that
 * switching profiles always sets the same things: a toggle one profile
 * turns on is turned off again by the next, unless nothing names it at all.
 * `only` is never inherited.
 */
static void
inherit(Profile *p)
{
	for (size_t i = 0; i < sizeof(fields) / sizeof(*fields); i++) {
		char *dst = (char *)p + fields[i].off;
		const char *src = (const char *)&defaults + fields[i].off;

		if (strcmp(fields[i].key, "only") == 0 || dst[0] || !src[0])
			continue;
		snprintf(dst, fields[i].len, "%s", src);
	}

	for (size_t i = 0; i < NEC; i++)
		if (!p->ec[i][0])
			snprintf(p->ec[i], sizeof(p->ec[i]), "%s", defaults.ec[i]);
}

static void
load(const char *path)
{
	FILE *f;
	struct stat st;

	if (!(f = fopen(path, "r")))
		die("%s:", path);

	/* As root, refuse a config anybody else could have edited: `run =`
	 * executes as root.
	 */
	if (geteuid() == 0 && (fstat(fileno(f), &st) < 0 || st.st_uid != 0
	    || (st.st_mode & (S_IWGRP | S_IWOTH))))
		die("%s must be owned by root and not writable by others", path);

	if (ini_parse(f, path, conf_cb, NULL, 0) < 0)
		die("%s: malformed config", path);
	fclose(f);

	if (!find(on_battery))
		die("%s: on_battery is \"%s\", but there is no [%s] section",
		    path, on_battery, on_battery);
	if (!find(on_ac))
		die("%s: on_ac is \"%s\", but there is no [%s] section",
		    path, on_ac, on_ac);

	for (int i = 0; i < nprof; i++)
		inherit(&profiles[i]);
}

static int
wr(const char *path, const char *val)
{
	FILE *f;
	int err;

	if (!val || !*val)
		return 0;

	if (dry) {
		printf("would write \"%s\" to %s\n", val, path);
		return 0;
	}

	if (!(f = fopen(path, "w"))) {
		err = errno;
		warn("%s:", path);
		errno = err;
		return -1;
	}

	fputs(val, f);
	if (fclose(f) == EOF) { /* sysfs reports write errors on flush */
		err = errno;
		warn("%s:", path);
		errno = err;
		return -1;
	}

	vinfo("wrote \"%s\" to %s", val, path);
	return 0;
}

static void
run_shell(const char *cmd)
{
	if (!*cmd)
		return;

	if (dry) {
		printf("would run: %s\n", cmd);
		return;
	}

	vinfo("running: %s", cmd);
	if (system(cmd) != 0)
		warn("command failed: %s", cmd);
}

/* Runs argv without a shell. With out set, its stdout is collected there.
 * Returns the exit status, or -1 if it could not be run at all.
 */
static int
run_argv(char *const argv[], char *out, size_t outsz)
{
	int fd[2], st;
	size_t len = 0;
	ssize_t r;
	pid_t pid;

	if (out && pipe(fd) < 0)
		return -1;

	if ((pid = fork()) < 0) {
		if (out) {
			close(fd[0]);
			close(fd[1]);
		}
		return -1;
	}

	if (pid == 0) {
		if (out) {
			dup2(fd[1], STDOUT_FILENO);
			close(fd[0]);
			close(fd[1]);
		}
		execvp(argv[0], argv);
		_exit(127);
	}

	if (out) {
		close(fd[1]);
		while (len < outsz - 1 && (r = read(fd[0], out + len, outsz - 1 - len)) > 0)
			len += (size_t)r;
		out[len] = '\0';
		close(fd[0]);
	}

	if (waitpid(pid, &st, 0) < 0 || !WIFEXITED(st))
		return -1;

	return WEXITSTATUS(st);
}

static void
show_argv(char *const argv[])
{
	printf("would run:");
	for (int i = 0; argv[i]; i++)
		printf(" %s", argv[i]);
	putchar('\n');
}

static int
ac_online(void)
{
	DIR *d;
	const struct dirent *de;
	char path[512], buf[32];
	int online = 0;

	if (!(d = opendir(POWER_SUPPLY)))
		return 0;

	while (!online && (de = readdir(d))) {
		if (de->d_name[0] == '.')
			continue;

		snprintf(path, sizeof(path), POWER_SUPPLY "/%s/type", de->d_name);
		if (readfile(path, buf, sizeof(buf)) < 0 || strcmp(buf, "Mains") != 0)
			continue;

		snprintf(path, sizeof(path), POWER_SUPPLY "/%s/online", de->d_name);
		online = readfile(path, buf, sizeof(buf)) == 0 && strcmp(buf, "1") == 0;
	}
	closedir(d);

	return online;
}

/* Writes val to a state file, or removes the file if val is NULL. */
static void
save(const char *path, const char *val)
{
	FILE *f;

	if (dry)
		return;

	if (!val) {
		unlink(path);
		return;
	}

	if ((f = fopen(path, "w"))) {
		fputs(val, f);
		fclose(f);
		chmod(path, 0644); /* watch reads it as a normal user */
	}
}

/* Does the profile's `only =` match the current power source? */
static int
fits(const Profile *p, int ac)
{
	if (strcmp(p->only, "ac") == 0)
		return ac;
	if (strcmp(p->only, "bat") == 0)
		return !ac;

	return 1;
}

/* Does name exist and fit the power source? */
static int
usable(const char *name, int ac)
{
	const Profile *p = find(name);

	return p && fits(p, ac);
}

/* Serializes runs: boot, udev and the user can start one at the same time.
 * Held until exit; close-on-exec so that nothing run = starts inherits it.
 */
static void
take_lock(void)
{
	int fd = open(LOCK_PATH, O_RDWR | O_CREAT | O_CLOEXEC, 0600);

	if (fd < 0 || flock(fd, LOCK_EX) < 0)
		die("%s:", LOCK_PATH);
}

/* The firmware RAPL limits, captured the first time this runs after boot so
 * that an empty pl1/pl2 can restore them. pl1 and pl2 need 32 bytes each.
 */
static void
rapl_defaults(char *pl1, char *pl2)
{
	FILE *f;

	pl1[0] = pl2[0] = '\0';

	if ((f = fopen(RAPL_SAVE_PATH, "r"))) {
		if (fscanf(f, "%31s %31s", pl1, pl2) != 2)
			pl1[0] = pl2[0] = '\0';
		fclose(f);
		return;
	}

	readfile(RAPL_PL1, pl1, 32);
	readfile(RAPL_PL2, pl2, 32);

	if (!dry && pl1[0] && pl2[0] && (f = fopen(RAPL_SAVE_PATH, "w"))) {
		fprintf(f, "%s %s\n", pl1, pl2);
		fclose(f);
	}
}

/* Watts as microwatts in buf, or def if watts is empty. */
static const char *
limit(const char *watts, const char *def, char *buf, size_t bufsz)
{
	if (!*watts)
		return def;

	snprintf(buf, bufsz, "%.0f", strtod(watts, NULL) * 1e6);
	return buf;
}

/* The backlight device and its max_brightness. */
static int
backlight_dev(char *dev, size_t devsz, long *max)
{
	char path[320], buf[32];
	const struct dirent *de;
	DIR *d;

	snprintf(dev, devsz, "%s", backlight);

	/* No `backlight =` in the config: take the first device. */
	if (!dev[0] && (d = opendir(BACKLIGHT))) {
		while ((de = readdir(d))) {
			if (de->d_name[0] == '.')
				continue;
			snprintf(dev, devsz, "%s", de->d_name);
			break;
		}
		closedir(d);
	}

	if (!dev[0]) {
		warn("no backlight device found");
		return -1;
	}

	snprintf(path, sizeof(path), BACKLIGHT "/%s/max_brightness", dev);
	if (readfile(path, buf, sizeof(buf)) < 0 || (*max = atol(buf)) <= 0) {
		warn("cannot read %s", path);
		return -1;
	}

	return 0;
}

/* Dims to `pct` if brighter, remembering the value it replaced; NULL puts
 * that back, if the screen is still at the value set here. A brightness
 * changed since, with the keys or otherwise, wins.
 */
static void
apply_brightness(const char *pct)
{
	char dev[256], sdev[256], path[320], buf[32], val[32], rec[320];
	long max, now, want, set = 0, saved = 0;
	int ours;

	if (backlight_dev(dev, sizeof(dev), &max) < 0)
		return;

	snprintf(path, sizeof(path), BACKLIGHT "/%s/brightness", dev);
	if (readfile(path, buf, sizeof(buf)) < 0) {
		warn("cannot read %s", path);
		return;
	}
	now = atol(buf);

	ours = readfile(BRIGHT_PATH, rec, sizeof(rec)) == 0
	       && sscanf(rec, "%255s %ld %ld", sdev, &set, &saved) == 3
	       && strcmp(sdev, dev) == 0 && now == set;

	if (!pct) {
		if (ours) {
			vinfo("brightness: putting back %ld", saved);
			snprintf(val, sizeof(val), "%ld", saved);
			wr(path, val);
		}
		save(BRIGHT_PATH, NULL);
		return;
	}

	if ((want = max * atol(pct) / 100) < 1)
		want = 1;
	if (!ours)
		saved = now;

	if (now > want) {
		snprintf(val, sizeof(val), "%ld", want);
		wr(path, val);
		snprintf(rec, sizeof(rec), "%s %ld %ld", dev, want, saved);
		save(BRIGHT_PATH, rec);
	} else {
		vinfo("brightness: %ld is already at most %s%%", now, pct);
		if (!ours)
			save(BRIGHT_PATH, NULL);
	}
}

/* Is `word` one of the whitespace-separated words of `list`? */
static int
word_in(const char *list, const char *word)
{
	size_t len = strlen(word);

	while (*list) {
		size_t n;

		list += strspn(list, " \t");
		n = strcspn(list, " \t");
		if (n == len && strncmp(list, word, n) == 0)
			return 1;
		list += n;
	}

	return 0;
}

/* Writes val to every file matching pattern. Returns how many matched. */
static size_t
wr_glob(const char *pattern, const char *val)
{
	glob_t g;
	size_t n;

	if (glob(pattern, 0, NULL, &g) != 0)
		return 0;

	for (size_t i = 0; i < g.gl_pathc; i++)
		wr(g.gl_pathv[i], val);

	n = g.gl_pathc;
	globfree(&g);

	return n;
}

/* CPU frequency policy. Which knob exists depends on the cpufreq driver:
 * epp only with HWP (Intel Speed Shift), which also makes intel_pstate
 * default to active mode; without it the driver is intel_cpufreq (passive),
 * where the governor and the older energy performance bias (epb) are what
 * there is. `status` shows which one this machine has.
 */
static void
apply_cpu(const Profile *p)
{
	char drv[64], avail[256];

	if (readfile(CPU0_DRIVER, drv, sizeof(drv)) < 0)
		snprintf(drv, sizeof(drv), "unknown");

	if (p->epp[0] && wr_glob(CPU_EPP, p->epp) == 0)
		warn("epp needs HWP (Intel Speed Shift), which is not active here "
		     "(cpufreq driver: %s); use governor and epb instead", drv);

	if (p->governor[0]) {
		/* only performance and powersave exist in intel_pstate's active mode */
		if (readfile(CPU0_GOVS, avail, sizeof(avail)) == 0 && !word_in(avail, p->governor))
			warn("governor \"%s\" is not available with the %s cpufreq driver; "
			     "supported: %s", p->governor, drv, avail);
		else if (wr_glob(CPU_GOV, p->governor) == 0)
			warn("governor: no cpufreq policy to set");
	}

	if (p->epb[0] && wr_glob(CPU_EPB, p->epb) == 0)
		warn("epb is not available on this CPU");

	if (p->turbo[0])
		wr(NO_TURBO, strcmp(p->turbo, "off") == 0 ? "1" : "0");

	wr(MAX_PERF, p->max_perf);

	if (p->aspm[0] && wr(ASPM, p->aspm) < 0 && errno == EPERM)
		warn("aspm: the kernel has PCIe ASPM disabled (by the firmware, or "
		     "pcie_aspm=off); see dmesg | grep -i aspm");
}

static void
apply_rapl(const Profile *p)
{
	char d1[32], d2[32], w1[32], w2[32];

	rapl_defaults(d1, d2);
	wr(RAPL_PL1, limit(p->pl1, d1, w1, sizeof(w1)));
	wr(RAPL_PL2, limit(p->pl2, d2, w2, sizeof(w2)));
}

/* Writes the profile's EC attributes through the table in ec.c, so every
 * value is checked against what this firmware accepts first.
 */
static void
apply_ec(const Profile *p)
{
	static int state; /* 0 = not tried, 1 = ready, -1 = no msi-ec */
	char err[EC_VALUE_MAX];

	for (size_t i = 0; i < NEC; i++) {
		const EcAttr *a;

		if (!p->ec[i][0])
			continue;

		if (state == 0)
			state = ec_init() == 0 ? 1 : -1;
		if (state < 0)
			return;

		if (!(a = ec_find(ec_keys[i])) || !ec_available(a)) {
			warn("%s is not supported by this firmware", ec_keys[i]);
			continue;
		}

		if (ec_validate(a, p->ec[i], err, sizeof(err)) < 0) {
			warn("%s", err);
			continue;
		}

		if (dry) {
			printf("would set %s to \"%s\"\n", ec_keys[i], p->ec[i]);
			continue;
		}

		if (ec_write(a, p->ec[i], err, sizeof(err)) < 0)
			warn("%s", err);
	}
}

/* NVIDIA clock locks through NVML. A suspended GPU is left alone: opening it
 * would wake it, and the driver drops its locks when it powers down anyway.
 * A clock floor can keep the GPU from suspending, so without a display on it
 * the locks are released instead, unless clocks_without_display is on.
 * A lock is reported when it cannot be applied; going back to auto is not,
 * since there is then nothing to undo.
 */
static void
apply_gpu(const Profile *p)
{
	static const struct { const char *key; GpuClock c; } k[] = {
		{ "gpu_clock", GPU_CORE },
		{ "mem_clock", GPU_MEM },
	};
	const char *val[] = { p->gpu_clock, p->mem_clock };
	char slot[32], err[160];
	int locks = 0, opened = 0;

	if (!val[0][0] && !val[1][0])
		return;

	for (size_t i = 0; i < 2; i++)
		if (val[i][0] && strcmp(val[i], "auto") != 0)
			locks = 1;

	if (gpu_find(slot, sizeof(slot)) < 0) {
		if (locks)
			warn("gpu_clock, mem_clock: no NVIDIA GPU found");
		return;
	}

	if (!gpu_awake(slot)) {
		vinfo("NVIDIA GPU %s is suspended, leaving its clocks alone", slot);
		return;
	}

	if (locks && strcmp(p->clocks_without_display, "on") != 0
	    && !gpu_has_display(slot)) {
		vinfo("no display on NVIDIA GPU %s, not locking its clocks", slot);
		for (size_t i = 0; i < 2; i++)
			if (val[i][0])
				val[i] = "auto";
		locks = 0;
	}

	for (size_t i = 0; i < 2; i++) {
		unsigned lo, hi;

		if (!val[i][0])
			continue;

		if (dry) {
			if (strcmp(val[i], "auto") == 0)
				printf("would unlock %s\n", k[i].key);
			else
				printf("would lock %s to %s MHz\n", k[i].key, val[i]);
			continue;
		}

		if (!opened) {
			if (gpu_open(slot, err, sizeof(err)) < 0) {
				if (locks)
					warn("%s", err);
				else
					vinfo("%s", err);
				return;
			}
			opened = 1;
		}

		if (strcmp(val[i], "auto") == 0) {
			if (gpu_unlock(k[i].c, err, sizeof(err)) == 0)
				vinfo("unlocked %s", k[i].key);
			else
				vinfo("%s", err);
			continue;
		}

		clock_range(val[i], &lo, &hi);
		if (hi == 0 && gpu_max(k[i].c, &hi, err, sizeof(err)) < 0) {
			warn("%s", err);
			continue;
		}
		if (lo > hi) {
			warn("%s: %u MHz is above the highest this GPU supports, %u MHz",
			     k[i].key, lo, hi);
			continue;
		}

		if (gpu_lock(k[i].c, lo, hi, err, sizeof(err)) < 0)
			warn("%s", err);
		else
			vinfo("locked %s to %u-%u MHz", k[i].key, lo, hi);
	}

	if (opened)
		gpu_close();
}

/* Copies into uuid the NetworkManager connection uuid of `ifname` from the
 * "DEVICE:CON-UUID" lines of `list`; empty if it has none.
 */
static void
nm_uuid(const char *list, const char *ifname, char *uuid, size_t uuidsz)
{
	size_t len = strlen(ifname);

	uuid[0] = '\0';

	for (const char *line = list; line && *line; ) {
		const char *end = strchr(line, '\n');
		size_t n = end ? (size_t)(end - line) : strlen(line);

		if (n > len + 1 && strncmp(line, ifname, len) == 0 && line[len] == ':') {
			/* a uuid, not "--" or empty */
			if (n - len - 1 == 36 && n - len - 1 < uuidsz) {
				memcpy(uuid, line + len + 1, 36);
				uuid[36] = '\0';
			}
			return;
		}
		line = end ? end + 1 : NULL;
	}
}

/* Wi-Fi power saving on every wireless interface, found in sysfs so that no
 * device is ever named. `iw` changes the running device at once, which
 * NetworkManager cannot: it refuses to reapply 802-11-wireless.powersave to
 * an active connection. So the same setting is also put on the connection,
 * in memory only, for NetworkManager to reuse the next time it connects.
 */
static void
apply_wifi(int on)
{
	char *const query[] = { "nmcli", "-t", "-f", "DEVICE,CON-UUID", "device", NULL };
	char names[MAXWIFI][32], out[2048], uuid[40];
	const struct dirent *de;
	size_t n = 0;
	DIR *d;

	if (!(d = opendir(NET_CLASS)))
		return;

	while (n < MAXWIFI && (de = readdir(d))) {
		char path[320];
		size_t len = strlen(de->d_name);

		if (de->d_name[0] == '.' || len >= sizeof(names[0]))
			continue;

		snprintf(path, sizeof(path), NET_CLASS "/%s/wireless", de->d_name);
		if (access(path, F_OK) == 0)
			memcpy(names[n++], de->d_name, len + 1);
	}
	closedir(d);

	if (n == 0) {
		vinfo("wifi_powersave: no wireless interface");
		return;
	}

	/* NetworkManager is optional: without it only the running device changes. */
	if (run_argv(query, out, sizeof(out)) != 0)
		out[0] = '\0';

	for (size_t i = 0; i < n; i++) {
		char *const iw[] = { "iw", "dev", names[i], "set", "power_save",
		                     on ? "on" : "off", NULL };

		nm_uuid(out, names[i], uuid, sizeof(uuid));

		if (dry) {
			show_argv(iw);
		} else {
			vinfo("wifi power saving %s on %s", on ? "on" : "off", names[i]);
			if (run_argv(iw, NULL, 0) != 0)
				warn("wifi_powersave: iw failed on %s (is iw installed?)", names[i]);
		}

		if (uuid[0]) {
			char *const modify[] = { "nmcli", "connection", "modify", "--temporary",
			                         "uuid", uuid, "802-11-wireless.powersave",
			                         on ? "3" : "2", NULL };

			if (dry)
				show_argv(modify);
			else if (run_argv(modify, NULL, 0) != 0)
				vinfo("wifi_powersave: NetworkManager did not take it for %s", names[i]);
		}
	}
}

/* first: the profile just changed, so brightness may be dimmed or put
 * back.
 */
static void
apply(const Profile *p, int first)
{
	apply_cpu(p);
	apply_rapl(p);
	apply_ec(p);

	if (p->nvidia_powerd[0])
		run_shell(strcmp(p->nvidia_powerd, "on") == 0
		          ? "systemctl start --no-block nvidia-powerd"
		          : "systemctl stop --no-block nvidia-powerd");

	apply_gpu(p);

	if (p->wifi_powersave[0])
		apply_wifi(strcmp(p->wifi_powersave, "on") == 0);

	run_shell(p->run);

	if (first)
		apply_brightness(p->brightness[0] ? p->brightness : NULL);

	save(LAST_PATH, p->name);
	vinfo("applied profile %s", p->name);
}

static int
action_status(int porcelain)
{
	char choice[32] = "", req[32] = "", last[32] = "", drv[64] = "", mode[32] = "";
	char gov[32] = "", epp[64] = "", epb[32] = "", nt[16] = "", mp[16] = "";
	char p1[32] = "", p2[32] = "", slot[32], err[160];
	unsigned core = 0, mem = 0;
	int ac = ac_online(), gpu = -1; /* -1 none, 0 suspended, 1 clocks, 2 no clocks */

	readfile(CPU0_DRIVER, drv, sizeof(drv));
	readfile(PSTATE_MODE, mode, sizeof(mode));
	readfile(CPU0_GOV, gov, sizeof(gov));
	readfile(CPU0_EPP, epp, sizeof(epp));
	readfile(CPU0_EPB, epb, sizeof(epb));
	readfile(NO_TURBO, nt, sizeof(nt));
	readfile(MAX_PERF, mp, sizeof(mp));
	readfile(RAPL_PL1, p1, sizeof(p1));
	readfile(RAPL_PL2, p2, sizeof(p2));
	readfile(CHOICE(ac), choice, sizeof(choice));
	readfile(REQUEST_PATH, req, sizeof(req));
	readfile(LAST_PATH, last, sizeof(last));

	/* only a GPU that is already awake is asked, so this never wakes it */
	err[0] = '\0';
	if (gpu_find(slot, sizeof(slot)) == 0) {
		if (!gpu_awake(slot)) {
			gpu = 0;
		} else if (gpu_open(slot, err, sizeof(err)) == 0) {
			gpu = gpu_clock(GPU_CORE, &core) == 0 && gpu_clock(GPU_MEM, &mem) == 0 ? 1 : 2;
			gpu_close();
		} else {
			gpu = 2;
		}
	}

	/* key=value, one per line, empty when unknown; for scripts */
	if (porcelain) {
		printf("ac=%s\nprofile=%s\nchoice=%s\nrequest=%s\n"
		       "cpufreq=%s\nintel_pstate=%s\ngovernor=%s\nepp=%s\nepb=%s\n"
		       "no_turbo=%s\nmax_perf=%s\npl1=%s\npl2=%s\n",
		       ac ? "yes" : "no", last, choice, req, drv, mode, gov, epp, epb,
		       nt, mp, p1, p2);
		if (gpu >= 0)
			printf("nvidia=%s\nnvidia_state=%s\n", slot, gpu ? "active" : "suspended");
		if (gpu == 1)
			printf("nvidia_core=%u\nnvidia_mem=%u\n", core, mem);
		return 0;
	}

#define OR(s, d) ((s)[0] ? (s) : (d))
	printf("ac: %s  profile: %s  choice: %s  request: %s\n"
	       "cpufreq: %s  intel_pstate: %s  governor: %s\n"
	       "epp: %s  epb: %s  no_turbo: %s  max_perf: %s%%  PL1: %s  PL2: %s\n",
	       ac ? "yes" : "no", OR(last, "none"), OR(choice, "none"), OR(req, "none"),
	       OR(drv, "unknown"), OR(mode, "n/a"), OR(gov, "n/a"), OR(epp, "n/a"),
	       OR(epb, "n/a"), nt, mp, p1, p2);
#undef OR

	if (gpu == 0)
		printf("nvidia: %s suspended\n", slot);
	else if (gpu == 1)
		printf("nvidia: %s  core: %u MHz  mem: %u MHz\n", slot, core, mem);
	else if (gpu == 2)
		printf("nvidia: %s  clocks: n/a%s%s%s\n", slot, err[0] ? " (" : "", err,
		       err[0] ? ")" : "");

	return 0;
}

static int
action_list(void)
{
	for (int i = 0; i < nprof; i++)
		puts(profiles[i].name);

	return 0;
}

/* The name saved in path, or empty. */
static void
load_name(const char *path, char *buf, size_t bufsz)
{
	if (readfile(path, buf, bufsz) < 0)
		buf[0] = '\0';
}

/* Applies the first of these that fits the power source: the user's choice
 * for it (set, until reset), the profile a hook asked for (request, until
 * release), the on_ac or on_battery profile.
 */
static int
action_apply(const Options *o)
{
	const Profile *p;
	char choice[32], req[32], last[32];
	const char *name;
	int ac;

	/* releasing a profile the config no longer has is fine */
	if ((o->a == PROFILE || o->a == REQUEST) && !find(o->profile))
		die("no such profile \"%s\"", o->profile);

	if (REQUIRE_ROOT && !dry && geteuid() != 0)
		die("must run as root");

	if (!dry) {
		if (mkdir(STATEDIR, 0755) == 0)
			chmod(STATEDIR, 0755); /* whatever the umask: watch reads it */
		else if (errno != EEXIST)
			die("%s:", STATEDIR);
		take_lock();
	}

	ac = ac_online();
	load_name(CHOICE(ac), choice, sizeof(choice));
	load_name(REQUEST_PATH, req, sizeof(req));

	switch (o->a) {
	case PROFILE:
		p = find(o->profile);
		if (!fits(p, ac))
			die("%s is for %s power", p->name,
			    strcmp(p->only, "ac") == 0 ? "AC" : "battery");
		snprintf(choice, sizeof(choice), "%s", p->name);
		break;
	case RESET:
		choice[0] = '\0';
		break;
	case REQUEST: /* kept even if it does not fit now */
		snprintf(req, sizeof(req), "%s", find(o->profile)->name);
		break;
	case RELEASE:
		if (strcmp(req, o->profile) == 0)
			req[0] = '\0';
		break;
	default:
		break;
	}

	/* the config may have changed since these were saved */
	if (choice[0] && !usable(choice, ac))
		choice[0] = '\0';
	if (req[0] && !find(req))
		req[0] = '\0';

	save(CHOICE(ac), choice[0] ? choice : NULL);
	save(REQUEST_PATH, req[0] ? req : NULL);

	if (choice[0])
		name = choice;
	else if (req[0] && usable(req, ac))
		name = req;
	else
		name = ac ? on_ac : on_battery;
	p = find(name);

	apply(p, readfile(LAST_PATH, last, sizeof(last)) < 0 || strcmp(last, p->name) != 0);

	return 0;
}

/* Without root, changes go through the socket. The test build has no root,
 * so there it is asked for.
 */
static int
remote_needed(void)
{
#if REQUIRE_ROOT
	return geteuid() != 0;
#else
	return getenv("POWERPROFILE_TEST_REMOTE") != NULL;
#endif
}

/* One request from the socket. It runs in a child, so that however the run
 * ends, die() included, its status reaches the client.
 */
static int
action_serve(void)
{
	char cmd[16], name[32];
	Options o = { 0 };
	pid_t pid;
	size_t i;
	int st, v, code;

	if (REQUIRE_ROOT && geteuid() != 0)
		die("serve must run as root");

	serve_read(cmd, sizeof(cmd), name, sizeof(name), &v);

	for (i = 0; i < sizeof(commands) / sizeof(*commands); i++)
		if (strcmp(cmd, commands[i].name) == 0)
			break;
	if (i == sizeof(commands) / sizeof(*commands)
	    || !(commands[i].a == AUTO || commands[i].a == PROFILE || commands[i].a == RESET
	         || commands[i].a == REQUEST || commands[i].a == RELEASE))
		serve_refuse("not a command the socket takes");
	if (commands[i].arg != (name[0] != '\0'))
		serve_refuse(commands[i].arg ? "needs a profile name" : "takes no profile name");

	o.a = commands[i].a;
	o.cmd = commands[i].name;
	o.profile = name[0] ? name : NULL;
	verbose = v;

	fflush(NULL);
	if ((pid = fork()) < 0) {
		warn("fork:");
		serve_status(1);
		return 1;
	}
	if (pid == 0) {
		dup2(STDOUT_FILENO, STDERR_FILENO); /* the client gets the messages */
		load(CONF_PATH);
		exit(action_apply(&o));
	}

	while (waitpid(pid, &st, 0) < 0)
		if (errno != EINTR) {
			st = 1 << 8;
			break;
		}
	code = WIFEXITED(st) ? WEXITSTATUS(st) : 1;
	serve_status(code);

	return code;
}

static void
usage(void)
{
	printf("usage: %s [options] [command]\n%s", get_name(),
	      "\n"
	      "Commands:\n"
	      "  status          Print the AC state and live values (default)\n"
	      "  list            Print the profile names\n"
	      "  auto            Apply your choice, else the requested profile, else\n"
	      "                  the on_ac or on_battery one\n"
	      "  set NAME        Choose a profile for the current power source\n"
	      "  reset           Forget your choice for the current power source\n"
	      "  request NAME    For hooks: ask for a profile; your choice wins\n"
	      "  release NAME    For hooks: withdraw the request, if it is NAME\n"
	      "  watch           In your session: set the display refresh rate of\n"
	      "                  each profile as it is applied\n"
	      "\n"
	      "Options:\n"
	      "  --porcelain     With status: key=value lines, for scripts\n"
	      "  --dry-run       Print what would be done, change nothing\n"
	      "  --config FILE   Read FILE instead of " CONF_PATH "\n"
	      "  --verbose       Log what is being done to stderr\n"
	      "  --version       Print version and exit\n"
	      "  --help          Print this message and exit\n"
	      "\n"
	      "Watch options:\n"
	      "  --once          Apply the current profile's rate once and exit\n"
	      "  --output NAME   Use this output instead of the internal panel\n"
	      "  --exec COMMAND  Run COMMAND RATE [OUTPUT] instead of using X11 or\n"
	      "                  Wayland; RATE is \"max\" or Hz\n"
	      "\n"
	      "auto, set, reset, request and release need root, or go through\n"
	      SOCKET_PATH " when powerprofile.socket is enabled.\n");
}

static void
options_parse(Options *o, int argc, char *argv[])
{
	const char *cmd;
	size_t i;

	o->a = STATUS;
	o->cmd = "status";
	o->profile = NULL;
	o->config = NULL;
	o->output = NULL;
	o->exec = NULL;
	o->once = 0;
	o->porcelain = 0;

	struct option longopts[] = {
		{ "dry-run", no_argument,       0, OPT_DRYRUN  },
		{ "config",  required_argument, 0, OPT_CONFIG  },
		{ "once",    no_argument,       0, OPT_ONCE    },
		{ "output",  required_argument, 0, OPT_OUTPUT  },
		{ "exec",    required_argument, 0, OPT_EXEC    },
		{ "porcelain", no_argument,     0, OPT_PORCELAIN },
		{ "verbose", no_argument,       0, OPT_VERBOSE },
		{ "version", no_argument,       0, OPT_VERSION },
		{ "help",    no_argument,       0, OPT_HELP    },
		{ 0,         0,                 0, 0           },
	};

	int opt;
	while ((opt = getopt_long(argc, argv, "", longopts, NULL)) != -1) {
		switch (opt) {
		case OPT_DRYRUN:
			dry = 1;
			break;

		case OPT_CONFIG:
			o->config = optarg;
			break;

		case OPT_ONCE:
			o->once = 1;
			break;

		case OPT_OUTPUT:
			o->output = optarg;
			break;

		case OPT_EXEC:
			o->exec = optarg;
			break;

		case OPT_PORCELAIN:
			o->porcelain = 1;
			break;

		case OPT_VERBOSE:
			verbose = 1;
			break;

		case OPT_VERSION:
			printf("%s %s (%s)\n", get_name(), VERSION,
			       watch_has_x11() ? "x11" : "no x11");
			exit(0);

		case OPT_HELP:
			usage();
			exit(0);

		default:
			argerr("unknown option");
		}
	}

	if (optind < argc) {
		cmd = argv[optind++];
		for (i = 0; i < sizeof(commands) / sizeof(*commands); i++)
			if (strcmp(cmd, commands[i].name) == 0)
				break;
		if (i == sizeof(commands) / sizeof(*commands))
			argerr("unknown command \"%s\"", cmd);

		o->a = commands[i].a;
		o->cmd = cmd;
		if (commands[i].arg) {
			if (optind >= argc)
				argerr("%s needs a profile name", cmd);
			o->profile = argv[optind++];
		}
	}

	if (optind < argc)
		argerr("unexpected argument \"%s\"", argv[optind]);

	if (o->a != WATCH && (o->once || o->output || o->exec))
		argerr("--once, --output and --exec are for watch");
	if (o->a != STATUS && o->porcelain)
		argerr("--porcelain is for status");
}

int
main(int argc, char *argv[])
{
	Options o;

	set_name("powerprofile");

	options_parse(&o, argc, argv);

	if (o.a == STATUS)
		return action_status(o.porcelain);

	if (o.a == WATCH)
		return watch(o.config ? o.config : CONF_PATH, o.output, o.exec, o.once, dry);

	if (o.a == SERVE)
		return action_serve();

	if (o.a != LIST && !dry && remote_needed()) {
		if (o.config)
			die("--config needs root");
		return remote(o.cmd, o.profile, verbose);
	}

	load(o.config ? o.config : CONF_PATH);

	if (o.a == LIST)
		return action_list();

	return action_apply(&o);
}
