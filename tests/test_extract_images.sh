#!/usr/bin/env bash
set -euo pipefail
SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)"
source "$SCRIPT_DIR/common_paths.sh"

my_pdf_require_exe || exit 1

TMP_DIR="$(mktemp -d)"
trap 'rm -rf "$TMP_DIR"' EXIT

PDF_FILE="$TMP_DIR/synthetic_images.pdf"

python3 - "$PDF_FILE" << 'PYEOF'
import sys, zlib

out_path = sys.argv[1]

# 1) 4x4 RGB FlateDecode image
rgb_raw = bytes([255, 0, 0,  0, 255, 0,  0, 0, 255,  255, 255, 0] * 4)
rgb_comp = zlib.compress(rgb_raw)

# 2) 2x2 Grayscale uncompressed image
gray_raw = bytes([0, 85, 170, 255])

content = b"q 72 0 0 72 50 700 cm /Im1 Do Q\nq 144 0 0 144 200 700 cm /Im2 Do Q\n"

objs = []
objs.append(b"1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n")
objs.append(b"2 0 obj\n<< /Type /Pages /Kids [3 0 R] /Count 1 >>\nendobj\n")
objs.append(b"3 0 obj\n<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << /XObject << /Im1 4 0 R /Im2 5 0 R >> >> /Contents 6 0 R >>\nendobj\n")
objs.append(f"4 0 obj\n<< /Type /XObject /Subtype /Image /Width 4 /Height 4 /ColorSpace /DeviceRGB /BitsPerComponent 8 /Filter /FlateDecode /Length {len(rgb_comp)} >>\nstream\n".encode() + rgb_comp + b"\nendstream\nendobj\n")
objs.append(f"5 0 obj\n<< /Type /XObject /Subtype /Image /Width 2 /Height 2 /ColorSpace /DeviceGray /BitsPerComponent 8 /Length {len(gray_raw)} >>\nstream\n".encode() + gray_raw + b"\nendstream\nendobj\n")
objs.append(f"6 0 obj\n<< /Length {len(content)} >>\nstream\n".encode() + content + b"\nendstream\nendobj\n")

pdf = bytearray(b"%PDF-1.4\n")
offsets = [0]
for obj in objs:
    offsets.append(len(pdf))
    pdf.extend(obj)

xref_pos = len(pdf)
pdf.extend(f"xref\n0 {len(offsets)}\n".encode())
pdf.extend(b"0000000000 65535 f \n")
for off in offsets[1:]:
    pdf.extend(f"{off:010d} 00000 n \n".encode())
pdf.extend(f"trailer\n<< /Size {len(offsets)} /Root 1 0 R >>\nstartxref\n{xref_pos}\n%%EOF\n".encode())

with open(out_path, "wb") as f:
    f.write(pdf)
PYEOF

LIST_OUT="$("$MY_PDF_SEARCH_EXE" -e="$PDF_FILE" --list-images)"
echo "$LIST_OUT" | grep -q "4      4  rgb"
echo "$LIST_OUT" | grep -q "2      2  gray"

mkdir -p "$TMP_DIR/out_all" "$TMP_DIR/out_ppm"
"$MY_PDF_SEARCH_EXE" -e="$PDF_FILE" --extract-images --img-format=all -o="$TMP_DIR/out_all/img"
test -f "$TMP_DIR/out_all/img-000.png"
test -f "$TMP_DIR/out_all/img-001.png"
head -c 8 "$TMP_DIR/out_all/img-000.png" | grep -q "PNG"

"$MY_PDF_SEARCH_EXE" -e="$PDF_FILE" --extract-images --img-format=ppm -o="$TMP_DIR/out_ppm/img"
test -f "$TMP_DIR/out_ppm/img-000.ppm"
test -f "$TMP_DIR/out_ppm/img-001.pgm"
head -n 1 "$TMP_DIR/out_ppm/img-000.ppm" | grep -q "^P6$"
head -n 1 "$TMP_DIR/out_ppm/img-001.pgm" | grep -q "^P5$"

# ---------------------------------------------------------------------------
# Regression: image-only pages (no text at all), PNG predictors (Up/Sub/Average/Paeth)
# and encrypted PDFs. A 6-page PDF without any text used to be cut at page 3
# (the "no text in the first half of the pages" shortcut), and Average/Paeth
# predictors used to produce corrupted pixels.
# ---------------------------------------------------------------------------
PRED_PDF="$TMP_DIR/predictor_6pages.pdf"
EXPECT_DIR="$TMP_DIR/expected"
mkdir -p "$EXPECT_DIR"

