ACLOCAL_AMFLAGS = -I m4

SUBDIRS = src examples

pkgconfigdir = $(libdir)/pkgconfig
pkgconfig_DATA = vlcpdftools.pc

dist_doc_DATA = README.md LICENSE

EXTRA_DIST = \
    vlcpdftools.pc.in \
    LICENSES/README.md \
    LICENSES/Unicode-LICENSE.txt \
    LICENSES/Adobe-CMap-Resources-LICENSE.md

TESTS = tests/run_tests.sh
