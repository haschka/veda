/*
 * present.c - slideshow mode.
 *
 * Two windows are created on entering presentation mode: an
 * override_redirect projection window covering a->pres_mon, which shows
 * one slide at a time and morphs between slides (render_slide_morph),
 * and a presenter window on a->presenter_mon with the current slide, the
 * next one, an elapsed clock, the slide counter and the key hints. With
 * a single monitor the presenter is a normal, WM decorated window.
 *
 * Both windows draw into the back buffers of util.c, and main.c dispatches
 * Expose / key / button events to them. present_tick() from the event loop
 * drives the morph animation and keeps the clock alive; the clock is the
 * one thing here that repaints on its own, so it marks the presenter window
 * alone (redraw_one) and never the projector next to it.
 *
 * MIT License.
 */
#include "veda.h"
#include <X11/extensions/Xrandr.h>

#define HOT_W     (bar_h * 5.6) /* "exit" hot corner in the presenter window */
#define HOT_H     (bar_h * 1.4)
#define PLAIN_W   (bar_h * 45)  /* presenter window, single monitor          */
#define PLAIN_H   (bar_h * 28)
#define PLAIN_OFF (bar_h * 1.9) /* ... and how far it sits from that corner  */
#define CLOCK_FT  "DejaVu Sans Mono 44"

/* monitor names, index parallel to a->mons */
static char *mon_names[MAX_MONS];

/* the clock as the presenter window shows it right now; the window is
   repainted when it changes, not on a timer, so a second that is already
   on the screen costs nothing */
static char last_el[32];

/* ------------------------------------------------------------------ model */

static Slide *
slide_at(App *a, int idx)
{
  if(!a || a->doc.n < 1) return NULL;
  if(idx < 0) idx = 0;
  if(idx >= a->doc.n) idx = a->doc.n - 1;
  return a->doc.slides[idx];
}

static int
clamp_idx(App *a, int idx)
{
  if(idx < 0) return 0;
  if(a->doc.n < 1) return 0;
  return idx >= a->doc.n ? a->doc.n - 1 : idx;
}

/* slide shown after the current one, the current one when last */
static int
next_idx(App *a)
{
  return a->pres_index + 1 < a->doc.n ? a->pres_index + 1 : a->pres_index;
}

/* --------------------------------------------------------------- monitors */

static void
mon_set_name(int i, const char *s)
{
  if(i < 0 || i >= MAX_MONS) return;
  free(mon_names[i]);
  mon_names[i] = s ? xstrdup(s) : NULL;
}

static const char *
mon_name(App *a, int i)
{
  if(!a || i < 0 || i >= a->n_mons) return "?";
  return mon_names[i] ? mon_names[i] : "?";
}

static Monitor
mon_at(App *a, int i)
{
  int w = a->screen_w > 0 ? a->screen_w : (int)SLIDE_W;
  int h = a->screen_h > 0 ? a->screen_h : (int)SLIDE_H;
  if(a->n_mons < 1 || i < 0 || i >= a->n_mons)
    return (Monitor){ 0, 0, w, h };
  return a->mons[i];
}

/* randr < 1.5: one monitor per connected output with a running crtc */
static void
mons_from_crtcs(App *a, Window root)
{
  XRRScreenResources *res = XRRGetScreenResourcesCurrent(a->dpy, root);
  int i;

  if(!res) res = XRRGetScreenResources(a->dpy, root);
  if(!res) return;
  for(i = 0; i < res->noutput && a->n_mons < MAX_MONS; i++) {
    XRROutputInfo *oi = XRRGetOutputInfo(a->dpy, res, res->outputs[i]);
    if(!oi) continue;
    if(oi->crtc && oi->connection == RR_Connected) {
      XRRCrtcInfo *ci = XRRGetCrtcInfo(a->dpy, res, oi->crtc);
      if(ci && ci->mode != None && ci->width > 0 && ci->height > 0) {
        a->mons[a->n_mons] = (Monitor){ ci->x, ci->y,
                                        (int)ci->width, (int)ci->height };
        mon_set_name(a->n_mons, oi->name);
        a->n_mons++;
      }
      if(ci) XRRFreeCrtcInfo(ci);
    }
    XRRFreeOutputInfo(oi);
  }
  XRRFreeScreenResources(res);
}

