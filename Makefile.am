# veda - automake input.  Non-recursive: everything, objects of src/*.c
# included (subdir-objects, see configure.ac), lands in this directory.

bin_PROGRAMS = veda
dist_man_MANS = veda.1

veda_SOURCES = \
	src/veda.h		\
	src/util.c		\
	src/model.c		\
	src/render.c		\
	src/editor.c		\
	src/panel.c		\
	src/present.c		\
	src/tools.c		\
	src/icons.c		\
	src/picker.c		\
	src/keys.c		\
	src/main.c

veda_CPPFLAGS = -I$(srcdir)/src

# -O2 -g is configure's default CFLAGS, appended by automake itself.
veda_CFLAGS = \
	$(X11_CFLAGS) $(XEXT_CFLAGS) $(XRANDR_CFLAGS) \
	$(CAIRO_CFLAGS) $(PANGOCAIRO_CFLAGS) $(RSVG_CFLAGS) \
	$(JANSSON_CFLAGS) $(GDKPIXBUF_CFLAGS) \
	-std=gnu11 -Wall -Wextra -Wno-unused-parameter

# -lm for the math of render.c and the morphs of editor.c.
veda_LDADD = \
	$(X11_LIBS) $(XEXT_LIBS) $(XRANDR_LIBS) \
	$(CAIRO_LIBS) $(PANGOCAIRO_LIBS) $(RSVG_LIBS) \
	$(JANSSON_LIBS) $(GDKPIXBUF_LIBS) \
	-lm

# The self test is a headless mode of the program itself: no X11 needed.
TESTS = tests/selftest.sh
AM_TESTS_ENVIRONMENT = VEDA='$(abs_builddir)/veda$(EXEEXT)'; export VEDA;

EXTRA_DIST = \
	autogen.sh \
	LICENSE \
	README.md \
	docs/screenshot.png \
	docs/presenter.png \
	tests/selftest.sh \
	tests/demo.veda \
	tests/badge.svg \
	tests/tri-star.svg

# What "make test" did before autotools; automake's own name is "check".
test: check
.PHONY: test
