/*
 * model.c - document model for Veda: objects, slides, JSON persistence,
 * asset path resolution, geometry and undo snapshots.
 *
 * Pure data: no X, no drawing. Coordinates are slide units and rotation
 * is around the center of the object box.
 *
 * MIT License.
 */
#include "veda.h"

#include <errno.h>
#include <fcntl.h>
#include <time.h>
#include <unistd.h>
#include <jansson.h>
#include <gdk-pixbuf/gdk-pixbuf.h>

#define NELEM(a) ((int)(sizeof(a) / sizeof *(a)))

/* ---------------------------------------------------------------- errors */

static char errmsg[1024];

__attribute__((format(printf, 1, 2)))
static void errf(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(errmsg, sizeof errmsg, fmt, ap);
  va_end(ap);
}

/* append a note: skipped items must not hide the document itself */
__attribute__((format(printf, 1, 2)))
static void warnf(const char *fmt, ...) {
  size_t n = strlen(errmsg);
  if (n + 3 >= sizeof errmsg) return;                /* full: drop it */
  if (n) { errmsg[n] = ';'; errmsg[n + 1] = ' '; errmsg[n + 2] = 0; n += 2; }
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(errmsg + n, sizeof errmsg - n, fmt, ap);
  va_end(ap);
}

const char *model_err(void) { return errmsg; }

/* ------------------------------------------------------------------ ids */

void new_id(char out[33]) {
  unsigned char b[16];
  int ok = 0, fd = open("/dev/urandom", O_RDONLY);

  if (fd >= 0) {
    ok = read(fd, b, sizeof b) == (ssize_t)sizeof b;
    close(fd);
  }
  if (!ok) {                        /* last resort: weak time seeded rng */
    unsigned long s = (unsigned long)time(NULL) / 4 + (unsigned long)out;
    for (int i = 0; i < 16; i++) {
      s = s * 6364136223846793005UL + 1442695040888963407UL;
      b[i] = (unsigned char)(s >> 33);
    }
  }
  b[6] = (unsigned char)((b[6] & 0x0f) | 0x40);   /* uuid version 4   */
  b[8] = (unsigned char)((b[8] & 0x3f) | 0x80);   /* RFC 4122 variant */
  for (int i = 0; i < 16; i++) {
    out[2 * i]     = "0123456789abcdef"[b[i] >> 4];
    out[2 * i + 1] = "0123456789abcdef"[b[i] & 15];
  }
  out[32] = 0;
}

/* --------------------------------------------------------------- objects */

Obj *obj_new(ObjType t) {
  Obj *o = xmalloc(sizeof *o);
  memset(o, 0, sizeof *o);
  new_id(o->id);
  o->type = t;
  o->a = 1;
  o->r = o->g = o->b = 1;            /* white ink: slides default to dark */

  switch (t) {
  case OBJ_TEXT:
    o->text = xstrdup("");
    o->font = xstrdup("Sans 32");
    o->align = ALIGN_LEFT;
    o->w = 480;
    o->h = 100;
    break;
  case OBJ_SHAPE:
    /*
     * A new shape is a closed one, and it starts filled with its own ink
     * so that it looks the same as before the fill got its own colour.
     * line and arrow are stroked primitives: whoever makes one clears fa
     * again, and a fill of theirs is never drawn or hit-tested anyway.
     */
    o->shape = SHAPE_RECT;
    o->fr = o->r;
    o->fg = o->g;
    o->fb = o->b;
    o->fa = 1;
    o->stroke_w = 3;
    break;
  case OBJ_IMAGE:
  case OBJ_SVG:
    o->path = xstrdup("");
    break;
  }
  return o;
}

Obj *obj_copy(const Obj *o, int keep_id) {
  if (!o) return NULL;
  Obj *c = xmalloc(sizeof *c);
  memcpy(c, o, sizeof *c);
  c->text = o->text ? xstrdup(o->text) : NULL;
  c->font = o->font ? xstrdup(o->font) : NULL;
  c->path = o->path ? xstrdup(o->path) : NULL;
  if (!keep_id) new_id(c->id);
  return c;
}

void obj_free(Obj *o) {
  if (!o) return;
  free(o->text);
  free(o->font);
  free(o->path);
  free(o);
}

/* --------------------------------------------------------------- slides */