void
present_monitors(App *a)
{
  Window root;
  int i, ev = 0, err = 0, mj = 0, mn = 0, n = 0;
  XRRMonitorInfo *mi;
  char *nm;

  for(i = 0; i < MAX_MONS; i++) mon_set_name(i, NULL);
  a->n_mons = 0;
  if(!a->dpy) {                        /* --render / --selftest */
    a->mons[0] = mon_at(a, 0);
    mon_set_name(0, "screen");
    a->n_mons = 1;
    return;
  }
  root = RootWindow(a->dpy, a->scr);
  if(XRRQueryExtension(a->dpy, &ev, &err) &&
     XRRQueryVersion(a->dpy, &mj, &mn) && (mj > 1 || (mj == 1 && mn >= 5))) {
    mi = XRRGetMonitors(a->dpy, root, True, &n);
    if(mi) {
      for(i = 0; i < n && a->n_mons < MAX_MONS; i++) {
        if(mi[i].width < 1 || mi[i].height < 1) continue;
        a->mons[a->n_mons] = (Monitor){ mi[i].x, mi[i].y,
                                        mi[i].width, mi[i].height };
        nm = mi[i].name ? XGetAtomName(a->dpy, mi[i].name) : NULL;
        mon_set_name(a->n_mons, nm ? nm : "output");
        if(nm) XFree(nm);
        a->n_mons++;
      }
      XRRFreeMonitors(mi);
    }
  }
  if(!a->n_mons) mons_from_crtcs(a, root);
  if(!a->n_mons) {                     /* no randr: the whole screen */
    a->mons[0] = (Monitor){ 0, 0, DisplayWidth(a->dpy, a->scr),
                            DisplayHeight(a->dpy, a->scr) };
    mon_set_name(0, "screen");
    a->n_mons = 1;
  }
}

/* --------------------------------------------------------------- surfaces */

/*
 * Drawing context for a presentation window: its back buffer, sized from
 * the window itself (a plain presenter window is resizable); the caller
 * draws in window pixels and buf_end() puts the frame on the screen.
 */
static cairo_t *
draw_begin(App *a, Window win, int slot, int *pw, int *ph)
{
  XWindowAttributes wa;

  *pw = *ph = 0;
  if(!a->dpy || !win) return NULL;
  if(!XGetWindowAttributes(a->dpy, win, &wa) || wa.width < 1 || wa.height < 1)
    return NULL;
  *pw = wa.width;
  *ph = wa.height;
  return buf_begin(a, win, slot, wa.width, wa.height);
}

static void
draw_end(App *a, cairo_t *cr, int slot)
{
  if(cr) cairo_destroy(cr);
  buf_end(a, slot);
  if(a->dpy) XFlush(a->dpy);
}

/* ---------------------------------------------------------------- thumbs */

/* preview of a slide, half the projection screen */
static cairo_surface_t *
thumb_for(App *a, int idx)
{
  Monitor m = mon_at(a, a->pres_mon);
  int w = m.w / 2, h = m.h / 2;
  if(w < 32) w = 32;
  if(h < 32) h = 32;
  return render_thumb(a, slide_at(a, idx), w, h);
}

static void
free_caches(App *a)
{
  if(a->prev_cur) cairo_surface_destroy(a->prev_cur);
  if(a->prev_next) cairo_surface_destroy(a->prev_next);
  a->prev_cur = a->prev_next = NULL;
}

/* current and next preview, refreshed whenever the slide changes */
static void
refresh_caches(App *a)
{
  free_caches(a);
  a->prev_cur = thumb_for(a, a->pres_index);
  a->prev_next = thumb_for(a, next_idx(a));
}

/* ----------------------------------------------------------- transitions */

static void
trans_finish(App *a)
{
  if(a->trans_from) {
    slide_free(a->trans_from);       /* obj_free of every object */
    a->trans_from = NULL;
  }
  a->trans_t0 = 0;
}

