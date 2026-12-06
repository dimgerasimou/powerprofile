/* See LICENSE file for copyright and license details. */

#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include "ini.h"
#include "utils.h"
#include "watch.h"
#include "x11.h"

#ifndef LIBEXECDIR
#define LIBEXECDIR "/usr/local/libexec"
#endif

#define WLR_HELPER LIBEXECDIR "/powerprofile/refresh-wlr"

typedef enum { B_X11, B_WLR, B_EXEC } Backend;

/* What conf_cb() looks for and where it leaves it: the refresh of the
 * profile, and the one of [default] to fall back on.
 */
typedef struct {
	const char *profile;
	char *out;
	size_t outsz;
	char def[16];
	int found, def_found;
} Query;

static const char *const backend_names[] = { "x11", "wayland", "exec" };

static Backend     backend;
static const char *config, *output, *exec_cmd;
static int         dry;

/* What watch last changed: the output, the rate it set, the rate it
 * replaced. Shared with `watch --once`, which runs as another process.
 */
static char state_path[PATH_MAX];

static int    conf_cb(void *user, const char *sec, const char *key, const char *val);
static int    conf_refresh(const char *profile, char *out, size_t outsz);
static int    run(const char *prog, const char *arg, char *out, size_t outsz);
static int    near(double a, double b);
static int    current(char *name, size_t namesz, double *rate);
static double set_rate(const char *want);
static int    load_state(char *name, size_t namesz, double *set, double *saved);
static void   save_state(const char *name, double set, double saved);
static void   clear_state(void);
static void   apply_rate(const char *want);
static void   sync_profile(char *applied, size_t appliedsz);
static int  wl_connect(void);
static void session_event(int fd);

static int
conf_cb(void *user, const char *sec, const char *key, const char *val)
{
	Query *q = user;

	if (!key || strcmp(key, "refresh") != 0)
		return INI_OK;

	if (!q->found && strcmp(sec, q->profile) == 0) {
		snprintf(q->out, q->outsz, "%s", val);
		q->found = 1;
	} else if (!q->def_found && strcmp(sec, "default") == 0) {
		snprintf(q->def, sizeof(q->def), "%s", val);
		q->def_found = 1;
	}

	return INI_OK;
}

/* Puts the `refresh =` of [profile] in out, or the one of [default] if the
 * profile has none. Returns 0, or -1 if neither does.
 */
static int
conf_refresh(const char *profile, char *out, size_t outsz)
{
	Query q = { profile, out, outsz, "", 0, 0 };
	FILE *f;

	if (!(f = fopen(config, "r"))) {
		warn("%s:", config);
		return -1;
	}

	ini_parse(f, config, conf_cb, &q, 1);
	fclose(f);

	if (!q.found && q.def_found) {
		snprintf(out, outsz, "%s", q.def);
		q.found = 1;
	}

	return q.found ? 0 : -1;
}

/* Runs `prog arg [output]` and waits for it. With `out`, its output goes
 * there, first line only. Returns 0 if it exited 0, else -1.
 */
static int
run(const char *prog, const char *arg, char *out, size_t outsz)
{
	char buf[256];
	size_t len = 0;
	ssize_t n;
	pid_t pid;
	int st, p[2] = { -1, -1 };

	if (out && pipe(p) < 0) {
		warn("pipe:");
		return -1;
	}

	if ((pid = fork()) < 0) {
		warn("fork:");
		if (out) {
			close(p[0]);
			close(p[1]);
		}
		return -1;
	}

	if (pid == 0) {
		if (out) {
			dup2(p[1], STDOUT_FILENO);
			close(p[0]);
			close(p[1]);
		}
		execlp(prog, prog, arg, output, (char *)NULL);
		warn("%s:", prog);
		_exit(127);
	}

	if (out) {
		close(p[1]);
		while ((n = read(p[0], buf, sizeof(buf))) > 0 || (n < 0 && errno == EINTR))
			for (ssize_t k = 0; k < n && len + 1 < outsz; k++)
				out[len++] = buf[k];
		close(p[0]);
		out[len] = '\0';
		out[strcspn(out, "\n")] = '\0';
	}

	if (waitpid(pid, &st, 0) < 0) {
		warn("waitpid:");
		return -1;
	}
	if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
		if (WIFEXITED(st) && WEXITSTATUS(st) != 127)
			warn("%s exited with status %d", prog, WEXITSTATUS(st));
		return -1;
	}

	return 0;
}

