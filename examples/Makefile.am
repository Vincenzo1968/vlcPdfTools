# Examples of use of libvlcpdftools.
#   c/console   the command line program 'vlcpdftools' (always built and installed)
#   c/gtk4      graphical example, built with --enable-examples if GTK4 is found
#   cpp/console C++17 wrapper + console example, built with --enable-examples
#   python      ctypes binding + script (not built: sources installed)
#   ruby        Fiddle binding + script (not built: sources installed)
#   csharp      P/Invoke binding + .NET console project (not built: sources installed)
#   java        JNI wrapper + JAR (built with --enable-examples if JDK is found)
SUBDIRS = c/console

if BUILD_EXAMPLE_GTK4
SUBDIRS += c/gtk4
endif

if BUILD_EXAMPLE_CPP
SUBDIRS += cpp/console
endif

if BUILD_EXAMPLE_JAVA
SUBDIRS += java
endif

DIST_SUBDIRS = c/console c/gtk4 cpp/console java

if ENABLE_EXAMPLES
exampledir = $(docdir)/examples
nobase_dist_example_DATA = \
    README.md \
    python/vlcpdftools.py \
    python/extract_text.py \
    ruby/vlcpdftools.rb \
    ruby/extract_text.rb \
    csharp/VlcPdfTools.cs \
    csharp/Program.cs \
    csharp/VlcPdfToolsExample.csproj \
    rust/Cargo.toml \
    rust/README.md \
    rust/src/lib.rs \
    rust/src/main.rs
endif
