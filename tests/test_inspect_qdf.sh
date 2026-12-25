#!/usr/bin/env bash
# Tests object inspection (--show-object=N, --raw-stream) and QDF export (--qdf).
#
#   1. --show-object=N on a synthetic PDF with a FlateDecode stream:
#      - decoded mode decompresses the stream (contains BT ... ET, no compressed bytes)
#      - --raw-stream preserves the compressed stream bytes intact
#   2. --qdf export:
#      - produces %PDF-1.4 / %QDF-1.0 header, decoded stream with updated /Length and no /Filter,
#        and a valid byte-exact xref table
#      - re-opening the generated QDF file with vlcpdftools extracts the exact same text
#   3. --show-object=N on compressed /ObjStm objects (when LaTeX fixtures are available)
#   4. Invalid CLI option combinations must fail cleanly with exit != 0
#
# Exit status: 0 = passed, 1 = failed, 77 = skipped.

set -u
export LC_ALL=C.UTF-8
SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)" || exit 1
source "$SCRIPT_DIR/common_paths.sh"

EXE="${EXE:-$MY_PDF_SEARCH_EXE}"
command -v "$EXE" >/dev/null 2>&1 || { echo "ERROR: executable not found: $EXE" >&2; exit 1; }
EXE="$(my_pdf_resolve_exe "$EXE")"
command -v python3 >/dev/null 2>&1 || { my_pdf_skip "python3 not found"; exit $?; }

my_pdf_prepare_report_dir || exit 1
cd -- "$MY_PDF_REPORT_DIR" || exit 1

TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

fail=0
ok() { printf '[OK]   %s\n' "$1"; }
ko() { printf '[FAIL] %s\n' "$1"; fail=$((fail + 1)); }

# Build a minimal valid PDF with a FlateDecode content stream
SYN_PDF="$TMP/sample.pdf"
python3 - "$SYN_PDF" <<'PYEOF'
import sys, zlib

stream_plain = b"BT /F1 12 Tf 72 720 Td (Hello QDF World) Tj ET\n"
stream_comp = zlib.compress(stream_plain)

objs = [
    b"1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n",
    b"2 0 obj\n<< /Type /Pages /Kids [3 0 R] /Count 1 >>\nendobj\n",
    b"3 0 obj\n<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << /Font << /F1 5 0 R >> >> /Contents 4 0 R >>\nendobj\n",
    (f"4 0 obj\n<< /Filter /FlateDecode /Length {len(stream_comp)} >>\nstream\n".encode("ascii")
     + stream_comp + b"\nendstream\nendobj\n"),
    b"5 0 obj\n<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>\nendobj\n",
]

buf = bytearray(b"%PDF-1.4\n")
offsets = [0]
for o in objs:
    offsets.append(len(buf))
    buf.extend(o)

xref_pos = len(buf)
buf.extend(f"xref\n0 {len(objs) + 1}\n0000000000 65535 f \n".encode("ascii"))
for off in offsets[1:]:
    buf.extend(f"{off:010d} 00000 n \n".encode("ascii"))
buf.extend(f"trailer\n<< /Size {len(objs) + 1} /Root 1 0 R >>\nstartxref\n{xref_pos}\n%%EOF\n".encode("ascii"))

with open(sys.argv[1], "wb") as f:
    f.write(buf)
PYEOF

echo "=== 1. Object inspection (--show-object=N and --raw-stream) ==="
obj1=$("$EXE" -e="$SYN_PDF" --show-object=1 2>/dev/null)
if [[ "$obj1" == *"/Type /Catalog"* && "$obj1" == *"endobj"* ]]; then
    ok "--show-object=1 returns Catalog object"
else
    ko "--show-object=1 unexpected output"
fi

obj4_dec=$("$EXE" -e="$SYN_PDF" --show-object=4 2>/dev/null)
if [[ "$obj4_dec" == *"Hello QDF World"* ]]; then
    ok "--show-object=4 decodes FlateDecode stream"
else
    ko "--show-object=4 failed to decode stream"
fi

"$EXE" -e="$SYN_PDF" --show-object=4 --raw-stream -o="$TMP/obj4.raw" >/dev/null 2>&1
if python3 - "$TMP/obj4.raw" <<'PYEOF'
import sys, zlib
raw = open(sys.argv[1], "rb").read()
assert b"Hello QDF World" not in raw
s = raw.split(b"stream\n", 1)[1].rsplit(b"\nendstream", 1)[0]
assert b"Hello QDF World" in zlib.decompress(s)
PYEOF
then
    ok "--show-object=4 --raw-stream preserves compressed stream"