/* -------------------------------------------------------------- presenter */

/* large monospaced text (the clock); returns the height it used */
static double
draw_big(App *a, cairo_t *cr, const char *s, double x, double y,
         const Color *c)
{
  static PangoLayout *lay;
  static PangoContext *lay_ctx;
  PangoFontDescription *fd;
  int tw = 0, th = 0;

  if(!a->pctx) return bar_h;
  if(!lay || lay_ctx != a->pctx) {
    if(lay) g_object_unref(lay);
    lay = pango_layout_new(a->pctx);
    lay_ctx = a->pctx;
    fd = pango_font_description_from_string(CLOCK_FT);
    pango_layout_set_font_description(lay, fd);
    pango_font_description_free(fd);
  }
  pango_cairo_update_context(cr, a->pctx);
  pango_layout_context_changed(lay);
  pango_layout_set_text(lay, s, -1);
  pango_layout_get_pixel_size(lay, &tw, &th);
  set_color(cr, c);
  cairo_move_to(cr, x, y);
  pango_cairo_show_layout(cr, lay);
  return (th > 0 ? th : 44) + 4;
}

/* one UI row; returns the y of the next row */
static double
draw_row(cairo_t *cr, const char *s, double x, double y, double w,
         const Color *c)
{
  draw_text_mono(cr, s, x, y, w, 0, c);
  return y + bar_h;
}

/*
 * A preview of a slide inside (x, y, w, h): the image is scaled so the
 * slide itself fits the box, then framed. An empty cache leaves the
 * plain box, so the layout never jumps.
 */
static void
draw_preview(App *a, cairo_t *cr, cairo_surface_t *srf,
             double x, double y, double w, double h, const Color *frame)
{
  double sa, iw, ih, k, sw, sh;

  fill_rect(cr, x, y, w, h, &c_bg);
  if(srf && w > 0 && h > 0 &&
     (sw = cairo_image_surface_get_width(srf)) > 0 &&
     (sh = cairo_image_surface_get_height(srf)) > 0) {
    sa = a->doc.w > 0 && a->doc.h > 0 ? a->doc.w / a->doc.h : SLIDE_W / SLIDE_H;
    iw = fmin(sw, sh * sa);                  /* slide inside the thumb */
    ih = iw / sa;
    k = fmin(w / iw, h / ih);
    cairo_save(cr);
    cairo_translate(cr, x + (w - iw * k) / 2, y + (h - ih * k) / 2);
    cairo_scale(cr, k, k);
    cairo_set_source_surface(cr, srf, -(sw - iw) / 2, -(sh - ih) / 2);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
    cairo_paint(cr);
    cairo_restore(cr);
  }
  outline(cr, x, y, w, h, fmax(1, bar_h / 5), frame, 0);
}

/* elapsed projection time as MM:SS */
static void
elapsed_s(App *a, char *out, size_t n)
{
  double e = now_s() - a->pres_start;
  int mm, ss;
  if(!(e > 0)) e = 0;
  mm = (int)(e / 60);
  ss = (int)fmod(e, 60.0);
  snprintf(out, n, "%02d:%02d", mm, ss);
}

/*
 * The other half of the clock: what is left of the duration Ctrl+I put
 * on the document, negative once the talk runs over its time; *on = 0
 * when the document has no duration at all.
 */
static double
remaining_s(App *a, int *on)
{
  *on = a->doc.duration > 0;
  if(!*on) return 0;
  return a->doc.duration - (now_s() - a->pres_start);
}

/* -------------------------------------------------------------- windows */

static void
close_wins(App *a)
{
  if(!a->dpy) {
    a->win_pres = a->win_presenter = None;
    return;
  }
  buf_free(WB_PRES);
  buf_free(WB_PRESENTER);
  if(a->win_pres) XDestroyWindow(a->dpy, a->win_pres);
  if(a->win_presenter) XDestroyWindow(a->dpy, a->win_presenter);
  a->win_pres = a->win_presenter = None;
  XFlush(a->dpy);
}

