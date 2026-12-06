/* See LICENSE file for copyright and license details. */

#include "x11.h"
#include "utils.h"

#ifdef WITH_X11

#include <X11/Xlib.h>
#include <X11/extensions/Xrandr.h>
#include <stdio.h>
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

/* The output, connected and on, and its CRTC; both freed by the caller. */
static XRROutputInfo *
find(XRRScreenResources *res, const char *output, XRRCrtcInfo **crtc)
{
	for (int i = 0; i < res->noutput; i++) {
		XRROutputInfo *o = XRRGetOutputInfo(dpy, res, res->outputs[i]);

		if (!o)
			continue;
		if (o->connection == RR_Connected && o->crtc
		    && (output ? strcmp(o->name, output) == 0 : is_internal(o->name))
		    && (*crtc = XRRGetCrtcInfo(dpy, res, o->crtc)))
			return o;
		XRRFreeOutputInfo(o);
	}

	return NULL;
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

int
x11_rate(const char *output, char *name, size_t namesz, double *rate)
{
	XRRScreenResources *res;
	XRROutputInfo *o;
	XRRCrtcInfo *c;
	const XRRModeInfo *cur;
	int ret = -1;

	if (!(res = XRRGetScreenResourcesCurrent(dpy, DefaultRootWindow(dpy))))
		return -1;

	if ((o = find(res, output, &c))) {
		if ((cur = mode_by_id(res, c->mode))) {
			snprintf(name, namesz, "%s", o->name);
			*rate = rate_of(cur);
			ret = 0;
		}
		XRRFreeCrtcInfo(c);
		XRRFreeOutputInfo(o);
	}

	XRRFreeScreenResources(res);
	return ret;
}

/* Keeps the current resolution: "max" and "min" pick its highest and lowest
 * rate, a number the closest.
 */
double
x11_refresh(const char *want, const char *output)
{
	XRRScreenResources *res;
	XRROutputInfo *o;
	XRRCrtcInfo *c;
	const XRRModeInfo *cur, *best = NULL;
	double target = atof(want), best_rate = -1;
	int hi = strcmp(want, "max") == 0, lo = strcmp(want, "min") == 0;

	if (!(res = XRRGetScreenResourcesCurrent(dpy, DefaultRootWindow(dpy))))
		return -1;

	if (!(o = find(res, output, &c))) {
		warn("no %s connected", output ? output : "internal panel (eDP, LVDS or DSI)");
		XRRFreeScreenResources(res);
		return -1;
	}

	cur = mode_by_id(res, c->mode);
	for (int j = 0; cur && j < o->nmode; j++) {
		const XRRModeInfo *m = mode_by_id(res, o->modes[j]);
		double r;

		if (!m || m->width != cur->width || m->height != cur->height)
			continue;

		r = rate_of(m);
		if (!best || (hi ? r > best_rate : lo ? r < best_rate
		                  : dist(r, target) < dist(best_rate, target))) {
			best = m;
			best_rate = r;
		}
	}

	if (best && best->id != c->mode) {
		vinfo("%s: %.2f Hz -> %.2f Hz", o->name, rate_of(cur), best_rate);
		XRRSetCrtcConfig(dpy, res, o->crtc, CurrentTime, c->x, c->y,
		                 best->id, c->rotation, c->outputs, c->noutput);
		XFlush(dpy);
	} else if (cur) {
		vinfo("%s: already at %.2f Hz", o->name, rate_of(cur));
	}

	XRRFreeCrtcInfo(c);
	XRRFreeOutputInfo(o);
	XRRFreeScreenResources(res);
	return best_rate;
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

int
x11_rate(const char *output, char *name, size_t namesz, double *rate)
{
	(void)output;
	(void)name;
	(void)namesz;
	(void)rate;

	return -1;
}

double
x11_refresh(const char *want, const char *output)
{
	(void)want;
	(void)output;

	return -1;
}

void
x11_drain(void)
{
}

#endif