static int
near(double a, double b)
{
	return (a > b ? a - b : b - a) < 0.5;
}

/* The output's name and rate, where the backend can read them. */
static int
current(char *name, size_t namesz, double *rate)
{
	char out[128], *sp;
	size_t len;

	switch (backend) {
	case B_X11:
		return x11_rate(output, name, namesz, rate);
	case B_WLR:
		if (run(WLR_HELPER, "--get", out, sizeof(out)) < 0 || !(sp = strchr(out, ' ')))
			return -1;
		if ((len = (size_t)(sp - out)) >= namesz)
			return -1;
		memcpy(name, out, len);
		name[len] = '\0';
		*rate = atof(sp + 1);
		return *rate > 0 ? 0 : -1;
	case B_EXEC:
		break;
	}

	return -1;
}

/* Returns the rate the output is at after, or -1 if unknown. */
static double
set_rate(const char *want)
{
	char out[64];

	switch (backend) {
	case B_X11:
		return x11_refresh(want, output);
	case B_WLR:
		if (run(WLR_HELPER, want, out, sizeof(out)) < 0 || !out[0])
			return -1;
		return atof(out);
	case B_EXEC:
		run(exec_cmd, want, NULL, 0);
		break;
	}

	return -1;
}

static int
load_state(char *name, size_t namesz, double *set, double *saved)
{
	char line[128], n[64];
	int ret = -1;

	if (!state_path[0] || readfile(state_path, line, sizeof(line)) < 0)
		return -1;
	if (sscanf(line, "%63s %lf %lf", n, set, saved) == 3) {
		snprintf(name, namesz, "%s", n);
		ret = 0;
	}

	return ret;
}

static void
save_state(const char *name, double set, double saved)
{
	char tmp[PATH_MAX + 8];
	FILE *f;

	if (!state_path[0])
		return;
	snprintf(tmp, sizeof(tmp), "%s.tmp", state_path);
	if (!(f = fopen(tmp, "w"))) {
		warn("%s:", tmp);
		return;
	}
	fprintf(f, "%s %.3f %.3f\n", name, set, saved);
	if (fclose(f) != 0 || rename(tmp, state_path) != 0) {
		warn("%s:", state_path);
		unlink(tmp);
	}
}

static void
clear_state(void)
{
	if (state_path[0])
		unlink(state_path);
}

/* Sets `want`, remembering the rate it replaced; NULL puts that back, if
 * the output is still at the rate watch set. Anything else changed it since,
 * by hand or by the compositor, and wins.
 */
static void
apply_rate(const char *want)
{
	char name[64], sname[64], rate[32];
	double cur, set, saved, now;
	int ours;

	if (dry) {
		if (want)
			printf("would set the refresh rate to %s (%s)\n", want, backend_names[backend]);
		else if (load_state(sname, sizeof(sname), &set, &saved) == 0)
			printf("would restore %s to %.3f Hz, if it is still at %.3f (%s)\n",
			       sname, saved, set, backend_names[backend]);
		return;
	}

	if (current(name, sizeof(name), &cur) < 0) {
		if (want)
			set_rate(want);
		return;
	}

	ours = load_state(sname, sizeof(sname), &set, &saved) == 0
	       && strcmp(name, sname) == 0 && near(cur, set);

	if (!want) {
		if (ours) {
			snprintf(rate, sizeof(rate), "%.3f", saved);
			vinfo("%s: restoring %s Hz", name, rate);
			set_rate(rate);
		}
		clear_state();
		return;
	}

	if (!ours)
		saved = cur;
	now = set_rate(want);
	if (now > 0 && !near(now, saved))
		save_state(name, now, saved);
	else
		clear_state();
}

/* Applies the rate of the current profile if its name changed since the
 * last time; `applied` remembers it.
 */
static void
sync_profile(char *applied, size_t appliedsz)
{
	char profile[32], want[16];

	if (readfile(LAST_PATH, profile, sizeof(profile)) < 0) {
		vinfo("no profile applied yet");
		return;
	}
	if (strcmp(profile, applied) == 0)
		return;

	snprintf(applied, appliedsz, "%s", profile);

	if (conf_refresh(profile, want, sizeof(want)) == 0 && want[0]) {
		vinfo("profile %s: refresh = %s", profile, want);
		apply_rate(want);
	} else {
		vinfo("profile %s: no refresh setting", profile);
		apply_rate(NULL);
	}
}