Slide *slide_new(void) {
  Slide *s = xmalloc(sizeof *s);
  memset(s, 0, sizeof *s);
  new_id(s->id);
  s->bg[0] = s->bg[1] = s->bg[2] = 0;          /* nebu dark by default    */
  s->has_bg = 1;
  return s;
}

void slide_free(Slide *s) {
  if (!s) return;
  for (int i = 0; i < s->n; i++) obj_free(s->objs[i]);
  free(s->objs);
  free(s);
}

void slide_add(Slide *s, Obj *o, int at) {
  if (!s || !o) return;
  if (s->n == s->cap) {
    s->cap = s->cap ? s->cap * 2 : 8;
    s->objs = xrealloc(s->objs, (size_t)s->cap * sizeof *s->objs);
  }
  if (at < 0 || at > s->n) at = s->n;
  memmove(s->objs + at + 1, s->objs + at,
          (size_t)(s->n - at) * sizeof *s->objs);
  s->objs[at] = o;
  s->n++;
}

Obj *slide_del(Slide *s, int i) {
  if (!s || i < 0 || i >= s->n) return NULL;
  Obj *o = s->objs[i];
  memmove(s->objs + i, s->objs + i + 1,
          (size_t)(s->n - i - 1) * sizeof *s->objs);
  s->n--;
  return o;
}

Obj *slide_find_id(Slide *s, const char *id) {
  if (!s || !id) return NULL;
  for (int i = 0; i < s->n; i++)
    if (!strcmp(s->objs[i]->id, id)) return s->objs[i];
  return NULL;
}

/* ------------------------------------------------------------- documents */

void doc_init(Doc *d) {
  memset(d, 0, sizeof *d);
  d->w = SLIDE_W;
  d->h = SLIDE_H;
  d->master = slide_new();
  d->path[0] = 0;
}

/* frees content, keeps the file name (an undo must not forget it) */
void doc_free(Doc *d) {
  if (!d) return;
  for (int i = 0; i < d->n; i++) slide_free(d->slides[i]);
  free(d->slides);
  slide_free(d->master);
  d->slides = NULL;
  d->n = d->cap = 0;
  d->master = NULL;
  d->w = SLIDE_W;
  d->h = SLIDE_H;
  d->dirty = 0;
}

static void doc_slide_add(Doc *d, Slide *s) {
  if (d->n == d->cap) {
    d->cap = d->cap ? d->cap * 2 : 8;
    d->slides = xrealloc(d->slides, (size_t)d->cap * sizeof *d->slides);
  }
  d->slides[d->n++] = s;
}

void doc_reset(Doc *d) {
  doc_free(d);
  d->path[0] = 0;
  d->master = slide_new();
  doc_slide_add(d, slide_new());
  d->dirty = 0;
}

/* ---------------------------------------------------------------- paths */

/* "~" and "~/x" -> $HOME/...; anything else is only copied */
static char *expandq(const char *p) {
  const char *home;
  char *r;
  size_t n;

  if (!p || p[0] != '~') return xstrdup(p ? p : "");
  if (!p[1]) {                                   /* "~" alone -> $HOME */
    home = getenv("HOME");
    return xstrdup(home ? home : "");
  }
  if (p[1] != '/') return xstrdup(p);            /* ~user: not our business */
  home = getenv("HOME");
  if (!home) home = "";
  n = strlen(home) + strlen(p) + 1;
  r = xmalloc(n);
  snprintf(r, n, "%s/%s", home, p + 2);
  return r;
}

/* absolute, ~ expanded, canonical when realpath() resolves it */
static char *abspath(const char *p) {
  char *e = expandq(p), *r;
  char real[PATH_MAX], cwd[PATH_MAX];

  if (realpath(e, real)) {
    r = xstrdup(real);
  } else if (e[0] == '/') {
    r = xstrdup(e);
  } else if (getcwd(cwd, sizeof cwd)) {
    size_t n = strlen(cwd) + strlen(e) + 2;
    r = xmalloc(n);
    snprintf(r, n, "%s/%s", cwd, e);
  } else {
    r = xstrdup(e);
  }
  free(e);
  return r;
}

static void setpath(Doc *d, const char *p) {
  size_t n = strlen(p);
  if (n >= sizeof d->path) n = sizeof d->path - 1;
  memcpy(d->path, p, n);
  d->path[n] = 0;
}

