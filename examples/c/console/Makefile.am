# Command line program: uses ONLY the public API (vlcpdftools.h).
bin_PROGRAMS = vlcpdftools

vlcpdftools_SOURCES = \
    main.c \
    vlcpdf_cli.c vlcpdf_cli.h \
    vlc_time.c vlc_time.h

vlcpdftools_CFLAGS = -Wall -W -pedantic

if DEBUG_BUILD
vlcpdftools_CPPFLAGS = -I$(top_srcdir)/src -I$(top_builddir)/src -DVLCPDFTOOLS_BUILD_DEBUG=1
else
vlcpdftools_CPPFLAGS = -I$(top_srcdir)/src -I$(top_builddir)/src -DVLCPDFTOOLS_BUILD_RELEASE=1
endif

if SHOW_TIME
vlcpdftools_CPPFLAGS += -DVLCPDFTOOLS_SHOW_TIME=1
endif

# On Windows a program that links the static library must define VLCPDF_STATIC (see vlcpdftools.h).
if VLCPDF_STATIC_ONLY
vlcpdftools_CPPFLAGS += -DVLCPDF_STATIC=1
endif

vlcpdftools_LDADD = $(top_builddir)/src/libvlcpdftools.la

# The sources are also installed, as a reference for those who use the library.
exampledir = $(docdir)/examples/c/console
example_DATA = main.c vlcpdf_cli.c vlcpdf_cli.h vlc_time.c vlc_time.h
