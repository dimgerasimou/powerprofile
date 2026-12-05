/* See LICENSE file for copyright and license details. */

#include "x11.h"
#include "utils.h"

#ifdef WITH_X11

#include <X11/Xlib.h>
#include <X11/extensions/Xrandr.h>
#include <stdlib.h>
#include <string.h>

static const char *const internal_prefixes[] = { "eDP", "LVDS", "DSI" };

static Display *dpy;

/* A failed request must not kill the watcher. */
static int
xerr(Display *d, XErrorEvent *ev)
{
	(void)d;
	(void)ev;

	return 0;
}

static double
rate_of(const XRRModeInfo *m)
{
	double vtotal = m->vTotal;

	if (m->modeFlags & RR_DoubleScan)
		vtotal *= 2;
	if (m->modeFlags & RR_Interlace)
		vtotal /= 2;

	return (m->hTotal && vtotal) ? (double)m->dotClock / ((double)m->hTotal * vtotal) : 0;
}

static double
dist(double a, double b)
{
	return a > b ? a - b : b - a;
}

static const XRRModeInfo *
mode_by_id(const XRRScreenResources *res, RRMode id)
{
	for (int i = 0; i < res->nmode; i++)
		if (res->modes[i].id == id)
			return &res->modes[i];

	return NULL;
}

static int
is_internal(const char *name)
{
	for (size_t i = 0; i < sizeof(internal_prefixes) / sizeof(*internal_prefixes); i++)
		if (strncmp(name, internal_prefixes[i], strlen(internal_prefixes[i])) == 0)
			return 1;

	return 0;
}

int
x11_open(void)
{
	if (!(dpy = XOpenDisplay(NULL))) {
		warn("cannot open display \"%s\"", getenv("DISPLAY") ? getenv("DISPLAY") : "");
		return -1;
	}
	XSetErrorHandler(xerr);

	return ConnectionNumber(dpy);
}

/* Keeps the current resolution: "max" picks its highest rate, a number the
 * closest.
 */
void
x11_refresh(const char *want, const char *output)
{
	XRRScreenResources *res;
	double target = strcmp(want, "max") == 0 ? 0 : atof(want);
	int done = 0;

	if (!(res = XRRGetScreenResourcesCurrent(dpy, DefaultRootWindow(dpy))))
		return;

	for (int i = 0; i < res->noutput && !done; i++) {
		XRROutputInfo *o = XRRGetOutputInfo(dpy, res, res->outputs[i]);
		const XRRModeInfo *cur, *best = NULL;
		XRRCrtcInfo *c;
		double best_rate = 0;

		if (!o)
			continue;

		if (o->connection != RR_Connected || !o->crtc ||
		    !(output ? strcmp(o->name, output) == 0 : is_internal(o->name))) {
			XRRFreeOutputInfo(o);
			continue;
		}

		done = 1;
		c = XRRGetCrtcInfo(dpy, res, o->crtc);
		cur = c ? mode_by_id(res, c->mode) : NULL;

		for (int j = 0; cur && j < o->nmode; j++) {
			const XRRModeInfo *m = mode_by_id(res, o->modes[j]);
			double r;

			if (!m || m->width != cur->width || m->height != cur->height)
				continue;

			r = rate_of(m);
			if (!best || (target > 0 ? dist(r, target) < dist(best_rate, target)
			                         : r > best_rate)) {
				best = m;
				best_rate = r;
			}
		}

		if (best && best->id != c->mode) {
			vinfo("%s: %.2f Hz -> %.2f Hz", o->name, rate_of(cur), best_rate);
			XRRSetCrtcConfig(dpy, res, o->crtc, CurrentTime, c->x, c->y,
			                 best->id, c->rotation, c->outputs, c->noutput);
		} else {
			vinfo("%s: already at %.2f Hz", o->name, cur ? rate_of(cur) : 0);
		}

		if (c)
			XRRFreeCrtcInfo(c);
		XRRFreeOutputInfo(o);
	}

	if (!done)
		warn("no %s connected", output ? output : "internal panel (eDP, LVDS or DSI)");

	XRRFreeScreenResources(res);
	XFlush(dpy);
}

/* Xlib's own IO error handler exits once the server is gone. */
void
x11_drain(void)
{
	XEvent ev;

	while (XPending(dpy))
		XNextEvent(dpy, &ev);
}

#else

int
x11_open(void)
{
	warn("built without X11 support (rebuild with X11=1, or use --exec)");
	return -1;
}

void
x11_refresh(const char *want, const char *output)
{
	(void)want;
	(void)output;
}

void
x11_drain(void)
{
}

#endif