char *doc_resolve(Doc *d, const char *path) {
  if (!path || !*path) return NULL;
  char *p = expandq(path);
  if (p[0] == '/' || !d || !d->path[0]) return p;

  char dir[PATH_MAX];
  size_t n = strlen(d->path);
  if (n >= sizeof dir) { free(p); return NULL; }
  memcpy(dir, d->path, n + 1);
  char *slash = strrchr(dir, '/');
  if (!slash) strcpy(dir, ".");
  else if (slash == dir) dir[1] = 0;                /* "/f.veda" -> "/" */
  else *slash = 0;

  size_t m = strlen(dir) + strlen(p) + 2;
  char *r = xmalloc(m);
  if (dir[1] == 0 && dir[0] == '/') snprintf(r, m, "/%s", p);
  else snprintf(r, m, "%s/%s", dir, p);
  free(p);
  return r;
}

/* ------------------------------------------------------------ json out */

static const char *const type_names[]  = { "text", "image", "shape", "svg" };
static const char *const shape_names[] = {
  /* SHAPE_RECT, ELLIPSE, LINE, ARROW, RRECT, TRI, STAR */
  "rect", "ellipse", "line", "arrow", "rrect", "tri", "star"
};
static const char *const align_names[] = { "left", "center", "right" };

static json_t *jr(double v) { return json_real(isfinite(v) ? v : 0); }

/* 5 decimals are plenty for an angle and keeps files readable */
static json_t *jr5(double v) {
  return jr(isfinite(v) ? round(v * 1e5) / 1e5 : 0);
}

static json_t *jcolarr(double r, double g, double b, double a) {
  json_t *j = json_array();
  json_array_append_new(j, jr(r));
  json_array_append_new(j, jr(g));
  json_array_append_new(j, jr(b));
  json_array_append_new(j, jr(a));
  return j;
}

static json_t *obj_to_json(const Obj *o) {
  json_t *j = json_object();

  json_object_set_new(j, "id", json_string(o->id));
  json_object_set_new(j, "type", json_string(
      o->type >= 0 && o->type < NELEM(type_names)
        ? type_names[o->type] : "shape"));
  if (o->type == OBJ_SHAPE)
    json_object_set_new(j, "shape", json_string(
        o->shape >= 0 && o->shape < NELEM(shape_names)
          ? shape_names[o->shape] : "rect"));

  json_object_set_new(j, "x", jr(o->x));
  json_object_set_new(j, "y", jr(o->y));
  json_object_set_new(j, "w", jr(o->w));
  json_object_set_new(j, "h", jr(o->h));
  json_object_set_new(j, "rot", jr5(o->rot));
  json_object_set_new(j, "line_up", json_integer(o->line_up != 0));

  if (o->type == OBJ_TEXT) {
    json_object_set_new(j, "text", json_string(o->text ? o->text : ""));
    json_object_set_new(j, "font", json_string(o->font ? o->font : ""));
  }
  json_object_set_new(j, "align", json_string(
      o->align >= 0 && o->align < NELEM(align_names)
        ? align_names[o->align] : "left"));
  if (o->type == OBJ_TEXT)
    json_object_set_new(j, "rtl", json_integer(o->rtl != 0));

  json_object_set_new(j, "color", jcolarr(o->r, o->g, o->b, o->a));
  if (o->type == OBJ_SHAPE) {
    /* the fill is a colour of its own with an alpha of its own, so a
       shape can be a transparent wash behind an opaque outline */
    json_object_set_new(j, "fill", jcolarr(o->fr, o->fg, o->fb, o->fa));
    json_object_set_new(j, "stroke", jr(o->stroke_w));
  }
  if (o->type == OBJ_IMAGE || o->type == OBJ_SVG)
    json_object_set_new(j, "path", json_string(o->path ? o->path : ""));
  return j;
}

static json_t *slide_to_json(const Slide *s) {
  json_t *j = json_object(), *bg = json_array(), *objs = json_array();

  json_object_set_new(j, "id", json_string(s->id));
  for (int i = 0; i < 3; i++) json_array_append_new(bg, jr(s->bg[i]));
  json_object_set_new(j, "bg", bg);
  for (int i = 0; i < s->n; i++)
    json_array_append_new(objs, obj_to_json(s->objs[i]));
  json_object_set_new(j, "objs", objs);
  return j;
}