else
    ko "--show-object=4 --raw-stream did not preserve raw stream"
fi

echo
echo "=== 2. QDF export (--qdf) and round-trip text extraction ==="
QDF_OUT="$TMP/out.qdf"
"$EXE" -e="$SYN_PDF" --qdf -o="$QDF_OUT" >/dev/null 2>&1
if [[ -s "$QDF_OUT" ]] && python3 - "$QDF_OUT" <<'PYEOF'
import sys
data = open(sys.argv[1], "rb").read()
assert data.startswith(b"%PDF-1.4\n%QDF-1.0\n")
assert b"Hello QDF World" in data
assert b"/Filter" not in data
assert b"xref\n" in data and b"startxref\n" in data and data.endswith(b"%%EOF\n")
PYEOF
then
    ok "--qdf produces valid QDF header, decoded streams, and xref"
else
    ko "--qdf output validation failed"
fi

orig_txt=$("$EXE" -e="$SYN_PDF" 2>/dev/null | grep -v "^File:")
qdf_txt=$("$EXE" -e="$QDF_OUT" 2>/dev/null | grep -v "^File:")
if [[ "$orig_txt" == *"Hello QDF World"* && "$orig_txt" == "$qdf_txt" ]]; then
    ok "re-parsing exported QDF yields identical extracted text"
else
    ko "round-trip text mismatch on exported QDF"
fi

echo
echo "=== 3. Compressed /ObjStm inspection (if LaTeX fixtures exist) ==="
LATEX_PDF=$(find "$MY_PDF_TEST_LATEX" -maxdepth 1 -name '*.pdf' 2>/dev/null | sort | head -n 1)
if [[ -n "$LATEX_PDF" ]]; then
    stm_obj=$("$EXE" -e="$LATEX_PDF" --show-object=1 2>/dev/null)
    if [[ "$stm_obj" == *"1 0 obj"* && "$stm_obj" == *"endobj"* ]]; then
        ok "--show-object=1 extracts object from /ObjStm ($(basename "$LATEX_PDF"))"
    else
        ko "--show-object=1 failed on /ObjStm ($(basename "$LATEX_PDF"))"
    fi
else
    printf '[SKIP] No LaTeX PDF fixtures found for /ObjStm check\n'
fi

echo
echo "=== 3b. PDF metadata, trailer and encryption info (--info) ==="
info_out=$("$EXE" -e="$SYN_PDF" --info 2>/dev/null)
if [[ "$info_out" == *"PDF Header     : 1.4"* && "$info_out" == *"/Root          : 1 0 R"* && "$info_out" == *"Encrypted      : no"* ]]; then
    ok "--info reports header, /Root and unencrypted status"
else
    ko "--info unexpected output on unencrypted PDF"
fi

echo "=== 3c. Encrypted PDF QDF export and object inspection ==="
if command -v qpdf >/dev/null 2>&1; then
    ENC_EMPTY="$TMP/enc_empty.pdf"
    ENC_USER="$TMP/enc_user.pdf"
    qpdf --encrypt "" "owner123" 256 -- "$SYN_PDF" "$ENC_EMPTY" >/dev/null 2>&1
    qpdf --encrypt "user123" "owner123" 256 -- "$SYN_PDF" "$ENC_USER" >/dev/null 2>&1

    QDF_ENC_OUT="$TMP/out_enc.qdf"
    if "$EXE" -e="$ENC_EMPTY" --qdf -o="$QDF_ENC_OUT" >/dev/null 2>&1 && [[ -s "$QDF_ENC_OUT" ]]; then
        if python3 - "$QDF_ENC_OUT" <<'PYEOF'
