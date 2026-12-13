bin_PROGRAMS = vlcpdftools-gtk4 vlcpdftools-gtk4-advanced

vlcpdftools_gtk4_SOURCES = main.c
vlcpdftools_gtk4_CFLAGS = -Wall -W $(GTK4_CFLAGS)
vlcpdftools_gtk4_CPPFLAGS = -I$(top_srcdir)/src
if VLCPDF_STATIC_ONLY
vlcpdftools_gtk4_CPPFLAGS += -DVLCPDF_STATIC=1
endif
vlcpdftools_gtk4_LDADD = $(top_builddir)/src/libvlcpdftools.la $(GTK4_LIBS)

exampledir = $(docdir)/examples/c/gtk4
example_DATA = main.c

vlcpdftools_gtk4_advanced_SOURCES = advanced.c
vlcpdftools_gtk4_advanced_CPPFLAGS = $(vlcpdftools_gtk4_CPPFLAGS)
vlcpdftools_gtk4_advanced_CFLAGS = $(vlcpdftools_gtk4_CFLAGS)
vlcpdftools_gtk4_advanced_LDADD = $(vlcpdftools_gtk4_LDADD)
