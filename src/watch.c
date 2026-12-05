/* See LICENSE file for copyright and license details. */

#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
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

static int  conf_cb(void *user, const char *sec, const char *key, const char *val);
static int  conf_refresh(const char *profile, char *out, size_t outsz);
static void run(const char *prog, const char *want);
static void set_rate(const char *want);
static void sync_profile(char *applied, size_t appliedsz);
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

/* Runs `prog want [output]` and waits for it. */
static void
run(const char *prog, const char *want)
{
	pid_t pid;
	int st;

	if ((pid = fork()) < 0) {
		warn("fork:");
		return;
	}

	if (pid == 0) {
		execlp(prog, prog, want, output, (char *)NULL);
		warn("%s:", prog);
		_exit(127);
	}

	if (waitpid(pid, &st, 0) < 0)
		warn("waitpid:");
	else if (WIFEXITED(st) && WEXITSTATUS(st) != 0 && WEXITSTATUS(st) != 127)
		warn("%s exited with status %d", prog, WEXITSTATUS(st));
}

static void
set_rate(const char *want)
{
	if (dry) {
		printf("would set the refresh rate to %s (%s)\n", want, backend_names[backend]);
		return;
	}

	switch (backend) {
	case B_X11:  x11_refresh(want, output); break;
	case B_WLR:  run(WLR_HELPER, want);     break;
	case B_EXEC: run(exec_cmd, want);       break;
	}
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
		set_rate(want);
	} else {
		vinfo("profile %s: no refresh setting, leaving it alone", profile);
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