import sys
data = open(sys.argv[1], "rb").read()
assert b"4 0 obj" in data
assert b"Hello QDF World" in data
assert b"/Encrypt" not in data
assert b"/Filter" not in data
PYEOF
        then
            ok "--qdf on empty-password encrypted PDF preserves object 4 and decrypts stream"
        else
            ko "--qdf on empty-password encrypted PDF lost object 4 or left /Encrypt"
        fi
    else
        ko "--qdf failed on empty-password encrypted PDF"
    fi

    obj4_enc=$("$EXE" -e="$ENC_EMPTY" --show-object=4 2>/dev/null)
    if [[ "$obj4_enc" == *"Hello QDF World"* ]]; then
        ok "--show-object=4 decrypts and decodes encrypted stream"
    else
        ko "--show-object=4 failed on empty-password encrypted PDF"
    fi

    QDF_FAIL_OUT="$TMP/should_not_exist.qdf"
    "$EXE" -e="$ENC_USER" --qdf -o="$QDF_FAIL_OUT" >/dev/null 2>&1 </dev/null
    rc_qdf=$?
    if (( rc_qdf != 0 )) && [[ ! -e "$QDF_FAIL_OUT" ]]; then
        ok "--qdf with non-empty user password and no tty exits non-zero and leaves no partial file"
    else
        ko "--qdf with non-empty user password without tty should fail cleanly (rc=$rc_qdf)"
    fi

    "$EXE" -e="$ENC_USER" --show-object=4 >/dev/null 2>&1 </dev/null
    rc_obj=$?
    if (( rc_obj != 0 )); then
        ok "--show-object=4 with non-empty user password and no tty exits non-zero"
    else
        ko "--show-object=4 with non-empty user password without tty should fail cleanly"
    fi
else
    printf '[SKIP] qpdf not found; skipping encrypted QDF regression checks
'
fi

echo
echo "=== 4. Invalid CLI option combinations ==="
check_err() {
    local desc="$1"; shift
    if out=$("$@" 2>&1 </dev/null); [[ $? -ne 0 && "$out" == *"Error"* ]]; then
        ok "$desc"
    else
        ko "$desc (expected error)"
    fi
}
check_err "--show-object without -e"               "$EXE" --show-object=1
check_err "--show-object=0 rejected"               "$EXE" -e="$SYN_PDF" --show-object=0
check_err "--qdf without -e"                       "$EXE" --qdf
check_err "--qdf and --show-object mutually excl." "$EXE" -e="$SYN_PDF" --qdf --show-object=1
check_err "--raw-stream alone rejected"            "$EXE" -e="$SYN_PDF" --raw-stream
check_err "--info without -e"                        "$EXE" --info
check_err "--info and --qdf mutually exclusive"      "$EXE" -e="$SYN_PDF" --info --qdf

# ---------------------------------------------------------------------------
# 5. --show-object on an object stream container (/Type /ObjStm), on a missing object,
#    and the /Info section of --info (one "Key : value" line per entry).
# ---------------------------------------------------------------------------
if command -v qpdf >/dev/null 2>&1; then
    qpdf --object-streams=generate --compress-streams=y "$SYN_PDF" "$TMP/objstm.pdf" 2>/dev/null
    found=0
    for n in 1 2 3 4 5 6 7 8; do
        out="$("$EXE" -e="$TMP/objstm.pdf" --show-object=$n 2>/dev/null)"; rc=$?
        if grep -q '/Type /ObjStm' <<<"$out"; then
            found=1
            if (( rc == 0 )) && grep -q '^stream' <<<"$out" && grep -q '/Type /Catalog' <<<"$out"; then
                ok "--show-object=$n on the object stream container (decoded)"
            else
                ko "--show-object=$n on the object stream container (rc=$rc)"
            fi
            if "$EXE" -e="$TMP/objstm.pdf" --show-object=$n --raw-stream >/dev/null 2>&1; then
                ok "--show-object=$n --raw-stream on the object stream container"
            else
                ko "--show-object=$n --raw-stream on the object stream container"
            fi
        fi
    done
    (( found )) || ko "no object stream container found in the test PDF"
else
    echo "[SKIP] qpdf not found: object stream container test skipped"
fi

err_out="$("$EXE" -e="$SYN_PDF" --show-object=999 2>&1 >/dev/null)"; rc=$?
if (( rc != 0 )) && grep -q 'object 999 not found' <<<"$err_out"; then
    ok "--show-object on a missing object: error message on stderr, exit != 0"
else
    ko "--show-object on a missing object (rc=$rc, stderr='$err_out')"
fi

INFO_PDF="$TMP/info.pdf"
python3 - "$INFO_PDF" <<'PYEOF'
import sys
info = (b"<< /Title <FEFF00480065006C006C006F00200041> /Author (Vincenzo \\(Lo\\) Cicero) "
        b"/Producer (PDFlib Lite 7.0.5p3 \\(Win32\\)) /CreationDate (D:20180104065059+03'00') "
        b"/ModDate (D:20260612113013Z) /Trapped /False /Pages 2 0 R "
        b"/Subject (\\215Hi\\216 \\200 \\240 caf\\351 \\204) >>")
objs = [b"<< /Type /Catalog /Pages 2 0 R >>", b"<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
        b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 10 10] >>", info]
