/* See LICENSE file for copyright and license details. */

#ifndef POWERPROFILE_UTILS_H
#define POWERPROFILE_UTILS_H

#include <stddef.h>
#include <string.h>

/* Locations shared by applying and watching. Overridable so the
 * test build can run against a fake tree.
 */
#ifndef RUNDIR
#define RUNDIR "/run"
#endif

#ifndef CONF_PATH
#define CONF_PATH "/etc/powerprofile.conf"
#endif

/* Root's state, readable by all: `powerprofile watch` follows LAST_PATH. */
#define STATEDIR  RUNDIR "/powerprofile"
#define LAST_PATH STATEDIR "/last"

/* Where users without root send their requests; see serve.c. */
#define SOCKET_PATH RUNDIR "/powerprofile.sock"

extern int verbose;

void set_name(const char *name);
const char *get_name(void);

/*
 * Prints formated message to stderr and exits.
 * If last char is ':', prints strerror with set errno.
 */
_Noreturn void die(const char *fmt, ...);

/*
 * Prints formated message to stderr and returns.
 * If last char is ':', prints strerror with set errno.
 */
void warn(const char *fmt, ...);

/* Prints verbose info. */
void vinfo(const char *fmt, ...);

/* Prints formated message with prompt for '--help' */
_Noreturn void argerr(const char *fmt, ...);

/* Strips leading and trailing whitespace in place. */
char *trim(char *s);

/*
 * Reads the first line of `path` into `buf`, newline stripped.
 *
 * Returns 0 on success, -1 if the file is unreadable or empty.
 */
int readfile(const char *path, char *buf, size_t bufsz);

#endif /* POWERPROFILE_UTILS_H */
