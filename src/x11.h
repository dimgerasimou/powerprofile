/* See LICENSE file for copyright and license details. */

#ifndef POWERPROFILE_X11_H
#define POWERPROFILE_X11_H

/* Without WITH_X11 these are stubs: x11_open() fails and says why. */

/* Connects to $DISPLAY. Returns the connection's fd, or -1. */
int x11_open(void);

/* Sets `output`, or the internal panel if NULL, to `want`: "max" or Hz. */
void x11_refresh(const char *want, const char *output);

/* Handles what the server sent; exits if it went away. */
void x11_drain(void);

#endif /* POWERPROFILE_X11_H */