char *doc_to_json(Doc *d) {
  json_t *root = json_object(), *slides = json_array();
  Slide *fresh = NULL, *m = d->master;
  char *s;

  if (!m) m = fresh = slide_new();
  json_object_set_new(root, DOC_MAGIC, json_integer(DOC_VERSION));
  json_object_set_new(root, "w", jr(d->w));
  json_object_set_new(root, "h", jr(d->h));
  if (d->duration > 0)
    json_object_set_new(root, "duration", json_integer((int)d->duration));
  json_object_set_new(root, "master", slide_to_json(m));
  for (int i = 0; i < d->n; i++)
    json_array_append_new(slides, slide_to_json(d->slides[i]));
  json_object_set_new(root, "slides", slides);

  s = json_dumps(root, JSON_INDENT(2) | JSON_PRESERVE_ORDER);
  json_decref(root);
  slide_free(fresh);
  if (!s) errf("out of memory while writing json");
  return s;
}

/* -------------------------------------------------------------- json in */

static double jnum(const json_t *v, double def) {
  if (json_is_real(v)) return json_real_value(v);
  if (json_is_integer(v)) return (double)json_integer_value(v);
  return def;
}

static double jget(const json_t *o, const char *k, double def) {
  return jnum(json_object_get(o, k), def);
}

static int jflag(const json_t *o, const char *k, int def) {
  const json_t *v = json_object_get(o, k);
  if (json_is_boolean(v)) return json_is_true(v) ? 1 : 0;
  if (json_is_integer(v)) return json_integer_value(v) != 0;
  return def;
}

static const char *jgets(const json_t *o, const char *k) {
  const json_t *v = json_object_get(o, k);
  return json_is_string(v) ? json_string_value(v) : NULL;
}

static char *jstr(const json_t *o, const char *k) {
  const char *s = jgets(o, k);
  return s ? xstrdup(s) : NULL;
}

/* name -> index in names; def when absent or unknown */
static int jenum(const json_t *o, const char *k, const char *const *names,
                 int n, int def) {
  const char *s = jgets(o, k);
  if (!s) return def;
  for (int i = 0; i < n; i++)
    if (!strcmp(s, names[i])) return i;
  return def;
}

static void jgetcol(const json_t *o, const char *k,
                    double *r, double *g, double *b, double *a) {
  const json_t *v = json_object_get(o, k);
  if (!json_is_array(v) || json_array_size(v) < 3) return;
  *r = jnum(json_array_get(v, 0), *r);
  *g = jnum(json_array_get(v, 1), *g);
  *b = jnum(json_array_get(v, 2), *b);
  if (json_array_size(v) >= 4) *a = jnum(json_array_get(v, 3), *a);
}

static double fin(double v, double def) { return isfinite(v) ? v : def; }

/*
 * The fill of an object, after its ink: a current file states it outright
 * as [r, g, b, a], an old one has no "fill" at all and says with the
 * "filled" flag whether the shape was filled in its ink colour. Reading
 * both keeps every .veda file on disk as it looks.
 */
static void fill_from_json(const json_t *j, Obj *o) {
  if (json_is_array(json_object_get(j, "fill"))) {
    jgetcol(j, "fill", &o->fr, &o->fg, &o->fb, &o->fa);
  } else {
    o->fr = o->r;
    o->fg = o->g;
    o->fb = o->b;
    o->fa = jflag(j, "filled", o->fa > 0) ? 1 : 0;
  }
  if (!(o->fa > 0)) o->fa = 0;              /* NaN and negatives are out */
  else if (o->fa > 1.0) o->fa = 1.0;        /* a hand written file may ask
                                               for more than opaque      */
}

