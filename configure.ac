dnl veda - autoconf input.  A git checkout is configured with ./autogen.sh,
dnl a release tarball already carries the generated configure.

AC_PREREQ([2.69])
AC_INIT([veda], [0.1.0], [https://github.com/haschka/veda],
        [veda], [https://github.com/haschka/veda])
AC_CONFIG_SRCDIR([src/main.c])

dnl One non-recursive Makefile.am builds src/*.c, hence subdir-objects.
AM_INIT_AUTOMAKE([foreign subdir-objects])
AM_SILENT_RULES([yes])

AC_PROG_CC
PKG_PROG_PKG_CONFIG

dnl The whole interface comes through pkg-config.  x11, xext and xrandr come
dnl with any X11 and are not pinned, the rest is pinned to what veda uses.
dnl pkg.m4 keeps what it found in shell variables, so every pair is AC_SUBST'ed
dnl for Makefile.am too.
PKG_CHECK_MODULES([X11], [x11])
AC_SUBST([X11_CFLAGS])
AC_SUBST([X11_LIBS])

PKG_CHECK_MODULES([XEXT], [xext])
AC_SUBST([XEXT_CFLAGS])
AC_SUBST([XEXT_LIBS])

PKG_CHECK_MODULES([XRANDR], [xrandr])
AC_SUBST([XRANDR_CFLAGS])
AC_SUBST([XRANDR_LIBS])

dnl pango >= 1.44 shapes text with HarfBuzz, but 1.40 is where the API veda
dnl calls settled; cairo >= 1.14 for the recording and image surfaces.
PKG_CHECK_MODULES([CAIRO], [cairo >= 1.14])
AC_SUBST([CAIRO_CFLAGS])
AC_SUBST([CAIRO_LIBS])

PKG_CHECK_MODULES([PANGOCAIRO], [pangocairo >= 1.40])
AC_SUBST([PANGOCAIRO_CFLAGS])
AC_SUBST([PANGOCAIRO_LIBS])

PKG_CHECK_MODULES([RSVG], [librsvg-2.0 >= 2.40])
AC_SUBST([RSVG_CFLAGS])
AC_SUBST([RSVG_LIBS])

PKG_CHECK_MODULES([JANSSON], [jansson >= 2.7])
AC_SUBST([JANSSON_CFLAGS])
AC_SUBST([JANSSON_LIBS])

PKG_CHECK_MODULES([GDKPIXBUF], [gdk-pixbuf-2.0 >= 2.30])
AC_SUBST([GDKPIXBUF_CFLAGS])
AC_SUBST([GDKPIXBUF_LIBS])

dnl The warning flags of Makefile.am (-Wall -Wextra -Wno-unused-parameter) are
dnl GCC and clang flags and are deliberately not probed for: AC_PROG_CC knows
dnl only whether $CC is one of them, and warns when it is not.  A compiler that
dnl also rejects the flags is used with them taken out of veda_CFLAGS.
AS_IF([test "x$GCC" = xyes], [],
      [AC_MSG_WARN([$CC is neither GCC nor clang: the -Wall -Wextra
-Wno-unused-parameter of Makefile.am may be unknown to it.])])

AC_CONFIG_FILES([Makefile])
AC_OUTPUT