static Window
new_win(App *a, int x, int y, int w, int h, int over, const char *title)
{
  static char name[] = "veda", cls[] = "Veda";
  XSetWindowAttributes swa;
  XClassHint ch;
  Window win;

  memset(&swa, 0, sizeof swa);
  swa.override_redirect = over ? True : False;
  swa.background_pixel = BlackPixel(a->dpy, a->scr);
  swa.border_pixel = BlackPixel(a->dpy, a->scr);
  swa.event_mask = ExposureMask | ButtonPressMask | ButtonReleaseMask |
                   KeyPressMask | PointerMotionMask;
  win = XCreateWindow(a->dpy, RootWindow(a->dpy, a->scr), x, y, w, h, 0,
                      DefaultDepth(a->dpy, a->scr), InputOutput,
                      DefaultVisual(a->dpy, a->scr),
                      CWOverrideRedirect | CWEventMask | CWBackPixel |
                      CWBorderPixel, &swa);
  ch.res_name = name;
  ch.res_class = cls;
  XStoreName(a->dpy, win, title);
  XSetClassHint(a->dpy, win, &ch);
  return win;
}

/* the editing windows step back for the show and return after it */
static void
chrome_windows(App *a, int map)
{
  Window w[3];
  int i;

  if(!a->dpy) return;
  w[0] = a->win_edit; w[1] = a->win_panel; w[2] = a->win_tools;
  for(i = 0; i < 3; i++)
    if(w[i]) {
      if(map) XMapRaised(a->dpy, w[i]);
      else XUnmapWindow(a->dpy, w[i]);
    }
  if(map && a->win_edit) XRaiseWindow(a->dpy, a->win_edit);
  XFlush(a->dpy);
}

void
present_enter(App *a, int idx)
{
  if(!a) return;
  /* look at the screens again: the projector is very often plugged in
     only after the editor was started, and m/p need the new list */
  present_monitors(a);
  a->pres_mon = a->n_mons > 1 ? 1 : 0;
  a->presenter_mon = 0;
  if(a->pres_mon == a->presenter_mon && a->n_mons > 1)
    a->presenter_mon = a->pres_mon == 0 ? 1 : 0;

  close_wins(a);                       /* a stale window must not linger */
  trans_finish(a);
  free_caches(a);

  a->mode = MODE_PRESENT;
  chrome_windows(a, 0);                  /* nothing may overlap the show  */
  a->pres_index = clamp_idx(a, idx);
  a->pres_start = now_s();
  a->trans_t0 = 0;
  a->trans_from = NULL;
  a->pres_black = 0;
  a->presenter_win_plain = 0;
  last_el[0] = '\0';
  refresh_caches(a);                     /* the first frame has previews  */

  if(a->dpy) {
    Monitor m = mon_at(a, a->pres_mon), pm = mon_at(a, a->presenter_mon);
    a->win_pres = new_win(a, m.x, m.y, m.w, m.h, 1, "veda - presentation");
    if(a->n_mons > 1) {
      a->win_presenter = new_win(a, pm.x, pm.y, pm.w, pm.h, 1,
                                 "veda - presenter");
    } else {
      /* one monitor: a normal window next to the projection, but never
         bigger than the screen it has to live on */
      int off = (int)PLAIN_OFF;
      int pw = pm.w > (int)PLAIN_W + 2 * off ? (int)PLAIN_W : pm.w - off;
      int ph = pm.h > (int)PLAIN_H + 2 * off ? (int)PLAIN_H : pm.h - off;
      a->presenter_win_plain = 1;      /* the WM decorates and moves it */
      a->win_presenter = new_win(a, pm.x + off, pm.y + off, pw, ph,
                                 0, "veda - presenter");
    }
    /* painted before they are mapped: a mapped but unpainted projection
       window is a black frame on the audience's screen */
    present_draw(a, W_PRES);
    present_draw(a, W_PRESENTER);
    XMapWindow(a->dpy, a->win_pres);
    XMapWindow(a->dpy, a->win_presenter);
    XRaiseWindow(a->dpy, a->win_pres);
    XRaiseWindow(a->dpy, a->win_presenter);
    /* the projection is override-redirect, so no window manager will ever
       focus it: the show has to take the keyboard itself, or neither
       Space nor Escape would reach it */
    app_focus(a->win_pres);              /* app_focus waits for the map   */
    XFlush(a->dpy);
  }
  if(a->xic) XSetICFocus(a->xic);
  msg(a, &c_ok, "presenting - <right> or SPC next, ESC or C-g leaves, "
      "m p screens, b black, r resets the clock");
  redraw(W_PRES | W_PRESENTER);
}