static Obj *obj_from_json(const json_t *j) {
  const char *s = jgets(j, "type");
  char *str;
  int ti = jenum(j, "type", type_names, NELEM(type_names), -1);

  if (ti < 0) {
    warnf("skipped object: unknown type \"%s\"", s ? s : "(missing)");
    return NULL;
  }
  Obj *o = obj_new((ObjType)ti);

  s = jgets(j, "id");
  if (s && *s && strlen(s) < sizeof o->id) strcpy(o->id, s);

  o->x = fin(jget(j, "x", o->x), 0);
  o->y = fin(jget(j, "y", o->y), 0);
  o->w = fin(jget(j, "w", o->w), 0);
  o->h = fin(jget(j, "h", o->h), 0);
  o->rot = fin(jget(j, "rot", o->rot), 0);
  o->line_up = jflag(j, "line_up", o->line_up);
  o->align = jenum(j, "align", align_names, NELEM(align_names), o->align);
  o->rtl = jflag(j, "rtl", o->rtl);
  jgetcol(j, "color", &o->r, &o->g, &o->b, &o->a);
  fill_from_json(j, o);

  if ((str = jstr(j, "text"))) { free(o->text); o->text = str; }
  if ((str = jstr(j, "font"))) { free(o->font); o->font = str; }
  if ((str = jstr(j, "path"))) { free(o->path); o->path = str; }

  if (o->type == OBJ_SHAPE) {
    int sh = jenum(j, "shape", shape_names, NELEM(shape_names), -1);
    if (sh >= 0) o->shape = (ShapeKind)sh;
    else if (json_object_get(j, "shape")) warnf("unknown shape, using rect");
    o->stroke_w = fin(jget(j, "stroke", o->stroke_w), 0);
  }
  return o;
}

static Slide *slide_from_json(const json_t *j) {
  Slide *s = slide_new();
  if (!j) return s;

  const char *id = jgets(j, "id");
  if (id && *id && strlen(id) < sizeof s->id) strcpy(s->id, id);

  const json_t *bg = json_object_get(j, "bg");
  if (json_is_array(bg) && json_array_size(bg) >= 3) {
    for (int i = 0; i < 3; i++)
      s->bg[i] = jnum(json_array_get(bg, (size_t)i), s->bg[i]);
    s->has_bg = 1;
  } else {
    s->has_bg = 0;
  }

  const json_t *objs = json_object_get(j, "objs");
  if (json_is_array(objs)) {
    for (size_t i = 0; i < json_array_size(objs); i++) {
      const json_t *oj = json_array_get(objs, i);
      Obj *o;
      if (!json_is_object(oj)) {
        warnf("object %zu is not an object", i + 1);
        continue;
      }
      o = obj_from_json(oj);
      if (o) slide_add(s, o, -1);
    }
  } else if (objs) {
    warnf("\"objs\" is not an array");
  }
  return s;
}

int doc_from_json(Doc *d, const char *json) {
  json_error_t je;
  errmsg[0] = 0;

  json_t *root = json_loads(json ? json : "", 0, &je);
  if (!root) { errf("json error on line %d: %s", je.line, je.text); return -1; }
  if (!json_is_object(root)) {
    errf("not a %s document: root is not an object", APP_NAME);
    json_decref(root);
    return -1;
  }
  if (!json_object_get(root, DOC_MAGIC)) {
    errf("not a %s document: no \"" DOC_MAGIC "\" version key", APP_NAME);
    json_decref(root);
    return -1;
  }
  const json_t *slides = json_object_get(root, "slides");
  if (!json_is_array(slides)) {
    errf("\"slides\" missing or not an array");
    json_decref(root);
    return -1;
  }

  doc_free(d);
  d->w = jnum(json_object_get(root, "w"), SLIDE_W);
  d->h = jnum(json_object_get(root, "h"), SLIDE_H);
  d->duration = jnum(json_object_get(root, "duration"), 0);
  if (!(d->duration >= 0)) d->duration = 0;
  if (!(d->w > 0) || !isfinite(d->w)) d->w = SLIDE_W;
  if (!(d->h > 0) || !isfinite(d->h)) d->h = SLIDE_H;

  const json_t *mj = json_object_get(root, "master");
  if (mj && !json_is_object(mj)) warnf("\"master\" is not an object");
  d->master = slide_from_json(json_is_object(mj) ? mj : NULL);

  for (size_t i = 0; i < json_array_size(slides); i++) {
    const json_t *sj = json_array_get(slides, i);
    if (!json_is_object(sj)) {
      warnf("slide %zu is not an object, using an empty one", i + 1);
      doc_slide_add(d, slide_new());
      continue;
    }
    doc_slide_add(d, slide_from_json(sj));
  }

  json_decref(root);
  d->dirty = 0;
  return 0;
}

/* ------------------------------------------------------------ files, undo */