/* A connection to the compositor that is never spoken on: it closes when
 * the compositor exits, which ends the watcher with the session.
 */
static int
wl_connect(void)
{
	const char *disp = getenv("WAYLAND_DISPLAY"), *dir = getenv("XDG_RUNTIME_DIR");
	struct sockaddr_un sa;
	int fd, n;

	memset(&sa, 0, sizeof(sa));
	sa.sun_family = AF_UNIX;

	if (!disp || !*disp)
		return -1;
	if (disp[0] == '/')
		n = snprintf(sa.sun_path, sizeof(sa.sun_path), "%s", disp);
	else if (dir)
		n = snprintf(sa.sun_path, sizeof(sa.sun_path), "%s/%s", dir, disp);
	else
		return -1;
	if (n < 0 || (size_t)n >= sizeof(sa.sun_path))
		return -1;

	if ((fd = socket(AF_UNIX, SOCK_STREAM, 0)) < 0)
		return -1;
	if (fcntl(fd, F_SETFD, FD_CLOEXEC) < 0
	    || connect(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
		vinfo("%s: %s", sa.sun_path, strerror(errno));
		close(fd);
		return -1;
	}

	return fd;
}

static void
session_event(int fd)
{
	char buf[256];
	ssize_t n;

	if (backend == B_X11) {
		x11_drain();
		return;
	}

	n = read(fd, buf, sizeof(buf));
	if (n == 0 || (n < 0 && errno != EINTR && errno != EAGAIN)) {
		vinfo("the compositor is gone");
		exit(0);
	}
}

int
watch_has_x11(void)
{
#ifdef WITH_X11
	return 1;
#else
	return 0;
#endif
}

int
watch(const char *conf, const char *out, const char *exec, int once, int dryrun)
{
	union {
		char buf[4096];
		struct inotify_event align;
	} u;
	struct pollfd pfd[2];
	char applied[32] = "";
	const char *e;
	int wd = -1;
	nfds_t nfd;

	config = conf;
	output = out;
	exec_cmd = exec;
	dry = dryrun;

	if (exec)
		backend = B_EXEC;
	else if ((e = getenv("WAYLAND_DISPLAY")) && *e)
		backend = B_WLR;
	else if ((e = getenv("DISPLAY")) && *e)
		backend = B_X11;
	else
		die("neither DISPLAY nor WAYLAND_DISPLAY is set: run it in your session, or use --exec");
	vinfo("backend: %s", backend_names[backend]);

	if ((e = getenv("XDG_RUNTIME_DIR")) && *e)
		snprintf(state_path, sizeof(state_path), "%s/powerprofile-refresh", e);
	else
		vinfo("XDG_RUNTIME_DIR is not set: rates will not be restored");

	pfd[1].fd = -1;
	if (backend == B_X11 && !dry) {
		if ((pfd[1].fd = x11_open()) < 0)
			return 1;
	} else if (!once) {
		pfd[1].fd = wl_connect();
	}

	sync_profile(applied, sizeof(applied));
	if (once)
		return 0;

	if ((pfd[0].fd = inotify_init1(IN_CLOEXEC)) < 0)
		die("inotify_init1:");
	pfd[0].events = POLLIN;
	pfd[1].events = POLLIN;
	nfd = pfd[1].fd >= 0 ? 2 : 1;

	for (;;) {
		/* (Re)attach the watch: the file may not exist yet at login. */
		if (wd < 0 && (wd = inotify_add_watch(pfd[0].fd, LAST_PATH,
		                                      IN_CLOSE_WRITE | IN_DELETE_SELF)) >= 0)
			sync_profile(applied, sizeof(applied));

		if (poll(pfd, nfd, wd < 0 ? 2000 : -1) <= 0)
			continue;

		if (nfd == 2 && pfd[1].revents)
			session_event(pfd[1].fd);

		if (pfd[0].revents & POLLIN) {
			ssize_t n = read(pfd[0].fd, u.buf, sizeof(u.buf));
			size_t off = 0;

			while (n > 0 && off < (size_t)n) {
				const struct inotify_event *ev = (const void *)(u.buf + off);

				if (ev->mask & (IN_IGNORED | IN_DELETE_SELF))
					wd = -1;
				off += sizeof(*ev) + ev->len;
			}
			sync_profile(applied, sizeof(applied));
		}
	}
}
