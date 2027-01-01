#!/usr/bin/env bash
# The library must give the same results whatever the locale of the host program:
# non-ASCII case folding (LC_CTYPE) and PDF real numbers (LC_NUMERIC).
# Loads the shared library with the Python binding. Exit status 77 = skipped.
set -u
SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)" || exit 1
source "$SCRIPT_DIR/common_paths.sh"

PY=""
for p in python3 python; do
	if command -v "$p" >/dev/null 2>&1 && "$p" -c 'import ctypes' >/dev/null 2>&1; then
		PY="$p"
		break
	fi
done
[ -n "$PY" ] || { echo "SKIP: python not found"; exit 77; }

# The library that belongs to the executable under test (libtool build tree)
EXE_DIR="$(cd -- "$(dirname -- "$MY_PDF_SEARCH_EXE")" 2>/dev/null && pwd -P)"
LIB="${VLCPDFTOOLS_LIB:-}"
for d in "${EXE_DIR:-.}/../../../src/.libs" "$SCRIPT_DIR/../src/.libs" "$PWD/src/.libs"; do
	[ -n "$LIB" ] && break
	for f in "$d/libvlcpdftools.so" "$d/libvlcpdftools.dylib" "$d"/libvlcpdftools*.dll; do
		if [ -f "$f" ]; then
			LIB="$f"
			break
		fi
	done
done
[ -n "$LIB" ] || { echo "SKIP: shared library not found"; exit 77; }

VLCPDFTOOLS_LIB="$LIB" PYTHONDONTWRITEBYTECODE=1 "$PY" - "$SCRIPT_DIR/../examples/python" <<'PYEOF'
import locale
import os
import sys
import tempfile

sys.path.insert(0, sys.argv[1])
try:
    import vlcpdftools as mp
except OSError as e:
    print("SKIP: cannot load the library: %s" % e)
    sys.exit(77)

# "Öl öl ÈSTE èste", WinAnsiEncoding, placed with real numbers
# (a comma-decimal locale would read 0.1 as 0 and collapse the whole page)
content = (b"q 0.1 0 0 0.1 0 0 cm BT /F1 125.5 Tf 725.5 7002.5 Td (\\326l \\366l) Tj 0.0 -207.5 Td "
           b"[(\\310STE) -600.5 (\\350ste)] TJ ET Q")
objs = [
    b"<< /Type /Catalog /Pages 2 0 R >>",
    b"<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
    b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 595.5 842.25] /Contents 4 0 R /Resources << /Font << /F1 5 0 R >> >> >>",
    b"<< /Length %d >>\nstream\n" % len(content) + content + b"\nendstream",
    b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding /WinAnsiEncoding >>",
]
pdf = b"%PDF-1.7\n"
offsets = []
for n, body in enumerate(objs, 1):
    offsets.append(len(pdf))
    pdf += b"%d 0 obj\n" % n + body + b"\nendobj\n"
xref = len(pdf)
pdf += b"xref\n0 %d\n0000000000 65535 f \n" % (len(objs) + 1)
pdf += b"".join(b"%010d 00000 n \n" % o for o in offsets)
pdf += b"trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (len(objs) + 1, xref)

fd, path = tempfile.mkstemp(suffix=".pdf")
os.write(fd, pdf)
os.close(fd)

results = {}
try:
    for name in ("C", "C.UTF-8", "it_IT.UTF-8", "de_DE.UTF-8", "fr_FR.UTF-8", "Italian_Italy.1252"):
        try:
            locale.setlocale(locale.LC_ALL, name)
        except locale.Error:
            continue
        with mp.Context() as ctx:
            text = []
            ctx.on_page_text(lambda f, page, t: text.append(t))
            ctx.process_file(path)
            page_text = " ".join("".join(text).split())
            words = sorted(ctx.extract_words(path))
        results[name] = (page_text, words)
finally:
    os.unlink(path)

expected = ("\u00d6l \u00f6l \u00c8STE \u00e8ste", [("\u00e8ste", 2), ("\u00f6l", 2)])
failed = 0
for name, got in results.items():
    ok = (got == expected)
    failed += not ok
    print("%s: same results with locale %s%s" % ("PASS" if ok else "FAIL", name, "" if ok else " -> %r" % (got,)))
sys.exit(1 if failed else 0)
PYEOF