void
present_exit(App *a)
{
  char el[32];

  if(!a) return;
  elapsed_s(a, el, sizeof el);
  close_wins(a);
  trans_finish(a);
  free_caches(a);
  a->mode = MODE_EDIT;
  a->cur = a->pres_index;
  chrome_windows(a, 1);                  /* the editing windows come back */
  /* keyboard focus back to the editor, the override windows are gone; a
     window manager that has just re-mapped it may still be busy with it,
     and then it focuses the window itself */
  app_focus(a->win_edit);
  msg(a, &c_dim, "Presentation ended after %s", el);
  redraw(W_EDIT | W_PANEL);
}

/* -------------------------------------------------------------- content */

void
present_next(App *a, int dir)
{
  Slide *from, *cur = slide_at(a, a->pres_index);
  int i, target;

  if(!a) return;
  if(a->trans_t0 > 0) trans_finish(a);   /* snap a running morph to its end */
  target = a->pres_index + dir;
  if(target < 0 || target >= a->doc.n) {
    if(dir > 0) present_exit(a);         /* past the last slide: go back */
    return;
  }
  /* the outgoing slide is copied so its ids keep matching the new one */
  from = slide_new();
  if(cur) {
    for(i = 0; i < cur->n; i++)
      slide_add(from, obj_copy(cur->objs[i], 1), -1);
    from->has_bg = cur->has_bg;
    from->bg[0] = cur->bg[0];
    from->bg[1] = cur->bg[1];
    from->bg[2] = cur->bg[2];
  }
  a->trans_from = from;
  a->pres_index = target;
  a->trans_t0 = now_s();
  a->pres_black = 0;
  refresh_caches(a);
  redraw(W_PRES | W_PRESENTER);
}

/* the projection screen: one slide, or a morphing pair */
static void
draw_projection(App *a, cairo_t *cr, double W, double H)
{
  double t;

  fill_rect(cr, 0, 0, W, H, &c_bg);
  if(a->pres_black) return;
  if(a->trans_t0 > 0 && a->trans_from) {
    t = (now_s() - a->trans_t0) / MORPH_DUR;
    if(t > 1) t = 1;
    if(t < 0) t = 0;
    render_slide_morph(a, a->trans_from, slide_at(a, a->pres_index),
                       t, cr, W, H);
    return;
  }
  render_slide(a, slide_at(a, a->pres_index), cr, W, H);
}

