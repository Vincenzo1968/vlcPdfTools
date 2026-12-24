#!/usr/bin/env bash
# Outline, annotations and attachments: plain, object-stream and encrypted PDFs written on the fly.
# Exit status: 0 passed, 77 skipped (python3 missing), other = failed.
# The object-stream and encrypted variants also need qpdf.
set -u
SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)" || exit 1
source "$SCRIPT_DIR/common_paths.sh"

command -v python3 >/dev/null 2>&1 || { my_pdf_skip "python3 not found"; exit $?; }
my_pdf_require_exe || exit 1
EXE="$(my_pdf_resolve_exe "$MY_PDF_SEARCH_EXE")"

WORK="$(mktemp -d "${TMPDIR:-/tmp}/vlcpdf_extras.XXXXXX")" || exit 1
trap 'rm -rf -- "$WORK"' EXIT
cd -- "$WORK" || exit 1

cat > mk.py <<'EOF'
import zlib


def pdf(name, objs):
    out = bytearray(b'%PDF-1.7\n')
    off = {}
    for n in sorted(objs):
        off[n] = len(out)
        out += b'%d 0 obj\n' % n + objs[n] + b'\nendobj\n'
    x = len(out)
    m = max(objs) + 1
    out += b'xref\n0 %d\n0000000000 65535 f \n' % m
    for n in range(1, m):
        out += (b'%010d 00000 n \n' % off[n]) if n in off else b'0000000000 65535 f \n'
    out += b'trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n' % (m, x)
    open(name, 'wb').write(out)


def stm(d, data):
    return b'<< %s /Length %d >>\nstream\n' % (d, len(data)) + data + b'\nendstream'


payload = bytes(range(256)) * 40
open('payload.bin', 'wb').write(payload)
pdf('plain.pdf', {
    1: b'<< /Type /Catalog /Pages 2 0 R /Outlines 10 0 R /Names << /EmbeddedFiles 20 0 R /Dests 30 0 R >> >>',
    2: b'<< /Type /Pages /Kids [3 0 R 4 0 R] /Count 2 >>',
    3: b'<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Contents 5 0 R /Resources << /Font << /F1 7 0 R >> >> >>',
    4: b'<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Contents 6 0 R /Annots [8 0 R] /Resources << /Font << /F1 7 0 R >> >> >>',
    5: stm(b'', b'BT /F1 12 Tf 72 700 Td (first page) Tj ET'),
    6: stm(b'', b'BT /F1 12 Tf 72 700 Td (the second page of the document) Tj ET'),
    7: b'<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>',
    8: b'<< /Type /Annot /Subtype /Text /Rect [10 50 30 70] /T (Author) /Contents (a \\(note\\) endobj) >>',
    10: b'<< /Type /Outlines /First 11 0 R >>',
    11: b'<< /Title (Citt\\340) /Parent 10 0 R /Next 12 0 R /Dest [3 0 R /Fit] >>',
    12: b'<< /Title (Named) /Parent 10 0 R /First 11 0 R /Next 11 0 R /A << /S /GoTo /D (sec.two) >> >>',
    20: b'<< /Kids [21 0 R 20 0 R] >>',
    21: b'<< /Names [(a) 22 0 R (b) 24 0 R] >>',
    22: b'<< /Type /Filespec /F (packed.bin) /EF << /F 23 0 R >> >>',
    23: stm(b'/Type /EmbeddedFile /Filter /FlateDecode', zlib.compress(payload)),
    24: b'<< /Type /Filespec /F (simple.bin) /EF << /F 25 0 R >> >>',
    25: stm(b'/Type /EmbeddedFile', payload),
    30: b'<< /Names [(sec.two) << /D [4 0 R /Fit] >>] >>',
})
EOF
python3 -I mk.py || exit 1

fails=0
check()
{
    if eval "$2"; then
        printf 'PASS: %s\n' "$1"
    else
        printf 'FAIL: %s\n' "$1"
        fails=$((fails + 1))
    fi
}

files=(plain)
if command -v qpdf >/dev/null 2>&1; then
    qpdf --warning-exit-0 --object-streams=generate plain.pdf objstm.pdf >/dev/null 2>&1 && files+=(objstm)
    qpdf --warning-exit-0 --encrypt "" owner 256 -- --object-streams=disable plain.pdf enc.pdf >/dev/null 2>&1 && files+=(enc)
    qpdf --warning-exit-0 --encrypt "" owner 256 -- --object-streams=generate plain.pdf encos.pdf >/dev/null 2>&1 && files+=(encos)
    qpdf --warning-exit-0 --encrypt secret owner 256 -- plain.pdf locked.pdf >/dev/null 2>&1
else
    echo "SKIP: qpdf not found, object-stream and encrypted variants not tested"
fi

for f in "${files[@]}"; do
    out="$(timeout 30 "$EXE" -e="$f.pdf" --outline </dev/null 2>/dev/null)"
    check "$f: outline titles and pages" '[[ "$out" == *"Città (page 1)"* && "$out" == *"Named (page 2)"* ]]'
    out="$(timeout 30 "$EXE" -e="$f.pdf" --annotations </dev/null 2>/dev/null)"
    check "$f: annotations" '[[ "$out" == *"[Page 2] Text (Author: Author): a (note) endobj"* ]]'
    mkdir -p "$f.d"
    timeout 30 "$EXE" -e="$f.pdf" --extract-attachments -o="$f.d" </dev/null >/dev/null 2>&1
    rc=$?
    check "$f: attachments extracted and identical" '((rc == 0)) && cmp -s payload.bin "$f.d/packed.bin" && cmp -s payload.bin "$f.d/simple.bin"'
done

"$EXE" -e=plain.pdf --extract-attachments -o="$WORK/missing/dir" </dev/null >/dev/null 2>&1
rc=$?
check "unwritable output directory gives exit status 2" '((rc == 2))'

if [[ -f locked.pdf ]]; then
    "$EXE" -e=locked.pdf --outline </dev/null >/dev/null 2>&1
    rc=$?
    check "missing password gives exit status 2" '((rc == 2))'
fi

out="$("$EXE" -p=plain.pdf --sentence="second page" --bbox 2>/dev/null)"
check "--sentence reports the bounding box" '[[ "$out" == *"[x="* ]]'

((fails == 0))
