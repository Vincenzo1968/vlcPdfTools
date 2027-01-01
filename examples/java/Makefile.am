lib_LTLIBRARIES = libvlcpdftools_jni.la

libvlcpdftools_jni_la_SOURCES = vlcpdf_jni.c
libvlcpdftools_jni_la_CFLAGS = -Wall -Wextra -pedantic
libvlcpdftools_jni_la_CPPFLAGS = -I$(top_srcdir)/src $(JNI_CPPFLAGS)
if VLCPDF_STATIC_ONLY
libvlcpdftools_jni_la_CPPFLAGS += -DVLCPDF_STATIC=1
endif
libvlcpdftools_jni_la_LIBADD = $(top_builddir)/src/libvlcpdftools.la
libvlcpdftools_jni_la_LDFLAGS = -avoid-version

vlcpdftools-example.jar: $(srcdir)/VlcPdfTools.java $(srcdir)/ExtractText.java
	@rm -rf java_classes_tmp
	@mkdir -p java_classes_tmp
	$(JAVAC) -encoding UTF-8 -d java_classes_tmp $(srcdir)/VlcPdfTools.java $(srcdir)/ExtractText.java
	$(JAR) cf $@ -C java_classes_tmp .
	@rm -rf java_classes_tmp

all-local: vlcpdftools-example.jar

exampledir = $(docdir)/examples/java
example_DATA = vlcpdf_jni.c VlcPdfTools.java ExtractText.java vlcpdftools-example.jar

EXTRA_DIST = VlcPdfTools.java ExtractText.java
CLEANFILES = *.class vlcpdftools-example.jar

clean-local:
	-rm -rf java_classes_tmp