/* current + next preview, clock, counter, hints, monitor labels */
static void
draw_presenter(App *a, cairo_t *cr, double W, double H)
{
  Monitor m = mon_at(a, a->pres_mon), pm = mon_at(a, a->presenter_mon);
  double bh, lx, lcol, rx, rw, ny, nh, cy;
  char buf[256];

  fill_rect(cr, 0, 0, W, H, &c_bg);
  bh = H - bar_h - 3 * pad;
  lx = pad;
  lcol = (W - 3 * pad) * 0.6;                     /* left 60 % */
  rx = lx + lcol + pad;
  rw = W - rx - pad;
  if(lcol < 0) lcol = 0;
  if(rw < 0) rw = 0;

  draw_preview(a, cr, a->prev_cur, lx, pad, lcol, bh, &c_accent);

  draw_text(cr, "next", rx, pad, fmax(rw - HOT_W, 0), 0, &c_dim);
  ny = HOT_H + pad;           /* below the EXIT corner, never under it */
  nh = bh * 0.3;
  draw_preview(a, cr, a->prev_next, rx, ny, rw, nh, &c_frame);

  cy = ny + nh + pad;
  elapsed_s(a, buf, sizeof buf);
  cy += draw_big(a, cr, buf, rx, cy, a->pres_black ? &c_err : &c_fg);
  {
    int on = 0;
    double rem = remaining_s(a, &on);
    if(on){                           /* counts on, then off, in red */
      double ab = rem < 0 ? -rem : rem;
      snprintf(buf, sizeof buf, "%s%02d:%02d", rem < 0 ? "-" : "",
               (int)(ab / 60), (int)fmod(ab, 60.0));
      cy = draw_row(cr, buf, rx, cy, rw,
                    rem < 0 ? &c_err : (rem < 60 ? &c_warn : &c_dim));
    }
  }
  snprintf(buf, sizeof buf, "%d / %d", a->doc.n ? a->pres_index + 1 : 0,
           a->doc.n);
  cy = draw_row(cr, buf, rx, cy, rw, &c_text);
  if(a->pres_black) cy = draw_row(cr, "black", rx, cy, rw, &c_err);
  cy = draw_row(cr, "<right> SPC click next   <left> previous   ESC q leave", rx, cy,
                rw, &c_dim);
  cy = draw_row(cr, "b black   r reset clock   m/p switch screens", rx, cy,
                rw, &c_dim);
  snprintf(buf, sizeof buf, "proj: %s %dx%d  pres: %s %dx%d",
           mon_name(a, a->pres_mon), m.w, m.h,
           mon_name(a, a->presenter_mon), pm.w, pm.h);
  draw_row(cr, buf, rx, cy, rw, &c_dim);

  /* the EXIT hot corner, top right, mirrors the click target */
  fill_rect(cr, W - HOT_W, 0, HOT_W, HOT_H, &c_bg);
  outline(cr, W - HOT_W, 0, HOT_W, HOT_H, lw, &c_grid, 0);
  draw_text(cr, "exit", W - HOT_W, 0, HOT_W, 1, &c_dim);
  bottom_bar_draw(a, cr, W_PRESENTER, H - bar_h, W, "show", &c_ok, NULL);
}

void
present_draw(App *a, int which)
{
  cairo_t *cr;
  int w = 0, h = 0;

  if(!a || !a->dpy) return;
  if(which == W_PRES) {
    cr = draw_begin(a, a->win_pres, WB_PRES, &w, &h);
    if(!cr) return;
    draw_projection(a, cr, w, h);
    draw_end(a, cr, WB_PRES);
    return;
  }
  if(which == W_PRESENTER) {
    cr = draw_begin(a, a->win_presenter, WB_PRESENTER, &w, &h);
    if(!cr) return;
    draw_presenter(a, cr, w, h);
    draw_end(a, cr, WB_PRESENTER);
    elapsed_s(a, last_el, sizeof last_el);   /* what is on screen now */
  }
}

/* -------------------------------------------------------------- the loop */

void
present_tick(App *a, double now)
{
  if(!a || a->mode != MODE_PRESENT) return;
  if(a->trans_t0 > 0) {
    if(now - a->trans_t0 >= MORPH_DUR) {
      trans_finish(a);
      a->cur = a->pres_index;
      redraw(W_PRES | W_PRESENTER);
      return;
    }
    redraw(W_PRES);                    /* keep the morph running */
    return;
  }
  {
    char el[32];
    elapsed_s(a, el, sizeof el);
    if(strcmp(el, last_el))            /* the printed second changed: the
                                          presenter window alone shows it */
      redraw_one(W_PRESENTER);
  }
}

/* ------------------------------------------------------------ navigation */

/* put one of the two windows on the monitor its index says */
static void
place_win(App *a, int projection)
{
  Window win = projection ? a->win_pres : a->win_presenter;
  Monitor m = mon_at(a, projection ? a->pres_mon : a->presenter_mon);

  if(!a->dpy || !win) return;
  if(projection || !a->presenter_win_plain)
    XMoveResizeWindow(a->dpy, win, m.x, m.y, m.w, m.h);
  else
    XMoveWindow(a->dpy, win, m.x + (int)PLAIN_OFF, m.y + (int)PLAIN_OFF);
  XRaiseWindow(a->dpy, win);
}

