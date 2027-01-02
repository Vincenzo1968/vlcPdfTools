Name:           vlcpdftools
Version:        1.7.3
Release:        1%{?dist}
Summary:        Standalone C library and CLI utility for PDF Unicode text extraction and search

License:        GPL-3.0-or-later AND BSD-3-Clause AND Unicode-3.0
URL:            https://github.com/Vincenzo1968/vlcPdfTools
Source0:        %{url}/archive/refs/tags/v%{version}/%{name}-%{version}.tar.gz

BuildRequires:  autoconf
BuildRequires:  automake
BuildRequires:  gcc
BuildRequires:  libtool
BuildRequires:  make
BuildRequires:  python3

Requires:       libvlcpdftools%{?_isa} = %{version}-%{release}

%description
VlcPdfTools is a command-line program and standalone C11 library (libvlcpdftools)
for structural PDF parsing, CMap/ToUnicode text extraction, decryption, and
direct whole-word or substring searching inside PDF documents.

%package -n libvlcpdftools
Summary:        Shared runtime library for VlcPdfTools

%description -n libvlcpdftools
Shared runtime library (libvlcpdftools) for PDF parsing, Unicode text
extraction, and keyword searching.

%package -n libvlcpdftools-devel
Summary:        Development files for libvlcpdftools
Requires:       libvlcpdftools%{?_isa} = %{version}-%{release}

%description -n libvlcpdftools-devel
Header files, pkg-config metadata, and examples for developing applications
with libvlcpdftools.

%prep
%autosetup -n vlcPdfTools-%{version}

%build
autoreconf -fi
%configure --disable-static
%make_build

%check
./tests/run_tests.sh --quick

%install
%make_install
find %{buildroot} -name "*.la" -delete
rm -f %{buildroot}%{_docdir}/vlcpdftools/LICENSE

%files
%license LICENSE LICENSES/Unicode-LICENSE.txt LICENSES/Adobe-CMap-Resources-LICENSE.md
%doc README.md
%{_bindir}/vlcpdftools
%{_mandir}/man1/vlcpdftools.1*

%files -n libvlcpdftools
%license LICENSE LICENSES/Unicode-LICENSE.txt LICENSES/Adobe-CMap-Resources-LICENSE.md
%{_libdir}/libvlcpdftools.so.0*

%files -n libvlcpdftools-devel
%doc %{_docdir}/vlcpdftools/examples
%{_includedir}/vlcpdftools.h
%{_libdir}/libvlcpdftools.so
%{_libdir}/pkgconfig/vlcpdftools.pc

%changelog
* Sat Jan 02 2027 Vincenzo Lo Cicero <vincenzolocicero68@gmail.com> - 1.7.3-1
- Fix initial object-table prescan when stream/endstream precedes first object
- Guard ReadNextChar and ManageDecodedContentText against NULL/empty streams
- Prevent infinite EOF loop in unclosed XObject arrays and zero-size xref tables
- Synchronize ObjStm incremental update buffer sizes and grow pText on ligatures
- Clear stale font-widths pointers across files and free error-path allocations
* Fri Jan 01 2027 Vincenzo Lo Cicero <vincenzolocicero68@gmail.com> - 1.7.2-1
- Fix -s row order on OCR layers: jittered baselines are grouped into visual lines
- Reject integer overflow in the word count and length filters
- Document --min-max-count and --min-max-length
* Fri Jan 01 2027 Vincenzo Lo Cicero <vincenzolocicero68@gmail.com> - 1.7.1-1
- Unify -c/-l option parsing without requiring '=' across all CLI clients
- Fix stream and QDF callbacks in C++, C#, Python, and Rust examples
- Add Ruby (Fiddle) and Java (JNI) bindings and examples
* Fri Jan 01 2027 Vincenzo Lo Cicero <vincenzolocicero68@gmail.com> - 1.7.0-1
- Standardize library error/warning reporting via myReportError/myReportWarning
- Add --min-max-count and --min-max-length options to --extractwordsfrom
- Add Java, Ruby, and Rust FFI examples
* Thu Dec 31 2026 Vincenzo Lo Cicero <vincenzolocicero68@gmail.com> - 1.6.3-1
- Treat mid-line hyphens as word separators in word extraction and search
- Detect word gaps made with a large character spacing (Tc) in TJ arrays and across font switches
- Print one blank line less before each page heading in the command line output
- Silence a GCC -Wmaybe-uninitialized warning

