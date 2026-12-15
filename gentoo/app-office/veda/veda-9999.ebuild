EAPI=8

# Live ebuild: builds the default branch of the GitHub repository.  The
# checkout carries no generated configure, so autotools regenerates it
# (the autotools eclass pulls autoconf/automake in by itself, as git-r3
# pulls dev-vcs/git).
EGIT_REPO_URI="https://github.com/haschka/veda.git"

# configure.ac has no LT_INIT, so eautoreconf never runs libtoolize.
WANT_LIBTOOL=none

inherit autotools git-r3 optfeature

DESCRIPTION="Minimal presentation tool for X11 with morphing transitions"
HOMEPAGE="https://github.com/haschka/veda"

LICENSE="MIT"
SLOT="0"
# live ebuild, deliberately without KEYWORDS

# Every floor is the one configure.ac checks through pkg-config.  cairo[X]:
# veda draws through the cairo xlib surface backend.  The slotted ones name
# their slot, the subslotted jansson rebuilds veda on ABI bumps.
RDEPEND="
	>=x11-libs/cairo-1.14[X]
	>=x11-libs/pango-1.40
	>=gnome-base/librsvg-2.40:2=
	>=dev-libs/jansson-2.7:=
	>=x11-libs/gdk-pixbuf-2.30:2=
	x11-libs/libX11
	x11-libs/libXext
	x11-libs/libXrandr
"
# The libraries are needed at run time as well, hence RDEPEND.
DEPEND="${RDEPEND}"
BDEPEND="virtual/pkgconfig"

src_prepare() {
	default
	eautoreconf
}

src_install() {
	emake DESTDIR="${D}" install
	einstalldocs
	dodoc LICENSE   # not on einstalldocs' list
}

pkg_postinst() {
	optfeature "the fonts veda asks Pango for (DejaVu Sans / Sans Mono)" \
		media-fonts/dejavu
}
