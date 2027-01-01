ACLOCAL_AMFLAGS = -I m4

SUBDIRS = src examples

pkgconfigdir = $(libdir)/pkgconfig
pkgconfig_DATA = vlcpdftools.pc

dist_doc_DATA = README.md LICENSE

man_MANS = docs/vlcpdftools.1

# Test harness: run_tests.sh aggregates all the suites
TESTS = tests/run_tests.sh

EXTRA_DIST = \
    vlcpdftools.pc.in \
    docs/vlcpdftools.1.in \
    LICENSES/README.md \
    LICENSES/Unicode-LICENSE.txt \
    LICENSES/Adobe-CMap-Resources-LICENSE.md \
    tests/run_tests.sh \
    tests/common_paths.sh \
    tests/test_pdf_sintetici.sh \
    tests/test_locale.sh \
    tests/test_deduplicazione.sh \
    tests/test_crypt_pdf_new.sh \
    tests/test_actualtext_multilingua.sh \
    tests/test_cmap_unicode.sh \
    tests/test_regressioni_cjk.sh \
    tests/test_inspect_qdf.sh \
    tests/test_extract_images.sh \
    tests/test_dehyphenate.sh \
    tests/test_outline_allegati.sh \
    tests/test_ricerca_parziale.sh \
    tests/test_isartor.sh \
    tests/benchmark_pdftotext.sh \
    tests/bench_commits.sh \
    tests/genera_pdf_cf.sh \
    tests/README.md \
    tests/latex/build_pdfs.sh \
    tests/latex/lua_test.tex \
    tests/latex/xe_test.tex \
    tests/latex/test_bengalese.tex \
    tests/latex/test_cinese_tradizionale.tex \
    tests/latex/test_coreano.tex \
    tests/latex/test_hindi.tex \
    tests/latex/test_kannada.tex \
    tests/latex/test_multilingua.tex \
    tests/latex/test_multilingua_all.tex \
    tests/latex/test_tamil.tex \
    tests/latex/test_telugu.tex

DISTCLEANFILES = AAA_vlcpdftools_parsing_errors.txt

distclean-local:
	-rm -rf test-generated-latex test-reports