python3 - "$PRED_PDF" "$EXPECT_DIR" << 'PYEOF'
import sys, zlib, random
out_path, expect_dir = sys.argv[1], sys.argv[2]
random.seed(12345)
W, H, BPP, NPAGES = 13, 9, 3, 6

def paeth(a, b, c):
    p = a + b - c
    pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
    if pa <= pb and pa <= pc: return a
    if pb <= pc: return b
    return c

def png_encode(rows, ftype):
    out = bytearray(); prev = bytes(W * BPP)
    for r in rows:
        ft = ftype(len(out) // (W * BPP + 1))
        out.append(ft)
        for i in range(W * BPP):
            a = r[i - BPP] if i >= BPP else 0
            b = prev[i]
            c = prev[i - BPP] if i >= BPP else 0
            x = r[i]
            if ft == 0: f = x
            elif ft == 1: f = x - a
            elif ft == 2: f = x - b
            elif ft == 3: f = x - (a + b) // 2
            else: f = x - paeth(a, b, c)
            out.append(f & 0xFF)
        prev = r
    return bytes(out)

objs = [b"<< /Type /Catalog /Pages 2 0 R >>", None]
kids = []
for n in range(NPAGES):
    rows = [bytes(random.randrange(256) for _ in range(W * BPP)) for _ in range(H)]
    # page n uses a different PNG filter on every row (cycle shifted by page)
    comp = zlib.compress(png_encode(rows, lambda y, n=n: (y + n) % 5))
    with open("%s/img-%03d.ppm" % (expect_dir, n), "wb") as f:
        f.write(b"P6\n%d %d\n255\n" % (W, H) + b"".join(rows))
    base = len(objs) + 1
    kids.append(base)
    objs.append(("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] /Resources << /XObject << /Im1 %d 0 R >> >> /Contents %d 0 R >>" % (base + 1, base + 2)).encode())
    objs.append(("<< /Type /XObject /Subtype /Image /Width %d /Height %d /ColorSpace /DeviceRGB /BitsPerComponent 8 /Filter /FlateDecode /DecodeParms << /Predictor 15 /Colors 3 /BitsPerComponent 8 /Columns %d >> /Length %d >>\nstream\n" % (W, H, W, len(comp))).encode() + comp + b"\nendstream")
    c = b"q 80 0 0 80 10 10 cm /Im1 Do Q"
    objs.append(("<< /Length %d >>\nstream\n" % len(c)).encode() + c + b"\nendstream")
objs[1] = ("<< /Type /Pages /Kids [%s] /Count %d >>" % (" ".join("%d 0 R" % k for k in kids), NPAGES)).encode()

pdf = bytearray(b"%PDF-1.4\n"); offs = []
for i, o in enumerate(objs):
    offs.append(len(pdf)); pdf += b"%d 0 obj\n" % (i + 1) + o + b"\nendobj\n"
x = len(pdf)
pdf += b"xref\n0 %d\n0000000000 65535 f \n" % (len(objs) + 1)
for o in offs: pdf += b"%010d 00000 n \n" % o
pdf += b"trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (len(objs) + 1, x)
open(out_path, "wb").write(pdf)
PYEOF

N_LISTED="$("$MY_PDF_SEARCH_EXE" -e="$PRED_PDF" --list-images | grep -cE '^ +[0-9]+ +[0-9]+ +image ')"
if [[ "$N_LISTED" != "6" ]]; then
    echo "FAIL: image-only PDF: expected 6 images listed, got $N_LISTED" >&2
    exit 1
fi

check_pixels() {   # $1 = directory with the extracted img-NNN.ppm, $2 = label
    local n
    for n in 0 1 2 3 4 5; do
        local f; f="$(printf '%s/img-%03d.ppm' "$1" "$n")"
        if [[ ! -f "$f" ]] || ! cmp -s "$f" "$(printf '%s/img-%03d.ppm' "$EXPECT_DIR" "$n")"; then
            echo "FAIL: $2: image $n differs from the original pixels" >&2
            exit 1
        fi
    done
}

mkdir -p "$TMP_DIR/out_pred"
"$MY_PDF_SEARCH_EXE" -e="$PRED_PDF" --extract-images --img-format=ppm -o="$TMP_DIR/out_pred/img"
check_pixels "$TMP_DIR/out_pred" "PNG predictors"

if command -v qpdf >/dev/null 2>&1; then
    for BITS in 256 128 40; do
        EXTRA=()
        if [[ "$BITS" != "256" ]]; then EXTRA=(--allow-weak-crypto); fi
        if [[ "$BITS" == "128" ]]; then AES=(--use-aes=y); else AES=(); fi
        # empty user password, so that no prompt is needed
        qpdf "${EXTRA[@]}" --encrypt "" owner1 "$BITS" "${AES[@]}" -- "$PRED_PDF" "$TMP_DIR/enc.pdf"
        rm -rf "$TMP_DIR/out_enc"; mkdir -p "$TMP_DIR/out_enc"
        "$MY_PDF_SEARCH_EXE" -e="$TMP_DIR/enc.pdf" --extract-images --img-format=ppm -o="$TMP_DIR/out_enc/img" < /dev/null > /dev/null
        check_pixels "$TMP_DIR/out_enc" "encrypted PDF ($BITS bit)"
    done
else
    echo "SKIP: qpdf not found, encrypted image extraction not tested"
fi

# Indexed image with the palette as a string inside the image dictionary (it is encrypted too
# in an encrypted PDF): plain and encrypted files must give the same pixels, and not grey ones.
PAL_PDF="$TMP_DIR/palette.pdf"
python3 - "$PAL_PDF" << 'PYEOF'
import sys, zlib
pal = bytes((i * 37 + 11) % 256 for i in range(48))          # 16 RGB entries
rows = b"".join(b"\x00" + bytes(((x * 2 + y) % 16) << 4 | ((x * 2 + 1 + y) % 16) for x in range(4)) for y in range(8))
comp = zlib.compress(rows)
objs = [b"<< /Type /Catalog /Pages 2 0 R >>", b"<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
        b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] /Resources << /XObject << /Im1 4 0 R >> >> /Contents 5 0 R >>",
        b"<< /Type /XObject /Subtype /Image /Width 8 /Height 8 /BitsPerComponent 4 /ColorSpace [/Indexed /DeviceRGB 15 <" + pal.hex().encode() +
        b">] /Filter /FlateDecode /DecodeParms << /Predictor 15 /Colors 1 /BitsPerComponent 4 /Columns 8 >> /Length %d >>\nstream\n" % len(comp) + comp + b"\nendstream"]
