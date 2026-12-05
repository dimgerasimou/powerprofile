/* See LICENSE file for copyright and license details. */

#ifndef POWERPROFILE_WATCH_H
#define POWERPROFILE_WATCH_H

/*
 * Follows LAST_PATH and sets the refresh rate of each profile as it is
 * applied: through X11, through the Wayland helper, or by running `exec`.
 * With `once`, applies the current one and returns.
 */
int watch(const char *config, const char *output, const char *exec, int once, int dry);

int watch_has_x11(void);

#endif /* POWERPROFILE_WATCH_H */
