# ---------------------------------------------------------------------------
# Library: libvlcpdftools (shared and static)
#   Public API: vlcpdftools.h (installed). Everything else is internal.
# ---------------------------------------------------------------------------
lib_LTLIBRARIES = libvlcpdftools.la

include_HEADERS = vlcpdftools.h

libvlcpdftools_la_SOURCES = \
    vlcpdf_Api.c \
    vlcpdf_Internal.h \
    vlc_ContentQueueList.c vlc_ContentQueueList.h \
    vlcpdf_Utils.c vlcpdf_Utils.h \
    vlc_PdfImages.c vlc_PdfImages.h \
    vlc_PdfExtras.c vlc_PdfExtras.h \
    vlc_Crypt.c vlc_Crypt.h \
    vlc_Crypt_rc4.c vlc_Crypt_rc4.h \
    vlc_Crypt_md5.c vlc_Crypt_md5.h \
    vlc_Crypt_sha2.c vlc_Crypt_sha2.h \
    vlc_Crypt_aes.c vlc_Crypt_aes.h \
    vlc_Flate.c vlc_Flate.h \
    vlc_Decode.c vlc_Decode.h \
    vlc_DictionaryQueueList.c vlc_DictionaryQueueList.h \
    vlc_GenHashTable.c vlc_GenHashTable.h \
    vlc_InitArray.c \
    vlc_InitPredefCMapHT.c vlc_InitPredefCMapHT.h \
    vlc_IntQueueList.c vlc_IntQueueList.h \
    vlc_NumStackList.c vlc_NumStackList.h \
    vlc_ObjRefQueueList.c vlc_ObjRefQueueList.h \
    vlc_Octal.c \
    vlc_Octal.h \
    vlc_ScopeHashTable.c vlc_ScopeHashTable.h \
    vlc_StringQueueList.c vlc_StringQueueList.h \
    vlc_TernarySearchTree.c vlc_TernarySearchTree.h \
    vlc_Tree.c vlc_Tree.h \
    vlc_UnicodeNFC.c vlc_UnicodeNFC.h vlc_Locale.c vlc_Locale.h \
    vlc_Parser.c vlc_Parser.h \
    vlc_Scanner.c vlc_Scanner.h \
    vlEncoding.c vlEncoding.h \
    vlRedBlackTrees.c vlRedBlackTrees.h \
    cmap/cmap_Adobe-CNS1-7.h \
    cmap/cmap_Adobe-GB1-6.h \
    cmap/cmap_Adobe-Japan1-7.h \
    cmap/cmap_Adobe-Japan2-0.h \
    cmap/cmap_Adobe-KR-9.h \
    cmap/cmap_Adobe-Korea1-2.h \
    cmap/cmap_Adobe-Manga1-0.h \
    cmap/cmap_kangxi.h \
    cmap/cmap_UnicodeNfcData.h \
    cmap/cmap_UnicodeNfkcArabic.h

# Version of the binary interface (NOT the package version). Rules:
#   - code changed, interface unchanged:        REVISION + 1
#   - functions added (backward compatible):    CURRENT + 1, REVISION = 0, AGE + 1
#   - functions removed or changed (breaking):  CURRENT + 1, REVISION = 0, AGE = 0
# Format: -version-info CURRENT:REVISION:AGE
libvlcpdftools_la_LDFLAGS = -version-info 3:5:3 -no-undefined \
    -export-symbols-regex '^vlcpdf_'
libvlcpdftools_la_LIBADD = -lm $(PLATFORM_CRYPTO_LIBS)
libvlcpdftools_la_CPPFLAGS = $(AM_CPPFLAGS) -DVLCPDF_BUILDING_DLL=1
# Only the functions of vlcpdftools.h are visible from outside the library.
libvlcpdftools_la_CFLAGS = $(AM_CFLAGS) -fvisibility=hidden

AM_CFLAGS = -Wall -W -pedantic -Wno-overlength-strings

if DEBUG_BUILD
AM_CPPFLAGS = -DVLCPDFTOOLS_BUILD_DEBUG=1
else
AM_CPPFLAGS = -DVLCPDFTOOLS_BUILD_RELEASE=1
endif

if SHOW_TIME
AM_CPPFLAGS += -DVLCPDFTOOLS_SHOW_TIME=1
endif

# Export list for MSVC (lib.exe /DEF:vlcpdftools.def): generated from the public header.
#   make vlcpdftools.def
vlcpdftools.def: vlcpdftools.h
	( echo "EXPORTS"; sed -n 's/.*VLCPDF_CALL *\(vlcpdf_[A-Za-z0-9_]*\) *(.*/    \1/p' $< ) > $@

CLEANFILES = vlcpdftools.def

# Libreria statica: nasconde i simboli interni (vedi localize-static.sh). Alla installazione
# e anche nella cartella di compilazione (.libs/).
EXTRA_DIST = localize-static.sh vlc_QdfSubset.inc

all-local: $(lib_LTLIBRARIES)
	-@if test -f .libs/libvlcpdftools.a; then $(SHELL) $(srcdir)/localize-static.sh .libs/libvlcpdftools.a; fi

install-exec-hook:
	-@if test -f "$(DESTDIR)$(libdir)/libvlcpdftools.a"; then $(SHELL) $(srcdir)/localize-static.sh "$(DESTDIR)$(libdir)/libvlcpdftools.a"; fi