c = b"q 50 0 0 50 10 10 cm /Im1 Do Q"
objs.append(b"<< /Length %d >>\nstream\n" % len(c) + c + b"\nendstream")
pdf = bytearray(b"%PDF-1.4\n"); offs = []
for i, o in enumerate(objs):
    offs.append(len(pdf)); pdf += b"%d 0 obj\n" % (i + 1) + o + b"\nendobj\n"
x = len(pdf)
pdf += b"xref\n0 %d\n0000000000 65535 f \n" % (len(objs) + 1)
for o in offs: pdf += b"%010d 00000 n \n" % o
pdf += b"trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (len(objs) + 1, x)
open(sys.argv[1], "wb").write(pdf)
PYEOF
mkdir -p "$TMP_DIR/pal_plain"
"$MY_PDF_SEARCH_EXE" -e="$PAL_PDF" --extract-images --img-format=ppm -o="$TMP_DIR/pal_plain/img" < /dev/null > /dev/null
test -f "$TMP_DIR/pal_plain/img-000.ppm"
# the palette must be applied: an RGB image with more than one grey level per pixel
python3 - "$TMP_DIR/pal_plain/img-000.ppm" << 'PYEOF'
import sys
d = open(sys.argv[1], "rb").read().split(b"\n", 3)[3]
assert any(d[i] != d[i + 1] for i in range(0, len(d) - 2, 3)), "palette not applied"
PYEOF
if command -v qpdf >/dev/null 2>&1; then
    for BITS in 256 128 40; do
        EXTRA=()
        if [[ "$BITS" != "256" ]]; then EXTRA=(--allow-weak-crypto); fi
        if [[ "$BITS" == "128" ]]; then AES=(--use-aes=y); else AES=(); fi
        qpdf "${EXTRA[@]}" --encrypt "" owner1 "$BITS" "${AES[@]}" -- "$PAL_PDF" "$TMP_DIR/pal_enc.pdf"
        rm -rf "$TMP_DIR/pal_enc"; mkdir -p "$TMP_DIR/pal_enc"
        "$MY_PDF_SEARCH_EXE" -e="$TMP_DIR/pal_enc.pdf" --extract-images --img-format=ppm -o="$TMP_DIR/pal_enc/img" < /dev/null > /dev/null
        if ! cmp -s "$TMP_DIR/pal_plain/img-000.ppm" "$TMP_DIR/pal_enc/img-000.ppm"; then
            echo "FAIL: encrypted PDF ($BITS bit): indexed image differs from the unencrypted one" >&2
            exit 1
        fi
    done
fi

echo "PASS: test_extract_images.sh"
