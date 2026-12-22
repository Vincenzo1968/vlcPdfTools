#!/usr/bin/env bash
# Tests --dehyphenate=none|soft|all and CLI option validation.
# Exit status: 0 = passed, 1 = failed, 77 = skipped.

set -u
export LC_ALL=C.UTF-8
SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)" || exit 1
source "$SCRIPT_DIR/common_paths.sh"

EXE="${EXE:-$MY_PDF_SEARCH_EXE}"
command -v "$EXE" >/dev/null 2>&1 || { echo "ERROR: executable not found: $EXE" >&2; exit 1; }
EXE="$(my_pdf_resolve_exe "$EXE")"
command -v python3 >/dev/null || { my_pdf_skip "python3 not found"; exit $?; }

my_pdf_prepare_report_dir || exit 1
cd -- "$MY_PDF_REPORT_DIR" || exit 1

TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

fail=0
ok() { printf '[OK]   %s\n' "$1"; }
ko() { printf '[FAIL] %s\n' "$1"; fail=$((fail + 1)); }

PDF="$TMP/dehyphen.pdf"
python3 - "$PDF" <<'PYEOF'
import sys

# Build a minimal valid PDF using /ActualText with UTF-16BE BOM for U+00AD (soft hyphen):
def u16_hex(s):
    return b"<FEFF" + s.encode("utf-16-be").hex().upper().encode("ascii") + b">"

stream = (
    b"BT\n"
    b"/F1 12 Tf\n"
    b"72 720 Td\n"
    b"(punta alla riele-) Tj\n"
    b"0 -16 Td\n"
    b"(zione per il mandato.) Tj\n"
    b"0 -16 Td\n"
    b"/Span << /ActualText " + u16_hex("parola con soft\u00ad") + b" >> BDC (parola con soft-) Tj EMC\n"
    b"0 -16 Td\n"
    b"(hyphen finale.) Tj\n"
    b"ET\n"
)

objs = [
    b"1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n",
    b"2 0 obj\n<< /Type /Pages /Kids [3 0 R] /Count 1 >>\nendobj\n",
    b"3 0 obj\n<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << /Font << /F1 4 0 R >> >> /Contents 5 0 R >>\nendobj\n",
    b"4 0 obj\n<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding /WinAnsiEncoding >>\nendobj\n",
    b"5 0 obj\n<< /Length " + str(len(stream)).encode("ascii") + b" >>\nstream\n" + stream + b"endstream\nendobj\n",
]

out = bytearray(b"%PDF-1.4\n")
offsets = [0]
for obj in objs:
    offsets.append(len(out))
    out.extend(obj)

xref_pos = len(out)
out.extend(f"xref\n0 {len(objs) + 1}\n".encode("ascii"))
out.extend(b"0000000000 65535 f \n")
for off in offsets[1:]:
    out.extend(f"{off:010d} 00000 n \n".encode("ascii"))

out.extend(
    f"trailer\n<< /Size {len(objs) + 1} /Root 1 0 R >>\nstartxref\n{xref_pos}\n%%EOF\n".encode("ascii")
)

with open(sys.argv[1], "wb") as f:
    f.write(out)
PYEOF

echo "=== 1. Dehyphenation modes ==="

out_default="$("$EXE" -e="$PDF" </dev/null)"
if [[ "$out_default" == *"punta alla riele-"* && "$out_default" == *"zione per il mandato."* ]]; then
    ok "default mode keeps end-of-line hyphen"
else
    ko "default mode unexpected output"
fi

out_none="$("$EXE" -e="$PDF" --dehyphenate=none </dev/null)"
if [[ "$out_none" == "$out_default" ]]; then
    ok "--dehyphenate=none matches default output"
else
    ko "--dehyphenate=none differs from default output"
fi

out_soft="$("$EXE" -e="$PDF" --dehyphenate=soft </dev/null)"
if [[ "$out_soft" == *"punta alla riele-"* && "$out_soft" == *"parola con softhyphen"* && "$out_soft" == *$'parola con softhyphen\nfinale.'* ]]; then
    ok "--dehyphenate=soft removes soft hyphen only and preserves standard hyphen"
else
    ko "--dehyphenate=soft unexpected output"
fi

out_all="$("$EXE" -e="$PDF" --dehyphenate=all </dev/null)"
if [[ "$out_all" == *$'punta alla rielezione\nper il mandato.'* && "$out_all" == *$'parola con softhyphen\nfinale.'* ]]; then
    ok "--dehyphenate=all removes both standard and soft hyphens"
else
    ko "--dehyphenate=all unexpected output"
fi

echo
echo "=== 2. Invalid option combinations ==="

check_err() {
    local desc="$1"; shift
    if out="$("$@" 2>&1 </dev/null)"; [[ "$out" == *"Error"* ]]; then
        ok "$desc"
    else
        ko "$desc (no error)"
    fi
}

check_err "--dehyphenate without -e"          "$EXE" -p="$TMP" -w="punta" --dehyphenate=all
check_err "--dehyphenate with --layout"       "$EXE" -e="$PDF" --layout --dehyphenate=all
check_err "--dehyphenate with --info"         "$EXE" -e="$PDF" --info --dehyphenate=all
check_err "--dehyphenate with --qdf"          "$EXE" -e="$PDF" --qdf --dehyphenate=all
check_err "--dehyphenate with --show-object"  "$EXE" -e="$PDF" --show-object=1 --dehyphenate=all
check_err "--dehyphenate with --list-images"  "$EXE" -e="$PDF" --list-images --dehyphenate=all
check_err "--dehyphenate with invalid value"  "$EXE" -e="$PDF" --dehyphenate=bogus

echo
if (( fail == 0 )); then echo "ALL TESTS PASSED"; exit 0; else echo "TESTS FAILED: $fail"; exit 1; fi