/*
 * m / p: hand the projection or the presenter window to the next screen.
 * With exactly two screens there is no "next" that is not the other
 * window's own, and what a two screen user means is swap: the windows
 * trade places. (A plain one-forward-one-back cycle used to cancel
 * itself out there and nothing moved.)
 */
static void
cycle_mon(App *a, int projection)
{
  int *sel = projection ? &a->pres_mon : &a->presenter_mon;
  int *oth = projection ? &a->presenter_mon : &a->pres_mon;

  if(a->n_mons < 2) {
    msg(a, &c_dim, "only one screen - there is nothing to switch");
    return;
  }
  if(a->n_mons == 2) {                    /* the only real choice: swap */
    int t = *sel;
    *sel = *oth;
    *oth = t;
  } else {
    int i = *sel;
    do { i = (i + 1) % a->n_mons; } while(i == *oth);
    *sel = i;
  }
  place_win(a, 1); place_win(a, 0);       /* a swap moves both windows */
  XFlush(a->dpy);
  refresh_caches(a);                      /* previews follow the new screen */
  msg(a, &c_ok, "%s shows the presentation - %s the presenter",
      mon_name(a, a->pres_mon), mon_name(a, a->presenter_mon));
  redraw(W_PRES | W_PRESENTER);
}

void
present_key(App *a, XKeyEvent *e, int which)
{
  char buf[32];
  KeySym ks = NoSymbol;
  int n, c = 0;

  (void)which;                           /* keys work on both windows */
  if(!a || !e || e->type != KeyPress) return;
  n = im_lookup(a, e, buf, sizeof buf - 1, &ks);
  if(n > 0) buf[n] = 0;
  else buf[0] = 0;
  c = (unsigned char)buf[0];
  if(c >= 'A' && c <= 'Z') c += 'a' - 'A';
  if(e->state & ControlMask) {           /* emacs's keys work here too */
    if(ks == XK_g) { present_exit(a); return; }
    if(ks == XK_n || ks == XK_f || ks == XK_v) { present_next(a, 1); return; }
    if(ks == XK_p || ks == XK_b) { present_next(a, -1); return; }
    return;
  }

  switch(ks) {
  case XK_Right: case XK_Down: case XK_Next: case XK_Return: case XK_space:
  case XK_KP_Space: case XK_KP_Page_Down:
    present_next(a, 1); return;
  case XK_Left: case XK_Up: case XK_BackSpace: case XK_Prior:
  case XK_KP_Page_Up:
    present_next(a, -1); return;
  case XK_Escape:
    present_exit(a); return;
  default: break;
  }

  if(!c) {                               /* no char: fall back to keysym */
    if(ks >= XK_a && ks <= XK_z) c = (int)ks;
    else if(ks >= XK_A && ks <= XK_Z) c = (int)ks - 'A' + 'a';
  }
  switch(c) {
  case ' ': present_next(a, 1); break;
  case 'q': present_exit(a); break;
  case 'b':
    a->pres_black = !a->pres_black;
    redraw(W_PRES | W_PRESENTER);
    break;
  case 'r':
    a->pres_start = now_s();
    msg(a, &c_dim, "clock reset");
    redraw_one(W_PRESENTER);
    break;
  case 'm': cycle_mon(a, 1); break;
  case 'p': cycle_mon(a, 0); break;
  default: break;
  }
}

void
present_button(App *a, XButtonEvent *e, int which)
{
  XWindowAttributes wa;
  int hot = 0;

  if(!a || !e || e->type != ButtonPress) return;
  if(which == W_PRESENTER) {
    /* the dim EXIT box in the top right corner quits */
    if(a->dpy && e->window && XGetWindowAttributes(a->dpy, e->window, &wa))
      hot = e->x >= wa.width - (int)HOT_W && e->y < (int)HOT_H;
    if(e->button == Button1) {
      if(hot) present_exit(a);
      else present_next(a, 1);
    } else if(e->button == Button3)
      present_next(a, -1);
    return;
  }
  if(which != W_PRES) return;
  if(e->button == Button1) present_next(a, 1);
  else if(e->button == Button3) present_next(a, -1);
}
