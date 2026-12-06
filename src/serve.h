/* See LICENSE file for copyright and license details. */

#ifndef POWERPROFILE_SERVE_H
#define POWERPROFILE_SERVE_H

#include <stddef.h>

/*
 * Requests from users without root, through SOCKET_PATH: one line,
 * "[verbose] COMMAND [NAME]", answered with the messages of the run and a
 * last line carrying its exit status.
 */

/* Sends the request and relays the messages to stderr. Returns the exit
 * status of the run.
 */
int remote(const char *cmd, const char *name, int verb);

/* Reads the request from stdin, a connection the socket unit accepted, and
 * logs who sent it. Refuses anything malformed and exits.
 */
void serve_read(char *cmd, size_t cmdsz, char *name, size_t namesz, int *verb);

/* Tells the client why its request is refused, and exits. */
_Noreturn void serve_refuse(const char *why);

/* Ends the reply. */
void serve_status(int status);

#endif /* POWERPROFILE_SERVE_H */
