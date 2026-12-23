# VlcPdfTools

[![CI](https://github.com/Vincenzo1968/vlcPdfTools/actions/workflows/ci.yml/badge.svg)](https://github.com/Vincenzo1968/vlcPdfTools/actions/workflows/ci.yml)

[![License: GPL v3](https://img.shields.io/badge/License-GPLv3-blue.svg)](https://gnu.org)
[![Language: C](https://img.shields.io/badge/Language-C11-00599C.svg?logo=c&logoColor=white)](https://wikipedia.org)
[![Platform: Linux | Windows](https://img.shields.io/badge/Platform-Linux%20%7C%20Windows-lightgrey.svg)](#requirements)
[![Dependencies: zlib](https://img.shields.io/badge/Dependencies-zlib-orange.svg)](#requirements)
[![Release](https://img.shields.io/github/v/release/Vincenzo1968/vlcPdfTools?color=brightgreen)](https://github.com)
[![PDF/A-1b Isartor](https://img.shields.io/badge/PDF%2FA--1b%20Isartor-205%2F205%20passed-success.svg)](#validation-and-robustness)
[![Outperforms Poppler](https://img.shields.io/badge/Text_Extraction-1.4x_Faster_than_Poppler-success.svg)](#performance-benchmark)


A standalone C library and command-line utility for PDF parsing, Unicode text extraction, and direct keyword searching.

VlcPdfTools is a command-line program and shared C library (`libvlcpdftools`). It extracts text from PDF documents and searches for words directly inside PDF files—both single documents and entire directory trees—without requiring the user to export the complete text first.

## Project status

**Stable release — version 1.3.7**

VlcPdfTools is actively maintained. While the core parsing engine, memory safety, and CMap/ToUnicode extraction have been validated against the Isartor PDF/A-1b test suite and multilingual documents, support for complex layouts and non-standard font encodings continues to evolve.

VlcPdfTools is a structural text parser, not a PDF page renderer or an OCR application:
* **Structural Layout Analysis:** Unlike traditional flat-text extractors, VlcPdfTools performs structural block analysis. It intelligently recognizes text blocks, multi-column layouts (e.g., newspapers), and rotated text, reconstructing the logical reading order rather than blindly reading glyphs left-to-right.
* **Advanced Unicode & RTL:** Built with native support for bidirectional text (Arabic, Hebrew) and complex script ligatures (Indic, Thai), avoiding the invisible control characters and broken word ordering often produced by other tools.
* **No OCR:** Image-only pages or scanned documents without an embedded text layer cannot be read as text.

## Features

- Extract text from a PDF document.
- Extract text from a selected page range.
- Write extracted text to standard output or to an output file.
- Search for one or more words directly in a PDF file.
- Search PDF files in a directory, including subdirectories by default.
- Optionally limit a directory search to the specified directory.
- Optionally select text according to glyph row order.
- Handle Unicode text mappings and several PDF font-encoding mechanisms; international-text support is still being tested and improved.
- Recover and extract text from damaged or non-standard PDFs (corrupted `xref` tables, missing `trailer` dictionaries, omitted `endobj` keywords, or inaccurate stream `/Length` values) via automatic object-scan fallback.
- Intelligent block-analysis for multi-column layouts and rotated text.
- Native, clean handling of bidirectional (Bidi) text for RTL languages without invisible control-character pollution.
- Accurate reconstruction of complex scripts (e.g., Indic ligatures, Arabic lam-alef connections).
- Inspect PDF header version, `xref` type, `trailer` entries, encryption algorithm/permissions (even on encrypted PDFs without a password), and `/Info` metadata (`--info`).
- Extract and inspect individual indirect objects (including objects compressed inside `/ObjStm`), automatically decoding streams or keeping them raw (`--show-object=N`, `--raw-stream`, `--hex-stream`).
- Export an entire PDF document in human-readable QDF mode with decoded streams, updated `/Length` entries, and a recalculated byte-exact `xref` table (`--qdf`).
- List embedded raster images with resolution, color space, encoding, object ID, and effective PPI (`--list-images`), or extract them in native/lossless formats (`--extract-images`, `--img-format=all|png|j|ppm`).

## Prebuilt Packages & Distribution Repositories

### Fedora / RHEL (COPR)

Official RPM packages (`vlcpdftools`, `libvlcpdftools`, and `libvlcpdftools-devel`) are available via [Fedora COPR](https://copr.fedorainfracloud.org/coprs/vincenzo1968/vlcpdftools/):

```bash
sudo dnf copr enable vincenzo1968/vlcpdftools
sudo dnf install vlcpdftools libvlcpdftools-devel
```

### Debian / Ubuntu (`.deb` & WNPP)

Prebuilt `.deb` packages (`vlcpdftools`, `libvlcpdftools0`, `libvlcpdftools-dev`) are attached to each [GitHub Release](https://github.com/Vincenzo1968/vlcPdfTools/releases/latest):

```bash
sudo apt install ./libvlcpdftools0_*.deb ./libvlcpdftools-dev_*.deb ./vlcpdftools_*.deb
```

Debian packaging files are maintained under `packaging/debian/`.

### Windows (`x86_64`)

A standalone precompiled archive (`vlcpdftools-*-win64.zip`) including `vlcpdftools.exe`, `libvlcpdftools-0.dll`, headers, and runtime DLLs is available on the [GitHub Releases](https://github.com/Vincenzo1968/vlcPdfTools/releases/latest) page.

## Requirements

The current build uses:

- GCC or another compatible C compiler (GCC is the tested compiler).
- GNU Autotools (for global system installation via `./configure && make && sudo make install`).
- GNU Make.
- None (100% self-contained C11 library; no third-party runtime dependencies).

### Build on Ubuntu

Install the required development packages:

```sh
sudo apt update
sudo apt install build-essential
```

Build and install the program and library globally from the project directory:

```bash
./configure
make -j2
sudo make install
```

#### Optional `./configure` Flags

You can customize the build by passing optional flags to `./configure`:

| Flag | Description |
| :--- | :--- |
| `--enable-examples` | Also build the optional GUI and C++ examples (GTK4 and C++). The basic C console example is always built. |
| `--enable-debug` | Build with debugging symbols (`-g`) and without compiler optimizations. |
| `--enable-mytime` | Enable `MYTIME` execution-time instrumentation. |
| `--enable-shared` / `--enable-static` | Control whether shared (`.so`) or static (`.a`) libraries are built (both enabled by default). |

For example, to build the library, the CLI tool, and all optional examples (including GTK4 and C++):

```bash
./configure --enable-examples
make -j2
sudo make install
```

*(Note: building the GTK4 example requires `libgtk-4-dev` installed on your system).*

VlcPdfTools has been built and tested on Ubuntu 24.04 LTS with GCC 13.3.0. Other platforms have not yet been fully validated for this release.

## Usage

### Extract text from a PDF

```sh
vlcpdftools --extracttextfrom="/path/to/document.pdf"
```

Extract only a page range:

```sh
vlcpdftools --extracttextfrom="/path/to/document.pdf" --frompage=1 --topage=5
```

Write the extracted text to a file:

```sh
vlcpdftools --extracttextfrom="/path/to/document.pdf" --outputfile="extracted.txt"
```

Rejoin words split across lines by end-of-line hyphens (`--dehyphenate=MODE` with `none` [default], `soft` for soft hyphens `U+00AD` only, or `all` for both soft and standard hyphens; valid only with `--extracttextfrom` and mutually exclusive with `--layout`):

```sh
vlcpdftools --extracttextfrom="/path/to/document.pdf" --dehyphenate=all
```

In the library, the same behavior is controlled via `VLCPDF_OPT_DEHYPHENATE` (`VLCPDF_DEHYPHENATE_NONE`, `VLCPDF_DEHYPHENATE_SOFT`, `VLCPDF_DEHYPHENATE_ALL`) with `vlcpdf_SetOptionInt()`.

### Search a PDF file

```sh
vlcpdftools --path="/path/to/document.pdf" --words="word1 word2"
```

### Search a directory of PDF files

```sh
vlcpdftools --path="/path/to/pdf-directory" --words="word1 word2"
```

By default, directory searches include subdirectories. Use `--nosubdirs` to search only the specified directory:

```sh
vlcpdftools --path="/path/to/pdf-directory" --words="word1 word2" --nosubdirs
```

### Partial search (prefix, suffix, contained text)

By default a searched word must match a whole word of the text. With one of these options, each word given to `--words` is instead compared with the beginning, the end or any part of the words of the text:

| Option | Finds the words of the text that... | Searched word | Matches, for example |
| --- | --- | --- | --- |
| `--prefix` | start with the searched word | `pre` | `pre`, `prezzo`, `prefazione` |
| `--suffix` | end with the searched word | `zione` | `informazione`, `stazione` |
| `--contains` | contain the searched word | `tazi` | `stazione`, `presentazione` |

```sh
vlcpdftools --path="/path/to/pdf-directory" --words="pre inter" --prefix
```

```text
File: '/path/to/pdf-directory/book.pdf'
	Key 'prezzo' found on page 3
	Key 'interno' found on page 3
	Key 'prefazione' found on page 7
```

The three options are mutually exclusive and are meant for `--path` searches (they need `--words`). The words reported are the ones **found in the text** (lowercase), each once per page, even when several searched words match it. Searched words containing Chinese, Japanese or Korean characters are always matched as whole words, because CJK text is already indexed by single characters and character pairs.

In the library the same feature is the option `VLCPDF_OPT_MATCH_MODE` (`VLCPDF_MATCH_WORD`, `VLCPDF_MATCH_PREFIX`, `VLCPDF_MATCH_SUFFIX`, `VLCPDF_MATCH_CONTAINS`), set with `vlcpdf_SetOptionInt()`.

### Inspect PDF structure, encryption, objects, and export QDF

**1. Document, trailer, and encryption diagnostics (`--info`)**

Show PDF header version, `xref` type (classic table vs. Cross-Reference Stream), trailer entries (`/Root`, `/Info`, `/Encrypt`, `/Prev`, `/ID`), encryption algorithm and decoded `/P` permissions (works on encrypted PDFs even without a password), and `/Info` metadata:

```bash
vlcpdftools --extracttextfrom="/path/to/document.pdf" --info
```

Example output:

```text
=== PDF INFORMATION ===
File           : /path/to/document.pdf
File Size      : 10266 bytes
PDF Header     : 1.5
Total Objects  : 23 (Trailer /Size: 23)

=== XREF & TRAILER ===
XRef Type      : Cross-Reference Stream (obj 22, offset 9933)
/Root          : 20 0 R
/Info          : 21 0 R

=== ENCRYPTION ===
Encrypted      : no
```

**2. Single indirect object inspection (`--show-object=N`, `--raw-stream`, `--hex-stream`)**

Extract and display any indirect object by 1-based object number (including objects compressed inside `/ObjStm` containers). Streams are decrypted and decompressed automatically unless `--raw-stream` is passed:

```bash
vlcpdftools --extracttextfrom="/path/to/document.pdf" --show-object=3
vlcpdftools --extracttextfrom="/path/to/document.pdf" --show-object=3 --raw-stream
vlcpdftools --extracttextfrom="/path/to/document.pdf" --show-object=3 --hex-stream
vlcpdftools --extracttextfrom="/path/to/document.pdf" --show-object=3 --raw-stream --hex-stream
```

`--hex-stream` (valid only with `--show-object`) prints the stream as a hex dump (offset, 16 bytes per line, ASCII column). It dumps the decoded stream; combined with `--raw-stream` it dumps the bytes exactly as stored in the file. Supported stream filters are `FlateDecode`, `LZWDecode`, `ASCII85Decode`, `ASCIIHexDecode` and `RunLengthDecode`. Image streams (`DCTDecode`, `JPXDecode`, `CCITTFaxDecode`, `JBIG2Decode`) are always shown as stored: the program prints a note on stderr, and `--hex-stream` is the way to inspect them. Old line endings (a lone `\r`) in the object text are printed as new lines.

**3. Full QDF export (`--qdf`)**

Export the entire PDF in human-readable QDF mode (`%PDF-1.4` / `%QDF-1.0`), expanding `/ObjStm` containers, decoding streams, updating stream dictionaries (`/Length` recalculated, `/Filter` removed), and generating a byte-exact `xref` table:

```bash
vlcpdftools --extracttextfrom="/path/to/document.pdf" --qdf --outputfile="document.qdf"
```

**4. Embedded image inspection and extraction (`--list-images`, `--extract-images`)**

List all embedded raster images (`image`, `mask`, `smask`) with dimensions, color space, compression, object ID, and page PPI (matching Poppler `pdfimages -list`), or extract them to disk:

```bash
vlcpdftools --extracttextfrom="/path/to/document.pdf" --list-images
vlcpdftools --extracttextfrom="/path/to/document.pdf" --extract-images --img-format=all --outputfile="/path/to/out/img"
```

### Select text by glyph row order

```sh
vlcpdftools --extracttextfrom="/path/to/document.pdf" --sortglyphsbyrow
```

Without `--sortglyphsbyrow`, text is selected according to the order in which glyphs appear in the PDF content.

### Show parsing errors and warnings on screen

Parsing problems are always written to the log file `AAA_vlcpdftools_parsing_errors.txt`, created in the current directory. By default nothing is printed on screen about them. Use `--show_errors` and/or `--show_warnings` to get, for each file, a one-line summary on the standard error stream (stderr) with the number of errors and/or warnings found:

```sh
vlcpdftools --path="/path/to/pdf-directory" --words="word1 word2" --show_errors --show_warnings
```

```text
ERRORS (2) while processing '/path/to/broken.pdf'
WARNING (1) while processing '/path/to/odd.pdf'
```

The summaries go to stderr, so they do not mix with the extracted text on stdout. The exit code is not affected by these options.

### Exit status

| Code | Meaning |
|------|---------|
| `0` | All files were processed without errors (PDF files skipped because they need a password are not counted as errors). |
| `1` | Fatal error or invalid command line. |
| `2` | At least one file could not be processed; the remaining files were processed anyway. |

For the complete and current list of options, run `vlcpdftools --help`.

## C Library Usage (`libvlcpdftools`)

Installing the project (`sudo make install`) installs the shared/static library `libvlcpdftools`, the header file `vlcpdftools.h`, and the `pkg-config` metadata (`vlcpdftools.pc`).

### Compiling and Linking

Link against `-lvlcpdftools` directly:

```bash
gcc my_app.c -lvlcpdftools -o my_app
```

Or use `pkg-config`:

```bash
gcc my_app.c \$(pkg-config --cflags --libs vlcpdftools) -o my_app
```

*(If `/usr/local/lib` is not in your dynamic linker cache on Linux, run `sudo ldconfig` once after installation).*

### Inspection & QDF API Functions (`v1.2.0+`)

In addition to text extraction and keyword search, `libvlcpdftools` exposes three functions across C, C++, C#, and Python:

| Feature | C API (`vlcpdftools.h`) | C++ (`vlcpdftools.hpp`) | C# (`VlcPdfTools.cs`) | Python (`vlcpdftools.py`) |
| :--- | :--- | :--- | :--- | :--- |
| PDF trailer & encryption report | `vlcpdf_GetPdfInfo()` | `ctx.getPdfInfo()` | `ctx.GetPdfInfo()` | `ctx.get_pdf_info()` |
| Single object extraction | `vlcpdf_GetObject()` | `ctx.getObject()` | `ctx.GetObject()` | `ctx.get_object()` |
| Full QDF export | `vlcpdf_ExportQdf()` | `ctx.exportQdf()` | `ctx.ExportQdf()` | `ctx.export_qdf()` |
| Embedded image listing & extraction | `vlcpdf_ExtractImages()` | `ctx.extractImages()` | `ctx.ExtractImages()` | `ctx.extract_images()` |

### Multi-Language Examples

The `examples/` directory includes complete integration examples demonstrating how to call `libvlcpdftools` from C, C++, Python, C#, and GTK4.

#### C Console Example (`examples/c/console`)

1. **Full Unicode text extraction console:**

   <img src="docs/images/console_multilingual_extract.png" alt="Estrazione di testo completo in Unicode attraverso 16 sistemi di scrittura" width="800">
   
   *Figure 1: Extracting the complete text (console mode) of a document.*

#### GTK4 GUI Example (`examples/c/gtk4`)

When built with `--enable-examples` (with `libgtk-4-dev` installed), the C/GTK4 sample application provides a graphical interface for searching keywords and extracting text across files and directories:

2. **Multilingual keyword search (`тест testo мир! Georgiano`) on `test_multilingua_all.pdf`:**

   <img src="docs/images/gtk4_multilingual_search.png" alt="Ricerca multilingue con parole chiave in cirillico, latino e georgiano" width="800">
   
   *Figure 2: Executing a multilingual keyword search (тест testo мир! Georgiano). The output area demonstrates the library's ability to successfully locate and display matches across Latin, Cyrillic, and Georgian scripts within the same document.*

3. **Full Unicode text extraction across 16 writing systems:**

   <img src="docs/images/gtk4_multilingual_extract.png" alt="Estrazione di testo completo in Unicode attraverso 16 sistemi di scrittura" width="800">
   
   *Figure 3: Extracting the complete text of a document by leaving the keyword field empty. The output showcases the parser's capability to handle Unicode character mappings across 16 different writing systems.*

## Handling Complex Real-World Layouts

Many PDF parsers treat a page as a simple stream of characters. In real-world documents (like magazines or newspapers), this results in merged articles, scrambled columns, and broken rotated text. VlcPdfTools uses a structural block approach to reconstruct the actual reading order.

Here is a direct comparison using a complex, commercially printed newspaper (multi-column layout, mixed with advertisements and rotated text).

### The "Newspaper" Test (`chiari_set_22.pdf`)

**1. Multi-column reading order:**
*   **Poppler (`pdftotext`):** Merges the titles of three completely different articles into a single, unreadable string: *"Danneggiamenti Alla Morcelli Repossi premiato per l'anno una testimonianza al reticolo irriguo..."*
*   **VlcPdfTools:** Correctly identifies the three distinct column blocks, preserving the individual titles, authors, and body text of each article.

**2. Rotated and vertical text (Logos & Ads):**
*   **Poppler:** Fails completely on rotated text, outputting scrambled characters like `ri gra hap c ar i c he...`
*   **VlcPdfTools:** Correctly detects the rotation and extracts the text in the exact logical order: `happy hour grattaevinci ricariche`.

**Text extraction output comparison (excerpt):**

*Poppler (`pdftotext`) — rotated text and merged columns:*
```text
ri
gra
hap
c ar i c
he
...
Shotokan Karate Chiari Danneggiamenti Alla Morcelli Repossi premiato per l'anno una testimonianza al reticolo irriguo agonistico 2021-2022 della roggia Baiona delle Quadre
```

*VlcPdfTools — correct rotation and separated blocks:*
```text
h a p p y h o u r g r a t t a e v i n c i r i c a r i c h e
...
Shotokan Karate Chiari premiato per l'anno agonistico 2021-2022
Danneggiamenti al reticolo irriguo della roggia Baiona
Alla Morcelli Repossi una testimonianza delle Quadre
```
**Visual Proof:**

<img src="docs/images/chiari_01.png" alt="Original newspaper page layout" width="800">
<br>
<img src="docs/images/chiari_02.png" alt="Text extraction comparison" width="800">
<br>
*Figure: VlcPdfTools successfully isolates columns and rotated text, whereas Poppler mixes advertisements with article bodies and loses the reading order.*

## Performance Benchmark

VlcPdfTools was benchmarked against Poppler `pdftotext` on a real-world corpus of **241 PDF files** (up to 51.5 MiB per file, including multi-column newspapers and complex layouts). To ensure a fair disk I/O comparison, the Linux page cache (`drop_caches`) was cleared before each tool run, and tests were executed in both orders (`vlcpdftools` first and `pdftotext` first).

**Test Hardware:** Intel Core i5-3350P @ 3.10 GHz (4 cores), 5.7 GiB RAM, Seagate `ST1000VX013` 7200 RPM HDD.

| Run Order | Tool | Files (OK/Err) | Total Time | Avg / File | Peak RAM (Avg) | Speedup |
| :--- | :--- | :---: | :---: | :---: | :---: | :---: |
| **1st `vlcpdftools`** | `vlcpdftools` | 241 / 0 | **156.12 s** | **647.81 ms** | **16.09 MiB** | **1.41x** |
| | `pdftotext` | 241 / 0 | 219.90 s | 912.44 ms | 20.06 MiB | — |
| **1st `pdftotext`** | `vlcpdftools` | 241 / 0 | **155.93 s** | **647.02 ms** | **16.10 MiB** | **1.39x** |
| | `pdftotext` | 241 / 0 | 217.05 s | 900.63 ms | 20.10 MiB | — |

On cold-cache mechanical storage, `vlcpdftools` completes the full extraction **~1.40x faster** than `pdftotext` while using **~20% less average memory**. You can reproduce this benchmark on your own PDF collection with:

```bash
./tests/benchmark_pdftotext.sh /path/to/pdf-directory
```

## Validation and Robustness

VlcPdfTools undergoes rigorous regression testing to ensure cross-platform consistency and syntactic reliability. 

### Isartor PDF/A Test Suite Compliance
The parsing engine was stress-tested against the industry-standard **Isartor Test Suite (PDF/A-1b Compliance)**, analyzing 205 structural compliance files. In this test run, the parser completed the 205-file test set with **0 crashes (no segmentation faults)** and **0 memory leaks**. It also detected and isolated deliberate syntax violations, including:
- **File Header Corruptions:** Properly intercepted and rejected invalid `%PDF-1.x` headers.
- **Trailer & XRef Anomalies:** Safely caught corrupted cross-reference tables and malformed trailer dictionaries, automatically falling back to object-scan recovery when standard trailer parsing fails.
- **Stream Object Violations:** Fully compliant with ISO specifications by identifying and blocking invalid whitespace characters following the `stream` keyword token.

## Text Extraction: Multilingual Support

VlcPdfTools is being developed with particular attention to Unicode text extraction from PDF files. The implementation handles PDF character-mapping mechanisms such as CMaps and `ToUnicode` maps, and works with different font encodings and Unicode character sequences.

The following tests use multilingual PDF documents created to exercise a range of writing systems. They provide examples of the text currently extracted by VlcPdfTools.

### Individual language tests

The following examples show the first page of each test document. The commands are shown in a simplified form; run `vlcpdftools --help` for the complete list of available options.

#### Bengali

`test_bengalese.pdf`

```text
নমস্কার বিশ্ব! এটি বাংলা ভাষা পরীক্ষা।
```

In this test, VlcPdfTools produces the expected placement of the Bengali combining marks more accurately.

#### Traditional Chinese

`test_cinese_tradizionale.pdf`

```text
你好世界！這是一個中文測試。
```

#### Korean

`test_coreano.pdf`

```text
안녕하세요 세계! 이것은 한국어 테스트입니다.
```

#### Hindi

`test_hindi.pdf`

```text
नमस्ते दुनिया! यह हिंदी पाठ का एक परीक्षण है।
```

#### Kannada

`test_kannada.pdf`

```text
ನಮಸ್ಕಾರ ವಿಶ್ವ! ಇದು ಕನ್ನಡ ಭಾಷೆ ಪರೀಕ್ಷೆ.
```

The two outputs differ in the representation of the word for “test”. The VlcPdfTools output matches the spelling used in the test document.

#### Tamil

`test_tamil.pdf`

```text
வணக்கம் உலகம்! இது தமிழ் மொழி சோதனை.
```

In this example, VlcPdfTools reconstructs the Tamil words in the expected form, whereas the Poppler output contains combining characters in positions that do not produce the expected words.

#### Telugu

`test_telugu.pdf`

```text
నమస్కారం ప్రపంచం! ఇది తెలుగు భాష పరీక్ష.
```

### Multilingual documents

In addition to the individual language tests, two documents exercise several writing systems in a single PDF.

#### `test_multilingua_all.pdf`

This document contains examples in 16 language/script groups:

- Italian and Spanish
- Japanese
- Simplified and Traditional Chinese
- Korean
- Arabic and Hebrew
- Hindi (Devanagari)
- Bengali
- Thai
- Russian (Cyrillic)
- Modern Greek
- Amharic / Ge'ez
- Georgian
- Armenian

VlcPdfTools extracts text from both pages, including the scripts listed above. The test is useful for checking that different font encodings and writing systems can coexist within the same document. The output is not reproduced here in full.

#### `test_multilingua.pdf`

This document contains Italian, Arabic, Hebrew, Hindi, Thai, Japanese, and Simplified Chinese. VlcPdfTools extracts text from all these language sections.

These aggregate tests demonstrate the range of scripts covered by the current test material. They should not be interpreted as proof of complete support for every PDF using those writing systems: results can vary with the PDF producer, embedded fonts, character maps, and text encoding.

#### `lua_test.pdf` and `xe_test.pdf` (25-language engine comparison)

Two extended test documents (`tests/latex/lua_test.tex` and `tests/latex/xe_test.tex`) exercise **25 languages and writing systems** across both LuaLaTeX and XeLaTeX engines, adding European diacritics and ligatures (French, German, Portuguese, Polish, Turkish, Romanian) as well as Tamil, Telugu, and Kannada alongside the scripts in `test_multilingua_all.pdf`.

- **`lua_test.pdf` (LuaLaTeX):** VlcPdfTools extracts all 25 language sections cleanly, including complex Indic vowel signs and bidirectional RTL text.
- **`xe_test.pdf` (XeLaTeX):** VlcPdfTools accurately reconstructs RTL ordering, Korean Hangul spacing, Tamil vowel composition, and Georgian/Armenian punctuation, even where `xdvipdfmx` emits incomplete `ToUnicode` mappings for complex Indic conjuncts.

### Current limitations and areas for improvement

The examples above are encouraging, but they represent a limited set of test documents. Further testing is needed with PDFs produced by different applications, using different fonts and encoding strategies.

Some areas still require attention:

- **Reading order and layout:** VlcPdfTools extracts text but does not reproduce the original page layout. Multi-column pages, mixed text and images, and complex positioning can result in an order that differs from the intended reading order.
- **Right-to-left writing:** Arabic and Hebrew extraction requires particular care. Correct character decoding does not by itself guarantee correct visual ordering or spacing.
- **Combining characters and normalization:** Unicode characters can be represented by different sequences. Combining marks and normalization forms need to be handled consistently.
- **CJK and vertical writing:** East Asian text, vertical writing modes, and less common font encodings remain important areas for additional testing.
- **OCR-generated PDFs:** VlcPdfTools does not perform OCR. It can extract text only when a usable text layer is present in the PDF; image-only pages are outside its scope.

While Poppler is the undisputed industry standard for rendering and broad PDF compatibility, our testing demonstrates that VlcPdfTools' specialized structural parser significantly outperforms it in specific text extraction scenarios: namely **Right-to-Left languages (Arabic/Hebrew)**, **complex Indic ligatures**, and **multi-column/rotated layouts**.

The goal of VlcPdfTools is not to replace PDF renderers, but to provide developers with a highly accurate, independent C library focused on *getting the text right* — preserving reading order, Unicode integrity, and structural context, even in heavily formatted real-world documents.

## Feedback and bug reports

Bug reports, PDF test cases that can be shared legally, and suggestions for improvement are welcome. Please include the command used, the relevant output, and a short description of the expected result. Do not upload documents containing private or confidential information.

## License

The original VlcPdfTools source code is distributed under the **GNU General Public License, version 3 or (at your option) any later version**. See `COPYING` for the complete license text.

Some bundled character-mapping data are derived from third-party resources and are covered by separate notices. The Adobe CMap mapping tables are accompanied by the BSD 3-Clause license notice, and Unicode-derived data are accompanied by the Unicode License V3 notice. See the files in `LICENSES/` for details. These third-party notices apply to the corresponding data, not to the original VlcPdfTools source code.

## Author

Vincenzo Lo Cicero\
vincenzolocicero68@gmail.com
