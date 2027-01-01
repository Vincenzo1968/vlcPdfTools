# libvlcpdftools examples

All examples use **only the public API** (`vlcpdftools.h`).

| Folder | Language | What | Built |
|---|---|---|---|
| `c/console` | C | the command line program `vlcpdftools` | always |
| `c/gtk4` | C + GTK4 | graphical front ends (`vlcpdftools-gtk4`, `vlcpdftools-gtk4-advanced`) | `--enable-examples` (needs GTK4) |
| `cpp/console` | C++17 | header-only RAII wrapper (`vlcpdftools.hpp`) + console program | `--enable-examples` |
| `python` | Python 3 (ctypes) | binding (`vlcpdftools.py`) + `extract_text.py` | no (scripts) |
| `ruby` | Ruby 3 (Fiddle) | binding (`vlcpdftools.rb`) + `extract_text.rb` | no (scripts) |
| `csharp` | C# (.NET 8, P/Invoke) | binding (`VlcPdfTools.cs`) + console project | no (`dotnet run`) |
| `java` | Java 11+ (JNI) | JNI bridge (`vlcpdf_jni.c`) + `VlcPdfTools.java` + `ExtractText.java` | `--enable-examples` (needs JDK) |

After `make install` the sources are in `<prefix>/share/doc/vlcpdftools/examples/`.
The installed library is described by `pkg-config`:

    cc main.c $(pkg-config --cflags --libs vlcpdftools) -o prog

Extracted text and words do not depend on the locale of your program: you do not need `setlocale`.

## Word filters

With `--extractwordsfrom` every console example accepts `-c=N` / `--min-count=N`, `-l=N` / `--min-length=N`,
`--min-max-count=MIN-MAX` and `--min-max-length=MIN-MAX` (bounds included):

    python3 extract_text.py file.pdf --extractwordsfrom --min-max-count=2-5 --min-max-length=8-13

## Rules valid for every language

* Call `vlcpdf_Init()` once per process (and `vlcpdf_Shutdown()` at the end), then create a
  `vlcpdf_Context` (`vlcpdf_CreateContext`). One context per thread.
* All strings are UTF-8 (`char *`). The library never prints, never writes files, never calls `setlocale`:
  text, found words and messages come through the callbacks, each with a `user_data` pointer.
* A callback must never raise an exception / `longjmp` towards the library: catch it, return nonzero (stop
  the processing) and report it after the `vlcpdf_Process*` call (the bindings do it for you).
* Return value of `vlcpdf_ProcessFile`: `VLCPDF_OK`, `VLCPDF_ERR_ENCRYPTED` (file skipped: password missing,
  wrong or cancelled), `VLCPDF_ERR_FILE_ERRORS` (non fatal errors), `VLCPDF_ERR_CANCELLED`, ...
  `vlcpdf_ProcessDirectory` keeps going after the errors of single files.

## Running the scripts without installing

    cd examples/python
    VLCPDFTOOLS_LIB=../../src/.libs/libvlcpdftools.so python3 extract_text.py file.pdf

    cd examples/ruby
    VLCPDFTOOLS_LIB=../../src/.libs/libvlcpdftools.so ruby extract_text.rb file.pdf

    cd examples/csharp
    LD_LIBRARY_PATH=../../src/.libs dotnet run -- file.pdf

    cd examples/java
    LD_LIBRARY_PATH=../../src/.libs VLCPDFTOOLS_JNI_LIB=.libs/libvlcpdftools_jni.so java -cp vlcpdftools-example.jar ExtractText file.pdf

- `rust/` — Zero-dependency Rust FFI binding (`src/lib.rs`) and CLI example (`src/main.rs`).