int doc_save(Doc *d, const char *path) {
  const char *p = (path && *path) ? path : d->path;
  char *s, *full;
  char tmp[PATH_MAX + 8];
  size_t len;
  FILE *f;
  int bad;

  if (!p || !*p) { errf("no file name given"); return -1; }
  s = doc_to_json(d);
  if (!s) return -1;
  full = abspath(p);
  if (strlen(full) + 5 >= sizeof tmp) {
    errf("file name too long");
    free(s); free(full);
    return -1;
  }
  snprintf(tmp, sizeof tmp, "%s.tmp", full);

  f = fopen(tmp, "wb");
  if (!f) {
    errf("cannot write %s: %s", tmp, strerror(errno));
    free(s); free(full);
    return -1;
  }
  len = strlen(s);
  bad = fwrite(s, 1, len, f) != len || fclose(f) != 0;
  free(s);
  if (bad || rename(tmp, full) != 0) {
    errf("cannot save %s: %s", full, strerror(errno));
    remove(tmp);
    free(full);
    return -1;
  }
  setpath(d, full);                            /* absolute, canonical */
  free(full);
  d->dirty = 0;
  return 0;
}

int doc_open(Doc *d, const char *path) {
  char *full, *buf;
  size_t got;
  long sz;
  FILE *f;
  int ioerr;

  if (!path || !*path) { errf("no file name given"); return -1; }
  full = abspath(path);
  f = fopen(full, "rb");
  if (!f) {
    errf("cannot open %s: %s", full, strerror(errno));
    free(full);
    return -1;
  }
  fseek(f, 0, SEEK_END);
  sz = ftell(f);
  fseek(f, 0, SEEK_SET);
  if (sz < 0) {
    errf("cannot read %s: %s", full, strerror(errno));
    fclose(f); free(full);
    return -1;
  }
  buf = xmalloc((size_t)sz + 1);
  got = fread(buf, 1, (size_t)sz, f);
  buf[got] = 0;
  ioerr = ferror(f) != 0;
  fclose(f);

  if (ioerr) {
    errf("cannot read %s: %s", full, strerror(errno));
    free(buf); free(full);
    return -1;
  }
  if (doc_from_json(d, buf) != 0) { free(buf); free(full); return -1; }
  free(buf);
  setpath(d, full);
  free(full);
  d->dirty = 0;
  return 0;
}

void undo_push(App *a) {
  char *s = doc_to_json(&a->doc);
  if (!s) return;
  if (a->undos_n >= UNDO_MAX) {                    /* drop the oldest */
    free(a->undos[0]);
    for (int i = 1; i < UNDO_MAX; i++) a->undos[i - 1] = a->undos[i];
    a->undos[UNDO_MAX - 1] = s;
  } else {
    a->undos[a->undos_n++] = s;
  }
}

int undo_undo(App *a) {
  if (a->undos_n <= 0) return 0;
  char *s = a->undos[--a->undos_n];
  int ok;
  a->undos[a->undos_n] = NULL;             /* ours now */
  ok = doc_from_json(&a->doc, s) == 0;
  free(s);
  if (!ok) return 0;
  if (a->cur > a->doc.n - 1) a->cur = a->doc.n - 1;
  if (a->cur < 0) a->cur = 0;
  a->doc.dirty = 1;
  return 1;
}

/* ------------------------------------------------------------ geometry */

/* local point of the unrotated box -> world coordinates */
/* the unrotated point (lx, ly) of o's box, in slide coordinates */
void obj_wpt(const Obj *o, double lx, double ly, double *wx, double *wy) {
  double cx = o->x + o->w / 2, cy = o->y + o->h / 2;
  double c = cos(o->rot), s = sin(o->rot);
  double dx = lx - cx, dy = ly - cy;
  *wx = cx + dx * c - dy * s;
  *wy = cy + dx * s + dy * c;
}

void obj_bbox(Obj *o, double out[4]) {
  double x0 = 1e300, y0 = 1e300, x1 = -1e300, y1 = -1e300;

  for (int i = 0; i < 4; i++) {
    double lx = (i & 1) ? o->x + o->w : o->x;
    double ly = (i & 2) ? o->y + o->h : o->y;
    double wx, wy;
    obj_wpt(o, lx, ly, &wx, &wy);
    if (wx < x0) x0 = wx;
    if (wx > x1) x1 = wx;
    if (wy < y0) y0 = wy;
    if (wy > y1) y1 = wy;
  }
  out[0] = x0; out[1] = y0; out[2] = x1; out[3] = y1;
}

