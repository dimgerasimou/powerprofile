/* See LICENSE file for copyright and license details. */

#define _GNU_SOURCE /* struct ucred */

#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/un.h>
#include <unistd.h>

#include "serve.h"
#include "utils.h"

#define REQMAX     64
#define TIMEOUT_MS 5000

/* Starts the status line; nothing a run prints begins with it. */
#define STATUS_MARK "\x1fstatus "

static struct ucred peer;

int
remote(const char *cmd, const char *name, int verb)
{
	struct sockaddr_un sa;
	char req[REQMAX + 1], buf[512], line[512];
	size_t len = 0;
	ssize_t n;
	int fd, status = -1;

	memset(&sa, 0, sizeof(sa));
	sa.sun_family = AF_UNIX;
	snprintf(sa.sun_path, sizeof(sa.sun_path), "%s", SOCKET_PATH);

	n = snprintf(req, sizeof(req), "%s%s%s%s\n", verb ? "verbose " : "", cmd,
	             name ? " " : "", name ? name : "");
	if (n < 0 || (size_t)n >= sizeof(req))
		die("request too long");

	if ((fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0)) < 0)
		die("socket:");
	if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
		if (errno == ENOENT || errno == ECONNREFUSED)
			die("needs root: use sudo, or enable powerprofile.socket");
		if (errno == EACCES)
			die("%s: permission denied: join its group, or use sudo", SOCKET_PATH);
		die("%s:", SOCKET_PATH);
	}

	if (write(fd, req, (size_t)n) != n)
		die("%s:", SOCKET_PATH);
	shutdown(fd, SHUT_WR);

	while ((n = read(fd, buf, sizeof(buf))) > 0 || (n < 0 && errno == EINTR)) {
		for (ssize_t i = 0; i < n; i++) {
			if (len + 1 < sizeof(line))
				line[len++] = buf[i];
			if (buf[i] != '\n')
				continue;
			line[len] = '\0';
			if (strncmp(line, STATUS_MARK, strlen(STATUS_MARK)) == 0)
				status = atoi(line + strlen(STATUS_MARK));
			else
				fputs(line, stderr);
			len = 0;
		}
	}
	close(fd);

	if (status < 0)
		die("%s: the request ended without an answer (see journalctl -u 'powerprofile@*')",
		    SOCKET_PATH);

	return status;
}

static int
word_ok(const char *w, size_t max)
{
	size_t n = strlen(w);

	if (n == 0 || n >= max)
		return 0;
	for (; *w; w++)
		if (!((*w >= 'a' && *w <= 'z') || (*w >= 'A' && *w <= 'Z')
		      || (*w >= '0' && *w <= '9') || *w == '_' || *w == '-' || *w == '.'))
			return 0;

	return 1;
}

void
serve_refuse(const char *why)
{
	struct pollfd pfd = { STDIN_FILENO, POLLIN, 0 };
	char buf[512];

	/* input left unread resets the connection, losing the answer */
	for (int i = 0; i < 16 && poll(&pfd, 1, 0) > 0; i++)
		if (read(STDIN_FILENO, buf, sizeof(buf)) <= 0)
			break;

	fprintf(stderr, "refused uid %u: %s\n", (unsigned)peer.uid, why);
	printf("%s: %s\n", get_name(), why);
	serve_status(2);
	exit(2);
}

void
serve_read(char *cmd, size_t cmdsz, char *name, size_t namesz, int *verb)
{
	struct pollfd pfd = { STDIN_FILENO, POLLIN, 0 };
	socklen_t len = sizeof(peer);
	char req[REQMAX + 1], *w[4], *nl, *save = NULL;
	size_t n = 0;
	ssize_t r;
	int nw = 0;

	if (getsockopt(STDIN_FILENO, SOL_SOCKET, SO_PEERCRED, &peer, &len) < 0)
		die("serve is started by powerprofile.socket, for each connection");

	/* the line, its newline included, must fit */
	for (;;) {
		req[n] = '\0';
		if (strchr(req, '\n') || n == REQMAX)
			break;
		if (poll(&pfd, 1, TIMEOUT_MS) <= 0)
			serve_refuse("timed out");
		r = read(STDIN_FILENO, req + n, REQMAX - n);
		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0)
			break;
		n += (size_t)r;
	}
	req[n] = '\0';

	if (!(nl = strchr(req, '\n')) || strlen(req) != n)
		serve_refuse("malformed request");
	*nl = '\0';

	for (char *t = strtok_r(req, " ", &save); t; t = strtok_r(NULL, " ", &save)) {
		if (nw == 3)
			serve_refuse("malformed request");
		w[nw++] = t;
	}

	*verb = nw > 0 && strcmp(w[0], "verbose") == 0;
	if (*verb) {
		w[0] = w[1];
		w[1] = w[2];
		nw--;
	} else if (nw == 3) {
		serve_refuse("malformed request");
	}

	if (nw < 1 || !word_ok(w[0], cmdsz) || (nw == 2 && !word_ok(w[1], namesz)))
		serve_refuse("malformed request");

	snprintf(cmd, cmdsz, "%s", w[0]);
	snprintf(name, namesz, "%s", nw == 2 ? w[1] : "");

	fprintf(stderr, "uid %u: %s%s%s\n", (unsigned)peer.uid, cmd, name[0] ? " " : "", name);
}

void
serve_status(int status)
{
	printf(STATUS_MARK "%d\n", status);
	fflush(stdout);
}
