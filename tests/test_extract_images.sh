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

echo "PASS: test_extract_images.sh"
