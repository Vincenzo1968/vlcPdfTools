#!/bin/bash
#
# Regression tests for overlapping glyph deduplication (faux bold, shadows, T* with TL=0)
# and preservation of legitimate repeated/adjacent characters.
#
# Exit status: 0 = all tests passed, 1 = at least one test failed,
#              2 = setup error.

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)" || exit 2
source "$SCRIPT_DIR/common_paths.sh"

EXE="$MY_PDF_SEARCH_EXE"
for a in "$@"; do
	EXE="$a"
done
EXE="$(my_pdf_resolve_exe "$EXE")"

if [ ! -x "$EXE" ]; then
	echo "Executable not found or not executable: $EXE"
	exit 2
fi
if ! command -v python3 >/dev/null 2>&1; then
	echo "python3 not found: it is needed to generate the test PDFs."
	exit 2
fi

WORK=$(mktemp -d) || exit 2
trap 'rm -rf "$WORK"' EXIT
cd "$WORK" || exit 2

python3 - "$WORK" <<'PY'
import sys, os

def build_pdf(path, content):
    objs = []
    objs.append(b"<< /Type /Catalog /Pages 2 0 R >>")
    objs.append(b"<< /Type /Pages /Kids [3 0 R] /Count 1 >>")
    objs.append(b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Contents 4 0 R"
                b" /Resources << /Font << /F1 5 0 R >> >> >>")
    objs.append(b"<< /Length %d >>\nstream\n" % len(content) + content + b"\nendstream")
    objs.append(b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding /WinAnsiEncoding >>")
    out = b"%PDF-1.4\n"
    offs = []
    for i, o in enumerate(objs, 1):
        offs.append(len(out))
        out += b"%d 0 obj\n" % i + o + b"\nendobj\n"
    xref = len(out)
    out += b"xref\n0 %d\n0000000000 65535 f \n" % (len(objs) + 1)
    for off in offs:
        out += b"%010d 00000 n \n" % off
    out += b"trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (len(objs) + 1, xref)
    with open(path, "wb") as f:
        f.write(out)

d = sys.argv[1]

# Case 1: Two overlapping words (stroke 1 Tr + fill 0 Tr at same coordinates)
build_pdf(os.path.join(d, "case1_stroke_fill.pdf"),
          b"BT /F1 24 Tf 1 Tr 100 700 Td (TITOLO) Tj 0 Tr 1 0 0 1 100 700 Tm (TITOLO) Tj ET")

# Case 2: CHIARI drawn twice using T* with TL=0 (newspaper masthead style)
build_pdf(os.path.join(d, "case2_chiari_tstar.pdf"),
          b"BT /F1 1 Tf 1 Tr 40 0 0 45 100 700 Tm (CHIARI) Tj 0 Tr T* (CHIARI) Tj ET")

# Case 3: Word with legitimate doubled letters ("lettera")
build_pdf(os.path.join(d, "case3_lettera.pdf"),
          b"BT /F1 12 Tf 100 700 Td (lettera) Tj ET")

# Case 4: Number with consecutive repeated digits ("2022")
build_pdf(os.path.join(d, "case4_2022.pdf"),
          b"BT /F1 12 Tf 100 700 Td (2022) Tj ET")

# Case 5: Two different words at the exact same coordinates
build_pdf(os.path.join(d, "case5_different_words.pdf"),
          b"BT /F1 14 Tf 100 700 Td (PRIMA) Tj 1 0 0 1 100 700 Tm (SECONDA) Tj ET")

# Case 6: Close / tight-kerned identical glyphs that do NOT overlap ("III" and tight TJ kerning)
build_pdf(os.path.join(d, "case6_close_non_overlapping.pdf"),
          b"BT /F1 12 Tf 100 700 Td [(III) 40 (ll) 40 (mm)] TJ ET")
PY

passed=0
failed=0

check_case() {
	local name="$1"
	local pdf="$2"
	local expected_pattern="$3"
	local forbidden_pattern="$4"

	local out
	out=$("$EXE" -e="$pdf" -f=1 -t=1 2>/dev/null)
	local rc=$?

	if [ $rc -ne 0 ]; then
		echo "FAIL [$name]: exit code $rc"
		failed=$((failed + 1))
		return
	fi

	if ! printf '%s\n' "$out" | grep -Fq "$expected_pattern"; then
		echo "FAIL [$name]: expected '$expected_pattern' not found in output:"
		printf '%s\n' "$out"
		failed=$((failed + 1))
		return
	fi

	if [ -n "$forbidden_pattern" ] && printf '%s\n' "$out" | grep -Fq "$forbidden_pattern"; then
		echo "FAIL [$name]: forbidden duplicate '$forbidden_pattern' found in output:"
		printf '%s\n' "$out"
		failed=$((failed + 1))
		return
	fi

	echo "PASS [$name]"
	passed=$((passed + 1))
}

check_case "1. Stroke+Fill overlapping word"   "$WORK/case1_stroke_fill.pdf"         "TITOLO"  "TITOLOTITOLO"
check_case "2. CHIARI twice with T* (TL=0)"     "$WORK/case2_chiari_tstar.pdf"        "CHIARI"  "CHIARICHIARI"
check_case "3. Doubled letters (lettera)"       "$WORK/case3_lettera.pdf"             "lettera" ""
check_case "4. Repeated digits (2022)"          "$WORK/case4_2022.pdf"                "2022"    ""
check_case "5a. Different words same pos (1)"   "$WORK/case5_different_words.pdf"     "PRIMA"   ""
check_case "5b. Different words same pos (2)"   "$WORK/case5_different_words.pdf"     "SECONDA" ""
check_case "6a. Close non-overlapping (III)"    "$WORK/case6_close_non_overlapping.pdf" "III"     ""
check_case "6b. Close non-overlapping (ll)"     "$WORK/case6_close_non_overlapping.pdf" "ll"      ""
check_case "6c. Close non-overlapping (mm)"     "$WORK/case6_close_non_overlapping.pdf" "mm"      ""

echo "Deduplication tests: passed=$passed, failed=$failed"
[ $failed -eq 0 ]