void obj_handle_pts(const Obj *o, double pts[N_HANDLES][2]) {
  static const double fx[N_HANDLES] = { 0, 1, 1, 0, .5, 1, .5, 0, .5 };
  static const double fy[N_HANDLES] = { 0, 0, 1, 1, 0, .5, 1, .5, 0 };

  for (int i = 0; i < N_HANDLES; i++) {
    double lx = o->x + fx[i] * o->w;
    double ly = o->y + fy[i] * o->h;
    if (i == H_ROTATE) ly = o->y - 30;      /* stalk above the top edge */
    obj_wpt(o, lx, ly, &pts[i][0], &pts[i][1]);
  }
}

static double dist_seg(double px, double py, double ax, double ay,
                       double bx, double by) {
  double vx = bx - ax, vy = by - ay;
  double len2 = vx * vx + vy * vy;
  double t = len2 > 0 ? ((px - ax) * vx + (py - ay) * vy) / len2 : 0;
  double dx, dy;
  if (t < 0) t = 0;
  if (t > 1) t = 1;
  dx = px - (ax + t * vx);
  dy = py - (ay + t * vy);
  return sqrt(dx * dx + dy * dy);
}

int obj_hit_ex(const Obj *o, double x, double y, double slop) {
  double cx = o->x + o->w / 2, cy = o->y + o->h / 2;
  double c = cos(o->rot), s = sin(o->rot);
  double dx = x - cx, dy = y - cy;
  int shape = (o->type == OBJ_SHAPE);
  /*
   * Only a fill makes the inside of a shape clickable: an outline-only
   * shape is a hairline as far as the pointer is concerned, so what is
   * under it stays reachable. line and arrow are stroked primitives and
   * never have a fill, so their band always counts.
   */
  int filled = shape && o->fa > 0;

  /* work in the box frame: rotate the point by -rot around the center */
  double px = cx + dx * c + dy * s - o->x;
  double py = cy - dx * s + dy * c - o->y;

  if (slop < 0) slop = 0;

  if (shape && (o->shape == SHAPE_LINE || o->shape == SHAPE_ARROW)) {
    double y0 = 0, y1 = o->h;
    if (o->line_up) { y0 = o->h; y1 = 0; }          /* BL -> TR */
    double tol = slop + fabs(o->stroke_w) / 2;
    return dist_seg(px, py, 0, y0, o->w, y1) <= tol;
  }

  double band = slop;
  if (shape && !filled) band += fabs(o->stroke_w);

  if (shape && o->shape == SHAPE_ELLIPSE) {
    double rx = o->w / 2 + band, ry = o->h / 2 + band;
    double ux, uy;
    if (!(rx > 0) || !(ry > 0)) return 0;
    ux = (px - o->w / 2) / rx;
    uy = (py - o->h / 2) / ry;
    if (ux * ux + uy * uy > 1) return 0;             /* past the outer edge */
    if (filled) return 1;
    rx = o->w / 2 - band;                           /* outline only: the ring */
    ry = o->h / 2 - band;                           /* between the two        */
    if (!(rx > 0) || !(ry > 0)) return 1;            /* band wider than the */
    ux = (px - o->w / 2) / rx;                       /* ellipse: all of it  */
    uy = (py - o->h / 2) / ry;
    return ux * ux + uy * uy >= 1;
  }

  if (px < -band || py < -band || px > o->w + band || py > o->h + band) return 0;
  if (!shape || filled) return 1;
  return (px < band || px > o->w - band) ||               /* outline only: the */
         (py < band || py > o->h - band);                 /* border band only  */
}

/* --------------------------------------------------------------- assets */

/* css-ish length: plain numbers and px are 1:1, pt is 96/72, the rest is out */
static int parse_len(const char *v, double *out) {
  char *e;
  double x;

  if (!v) return 0;
  x = strtod(v, &e);
  if (e == v || !isfinite(x)) return 0;
  while (*e == ' ' || *e == '\t') e++;
  if (!*e || !strcmp(e, "px")) { *out = x; return 1; }
  if (!strcmp(e, "pt")) { *out = x * 96 / 72; return 1; }
  return 0;
}