* Wed Dec 30 2026 Vincenzo Lo Cicero <vincenzolocicero68@gmail.com> - 1.6.2-1
- Tighten the output grid pitch in --layout for better column separation
- Use a font's own /Widths before the standard metrics of Arial and Times aliases
- Support cross-page hyphenated word and sentence search
- Fix lost text in cross-page dehyphenation and RTL order with vowel marks
- Fix RTL/BiDi spacing at script boundaries and ActualText combining marks

* Tue Dec 29 2026 Vincenzo Lo Cicero <vincenzolocicero68@gmail.com> - 1.6.1-1
- Align baseline-shifted isolated glyphs with host text lines
- Fix Arabic tashkeel and Hebrew niqqud line breaks and spacing
- Support cross-column and cross-page dehyphenation

* Tue Dec 29 2026 Vincenzo Lo Cicero <vincenzolocicero68@gmail.com> - 1.6.0-1
- Add -c/--min-count and -l/--min-length to --extractwordsfrom
- --extractwordsfrom now prints an aligned table instead of tab separated fields
- Improve word and line reconstruction and word spacing
- Fix widths and blank glyphs of CID fonts, wrong font after Q or a Form XObject
- Fix a letter lost in ligatures such as ff and ffi
- A font that cannot be read no longer discards the whole page
- Reduce peak memory; install the Python and C# examples only with --enable-examples

* Sat Dec 26 2026 Vincenzo Lo Cicero <vincenzolocicero68@gmail.com> - 1.5.2-1
- Fix ObjStm slice length calculation and trailing tokens before endobj
- Skip inline images (BI..ID..EI) properly instead of aborting content stream
- Improve optical vertical line tolerance, initial-cap kerning, and stacked lines in --layout

* Thu Dec 24 2026 Vincenzo Lo Cicero <vincenzolocicero68@gmail.com> - 1.5.1-1
- Fix outline, annotations and attachments with object streams and encrypted PDFs
- Fix extraction of compressed embedded files; report extraction errors
- Fix endless loop on cyclic outlines and resolve named destinations
- Fix --bbox with --sentence and reduce peak memory when no search is active

* Thu Dec 24 2026 Vincenzo Lo Cicero <vincenzolocicero68@gmail.com> - 1.5.0-1
- Add per-page word extraction with token positions (--by-page / vlcpdf_ExtractPageWords)
- Add match bounding boxes (--bbox / vlcpdf_GetLastMatchBBox)
- Add outline (--outline), annotations (--annotations), and embedded attachments extraction
* Thu Dec 24 2026 Vincenzo Lo Cicero <vincenzolocicero68@gmail.com> - 1.4.0-1
- Add whole-sentence search (--sentence and --exact-spaces) via Boyer-Moore-Horspool
- Report per-page occurrence counts (vlcpdf_GetLastMatchCount) in CLI and examples
- Add unique word frequency extraction (--extractwordsfrom with --word-order=freq|alpha)
* Thu Dec 24 2026 Vincenzo Lo Cicero <vincenzolocicero68@gmail.com> - 1.3.9-1
- Fix --dehyphenate: hyphenated words were not rejoined when the font size is set by the text matrix
* Wed Dec 23 2026 Vincenzo Lo Cicero <vincenzolocicero68@gmail.com> - 1.3.8-1
- Remove zlib dependency with standalone RFC 1950/1951 Flate implementation
- Add --dehyphenate=none|soft|all option for block-aware line dehyphenation
- Improve --layout column separation, line grouping, and justified text handling
- Join drop caps with following line and support oblique rotated text transforms
- Fix word spacing for cm/Tm scaled text and literal strings in XRef /ID arrays
* Mon Dec 21 2026 Vincenzo Lo Cicero <vincenzolocicero68@gmail.com> - 1.3.7-1
- Fix missing spaces in newspaper PDFs with per-fragment Tc justification
- Fix lines written out of order (blank placeholders under later letters)
- Fix the ' text operator (new line from the line matrix)
- Fix Form XObjects drawn more than once or reusing the same name
- Preserve backward-kerned word spaces in Ghostscript font subsets
- Remove the OpenSSL dependency (standalone MD5, SHA-2 and AES)