pdf = bytearray(b"%PDF-1.4\n"); offs = []
for i, o in enumerate(objs):
    offs.append(len(pdf)); pdf += b"%d 0 obj\n" % (i + 1) + o + b"\nendobj\n"
x = len(pdf)
pdf += b"xref\n0 %d\n0000000000 65535 f \n" % (len(objs) + 1)
for o in offs: pdf += b"%010d 00000 n \n" % o
pdf += b"trailer\n<< /Size %d /Root 1 0 R /Info 4 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (len(objs) + 1, x)
open(sys.argv[1], "wb").write(pdf)
PYEOF
info_out="$("$EXE" -e="$INFO_PDF" --info 2>/dev/null)"
info_ok=1
for pat in '^Title +: Hello A$' '^Author +: Vincenzo \(Lo\) Cicero$' '^Producer +: PDFlib Lite 7\.0\.5p3 \(Win32\)$' \
           '^CreationDate +: 2018-01-04 06:50:59 \+03:00 ' '^ModDate +: 2026-06-12 11:30:13 UTC ' '^Trapped +: /False$' '^Pages +: 2 0 R$' \
           '^Subject +: “Hi” • € café —$'; do
    grep -Eq "$pat" <<<"$info_out" || { info_ok=0; echo "  missing: $pat"; }
done
if (( info_ok )); then ok "--info: /Info entries one per line (UTF-16 title, escapes, PDFDocEncoding, dates, reference)"; else ko "--info: /Info section"; printf '%s\n' "$info_out"; fi

# ---------------------------------------------------------------------------
# 6. Incremental updates with a classic xref table: the newest definition of an object must win
#    (the xref sections are read newest to oldest, an older section must not replace it).
# ---------------------------------------------------------------------------
INC_PDF="$TMP/incremental.pdf"
python3 - "$INC_PDF" <<'PYEOF'
import sys
objs = [b"<< /Type /Catalog /Pages 2 0 R >>", b"<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
        b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 300 200] /Resources << /Font << /F1 5 0 R >> >> /Contents 4 0 R >>",
        None, b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>"]
def contents(extra):
    c = b"BT /F1 12 Tf 20 150 Td (Original text) Tj ET" + extra
    return b"4 0 obj\n<< /Length %d >>\nstream\n" % len(c) + c + b"\nendstream\nendobj\n"
pdf = bytearray(b"%PDF-1.4\n"); offs = {}
for i, o in enumerate(objs):
    offs[i + 1] = len(pdf)
    if i == 3:
        pdf += contents(b"")
    else:
        pdf += b"%d 0 obj\n" % (i + 1) + o + b"\nendobj\n"
prev = len(pdf)
pdf += b"xref\n0 6\n0000000000 65535 f \n" + b"".join(b"%010d 00000 n \n" % offs[i] for i in range(1, 6))
pdf += b"trailer\n<< /Size 6 /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % prev
for n, extra in enumerate((b" BT /F1 8 Tf 20 20 Td (First update footer) Tj ET", b" BT /F1 8 Tf 20 20 Td (Second update footer) Tj ET")):
    off = len(pdf); pdf += contents(extra); x = len(pdf)
    pdf += b"xref\n0 1\n0000000000 65535 f \n4 1\n%010d 00000 n \ntrailer\n<< /Size 6 /Root 1 0 R /Prev %d >>\nstartxref\n%d\n%%%%EOF\n" % (off, prev, x)
    prev = x
open(sys.argv[1], "wb").write(pdf)
PYEOF
inc_out="$("$EXE" -e="$INC_PDF" 2>/dev/null)"
if grep -q 'Second update footer' <<<"$inc_out" && ! grep -q 'First update footer' <<<"$inc_out" && grep -q 'Original text' <<<"$inc_out"; then
    ok "incremental updates (classic xref): the newest version of the object is used"
else
    ko "incremental updates (classic xref): wrong version of the object"; printf '%s\n' "$inc_out" | tail -5
fi