static int parse_viewbox(const char *v, double vb[4]) {
  char *e;
  const char *p;
  int i;

  if (!v) return 0;
  p = v;
  for (i = 0; i < 4; i++) {
    double x = strtod(p, &e);
    if (e == p) return 0;
    vb[i] = x;
    p = e;
    while (*p == ' ' || *p == '\t' || *p == ',' || *p == '\n' || *p == '\r') p++;
  }
  return isfinite(vb[2]) && isfinite(vb[3]) && vb[2] > 0 && vb[3] > 0;
}

/* value of a quoted attribute inside the root <svg ...> tag */
static char *svg_attr(const char *s, const char *e, const char *name) {
  size_t nl = strlen(name);

  for (const char *p = s; p + nl < e; p++) {
    const char *q, *v;
    char qc;
    if (strncmp(p, name, nl) != 0) continue;
    if (p != s && p[-1] != ' ' && p[-1] != '\t' &&
        p[-1] != '\n' && p[-1] != '\r') continue;
    q = p + nl;
    while (q < e && (*q == ' ' || *q == '\t' || *q == '\n' || *q == '\r')) q++;
    if (q >= e || *q != '=') continue;
    for (q++; q < e && (*q == ' ' || *q == '\t' ||
                        *q == '\n' || *q == '\r');) q++;
    if (q >= e || (*q != '"' && *q != '\'')) continue;
    qc = *q++;
    v = q;
    while (q < e && *q != qc) q++;
    if (q >= e) return NULL;
    return xstrndup(v, (size_t)(q - v));
  }
  return NULL;
}

int svg_natural_size(const char *path, double *w, double *h) {
  static char buf[1 << 16];
  FILE *f;
  size_t n;
  const char *p, *end, *tag = NULL, *te;
  char *ws, *hs, *vbs;
  double vw = 0, vh = 0, vb[4] = { 0, 0, 0, 0 }, W = 0, H = 0;
  int hw, hh, hvb, q = 0, ok = 0;

  f = fopen(path, "rb");
  if (!f) { errf("cannot open %s: %s", path, strerror(errno)); return -1; }
  n = fread(buf, 1, sizeof buf - 1, f);
  if (ferror(f) || n == 0) {
    errf("cannot read %s", path);
    fclose(f);
    return -1;
  }
  fclose(f);
  buf[n] = 0;
  end = buf + n;

  for (p = buf; (p = strstr(p, "<svg")); p++) {
    char nc = p[4];
    if (nc == ' ' || nc == '\t' || nc == '\n' || nc == '\r' ||
        nc == '>' || nc == '/') {                   /* <svg ...> or <svg/> */
      tag = p + 4;
      break;
    }
  }
  if (!tag) { errf("%s: no <svg> root element", path); return -1; }

  for (te = tag; te < end; te++) {                 /* end of the tag */
    if (q) { if (*te == q) q = 0; }
    else if (*te == '"' || *te == '\'') q = (unsigned char)*te;
    else if (*te == '>') break;
  }

  ws = svg_attr(tag, te, "width");
  hs = svg_attr(tag, te, "height");
  vbs = svg_attr(tag, te, "viewBox");
  hw = parse_len(ws, &vw);
  hh = parse_len(hs, &vh);
  hvb = parse_viewbox(vbs, vb);

  if (hw && hh && vw > 0 && vh > 0) {
    W = vw; H = vh; ok = 1;                        /* explicit size */
  } else if (hvb) {
    if (hw && vw > 0) { W = vw; H = vw * vb[3] / vb[2]; ok = 1; }
    else if (hh && vh > 0) { H = vh; W = vh * vb[2] / vb[3]; ok = 1; }
    else if (vb[2] > 0 && vb[3] > 0) { W = vb[2]; H = vb[3]; ok = 1; }
  }
  free(ws); free(hs); free(vbs);

  if (!ok || !(W > 0) || !(H > 0)) { W = 300; H = 150; }   /* css default */
  *w = W;
  *h = H;
  return 0;
}

int image_natural_size(const char *path, double *w, double *h) {
  GError *ge = NULL;
  GdkPixbuf *pb = gdk_pixbuf_new_from_file(path, &ge);

  if (!pb) {
    errf("cannot load image %s: %s", path, ge ? ge->message : "unknown error");
    if (ge) g_error_free(ge);
    return -1;
  }
  if (w) *w = gdk_pixbuf_get_width(pb);
  if (h) *h = gdk_pixbuf_get_height(pb);
  g_object_unref(pb);
  return 0;
}