* Fri Dec 18 2026 Vincenzo Lo Cicero <vincenzolocicero68@gmail.com> - 1.3.6-1
- Fix missing spaces between words with TeX/LaTeX Type1 subsets
- Keep text rotated by 90/270 degrees on one line (side credits, barcodes)
- --layout: better spacing of titles and body text
- --info: decode /Info strings with PDFDocEncoding
- Search: index a standalone vowel drop cap joined to the next-line word

* Wed Dec 16 2026 Vincenzo Lo Cicero <vincenzolocicero68@gmail.com> - 1.3.5-1
- Fix encrypted PDFs with a cross-reference stream and object streams (text, --info, --show-object, --qdf)
- Fix incremental updates with classic xref tables: the newest xref section wins

* Sun Dec 13 2026 Vincenzo Lo Cicero <vincenzolocicero68@gmail.com> - 1.3.4-1
- Fix incremental updates with same generation number and /ObjStm objects
- Improve subscript/superscript line grouping tolerance
- Support password verification and encrypted status handling in --info

* Sat Dec 12 2026 Vincenzo Lo Cicero <vincenzolocicero68@gmail.com> - 1.3.3-1
- Reduce peak memory usage by ~20% via struct packing and font cache cleanup
- Fix -Wtype-limits compiler warning on Windows in ParseToUnicodeStream

* Sat Dec 12 2026 Vincenzo Lo Cicero <vincenzolocicero68@gmail.com> - 1.3.2-1
- Fix UTF-16BE surrogate decoding in ToUnicode bfrange entries
- Improve baseline grouping for mathematical subscripts and superscripts

* Sat Dec 12 2026 Vincenzo Lo Cicero <vincenzolocicero68@gmail.com> - 1.3.1-1
- Fix image listing/extraction stopping at about half of the pages on PDFs without text
- Fix corrupted pixels with PNG Average/Paeth predictors
- Decrypt images and /Indexed palettes of encrypted PDFs; apply /Indexed palettes
- Refuse --qdf --raw-stream on encrypted PDFs

* Sat Dec 12 2026 Vincenzo Lo Cicero <vincenzolocicero68@gmail.com> - 1.3.0-1
- Add embedded raster image inspection (--list-images) and extraction (--extract-images, --img-format) via vlcpdf_ExtractImages()
- Rename internal helper modules from my* to vlc_* prefix

* Sat Dec 12 2026 Vincenzo Lo Cicero <vincenzolocicero68@gmail.com> - 1.2.2-1
- Initialize image hash table and preserve native image streams during QDF export and object inspection

* Fri Dec 11 2026 Vincenzo Lo Cicero <vincenzolocicero68@gmail.com> - 1.2.1-1
- Fix authentication and stream decryption for encrypted PDFs in --qdf and --show-object=N

* Fri Dec 11 2026 Vincenzo Lo Cicero <vincenzolocicero68@gmail.com> - 1.2.0-1
- Add indirect object inspection (--show-object=N, --raw-stream, vlcpdf_GetObject)
- Add QDF export (--qdf, vlcpdf_ExportQdf) and PDF trailer/encryption diagnostics (--info, vlcpdf_GetPdfInfo)
- Update C, C++, C#, and Python bindings and examples

* Fri Dec 11 2026 Vincenzo Lo Cicero <vincenzolocicero68@gmail.com> - 1.1.3-1
- Merge isolated drop-cap letters during full-text search indexing

* Fri Dec 11 2026 Vincenzo Lo Cicero <vincenzolocicero68@gmail.com> - 1.1.2-1
- Fix out-of-bounds read in the Tamil/Bengali two-part vowel sign filter

* Thu Dec 10 2026 Vincenzo Lo Cicero <vincenzolocicero68@gmail.com> - 1.1.1-1
- Format C/H source files to Allman style with tabs

* Wed Dec 09 2026 Vincenzo Lo Cicero <vincenzolocicero68@gmail.com> - 1.1.0-1
- Initial RPM package release (1.1.0)