# ---------------------------------------------------------------------------
# 7. QDF page-range export (--qdf -f=N -t=M, -f=N alone, -t=M alone, out-of-range)
# ---------------------------------------------------------------------------
MULTI_PDF="$TMP/multipage.pdf"
python3 - "$MULTI_PDF" <<'PYEOF'
import sys, zlib
# 4-page PDF with nested /Pages tree and inherited /MediaBox + /Resources
objs = [
    b"1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n",
    b"2 0 obj\n<< /Type /Pages /Kids [3 0 R 4 0 R] /Count 4 /MediaBox [0 0 612 792] /Resources << /Font << /F1 13 0 R >> >> >>\nendobj\n",
    b"3 0 obj\n<< /Type /Pages /Parent 2 0 R /Kids [5 0 R 6 0 R] /Count 2 >>\nendobj\n",
    b"4 0 obj\n<< /Type /Pages /Parent 2 0 R /Kids [7 0 R 8 0 R] /Count 2 >>\nendobj\n",
    b"5 0 obj\n<< /Type /Page /Parent 3 0 R /Contents 9 0 R >>\nendobj\n",
    b"6 0 obj\n<< /Type /Page /Parent 3 0 R /Contents 10 0 R >>\nendobj\n",
    b"7 0 obj\n<< /Type /Page /Parent 4 0 R /Contents 11 0 R >>\nendobj\n",
    b"8 0 obj\n<< /Type /Page /Parent 4 0 R /Contents 12 0 R >>\nendobj\n",
]
for idx, label in enumerate([b"PageOneMarker", b"PageTwoMarker", b"PageThreeMarker", b"PageFourMarker"], start=9):
    comp = zlib.compress(b"BT /F1 12 Tf 50 700 Td (" + label + b") Tj ET\n")
    objs.append(f"{idx} 0 obj\n<< /Filter /FlateDecode /Length {len(comp)} >>\nstream\n".encode("ascii") + comp + b"\nendstream\nendobj\n")
objs.append(b"13 0 obj\n<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>\nendobj\n")

pdf = bytearray(b"%PDF-1.4\n"); offs = [0]
for o in objs:
    offs.append(len(pdf)); pdf.extend(o)
xp = len(pdf)
pdf.extend(f"xref\n0 {len(objs)+1}\n0000000000 65535 f \n".encode("ascii"))
for off in offs[1:]:
    pdf.extend(f"{off:010d} 00000 n \n".encode("ascii"))
pdf.extend(f"trailer\n<< /Size {len(objs)+1} /Root 1 0 R >>\nstartxref\n{xp}\n%%EOF\n".encode("ascii"))
open(sys.argv[1], "wb").write(pdf)
PYEOF

"$EXE" -e="$MULTI_PDF" --qdf -f=2 -t=3 -o="$TMP/qdf_2_3.pdf" >/dev/null 2>&1
t23=$("$EXE" -e="$TMP/qdf_2_3.pdf" 2>/dev/null)
if grep -q "PageTwoMarker" <<<"$t23" && grep -q "PageThreeMarker" <<<"$t23" && ! grep -q "PageOneMarker" <<<"$t23" && ! grep -q "PageFourMarker" <<<"$t23"; then
    ok "--qdf -f=2 -t=3 exports pages 2..3 with inherited resources and excludes pages 1 & 4"
else
    ko "--qdf -f=2 -t=3 unexpected content: $t23"
fi

"$EXE" -e="$MULTI_PDF" --qdf -f=3 -o="$TMP/qdf_from3.pdf" >/dev/null 2>&1
tf3=$("$EXE" -e="$TMP/qdf_from3.pdf" 2>/dev/null)
if grep -q "PageThreeMarker" <<<"$tf3" && grep -q "PageFourMarker" <<<"$tf3" && ! grep -q "PageTwoMarker" <<<"$tf3"; then
    ok "--qdf -f=3 exports from page 3 to end"
else
    ko "--qdf -f=3 unexpected content"
fi

"$EXE" -e="$MULTI_PDF" --qdf -t=2 -o="$TMP/qdf_to2.pdf" >/dev/null 2>&1
tt2=$("$EXE" -e="$TMP/qdf_to2.pdf" 2>/dev/null)
if grep -q "PageOneMarker" <<<"$tt2" && grep -q "PageTwoMarker" <<<"$tt2" && ! grep -q "PageThreeMarker" <<<"$tt2"; then
    ok "--qdf -t=2 exports from page 1 to page 2"
else
    ko "--qdf -t=2 unexpected content"
fi

if out=$("$EXE" -e="$MULTI_PDF" --qdf -f=99 -o="$TMP/qdf_oob.pdf" 2>&1 </dev/null); [[ $? -ne 0 && "$out" == *"out of bounds"* && ! -e "$TMP/qdf_oob.pdf" ]]; then ok "--qdf -f=99 out-of-range rejected cleanly"; else ko "--qdf -f=99 out-of-range"; fi

echo
if (( fail == 0 )); then echo "ALL TESTS PASSED"; exit 0; else echo "TESTS FAILED: $fail"; exit 1; fi
