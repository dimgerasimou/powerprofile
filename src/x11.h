/* See LICENSE file for copyright and license details. */

#ifndef POWERPROFILE_X11_H
#define POWERPROFILE_X11_H

#include <stddef.h>

/* Without WITH_X11 these are stubs: x11_open() fails and says why. */

/* Connects to $DISPLAY. Returns the connection's fd, or -1. */
int x11_open(void);

/* Name and rate of `output`, or of the internal panel if NULL. Returns 0, or
 * -1 if it is not connected and on.
 */
int x11_rate(const char *output, char *name, size_t namesz, double *rate);

/* Sets it to `want`: "max", "min" or Hz. Returns the rate it is at after,
 * or -1.
 */
double x11_refresh(const char *want, const char *output);

/* Handles what the server sent; exits if it went away. */
void x11_drain(void);

#endif /* POWERPROFILE_X11_H */
