#!/bin/sh
# The automake test: veda's own headless self test.  Run from the build
# directory, on the binary automake just built ($VEDA, set in Makefile.am).
set -e
veda=${VEDA:-./veda}
exec "$veda" --selftest
