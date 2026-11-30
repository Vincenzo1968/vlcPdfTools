bin_PROGRAMS = vlcpdftools-cpp

vlcpdftools_cpp_SOURCES = main.cpp vlcpdftools.hpp
vlcpdftools_cpp_CXXFLAGS = -std=c++17 -Wall -W -pedantic
vlcpdftools_cpp_CPPFLAGS = -I$(top_srcdir)/src
if VLCPDF_STATIC_ONLY
vlcpdftools_cpp_CPPFLAGS += -DVLCPDF_STATIC=1
endif
vlcpdftools_cpp_LDADD = $(top_builddir)/src/libvlcpdftools.la

exampledir = $(docdir)/examples/cpp/console
example_DATA = main.cpp vlcpdftools.hpp
