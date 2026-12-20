#!/usr/bin/env bash
set -euo pipefail

if [ "$#" -lt 2 ]; then
    echo "Uso: $0 <N_commit> <cartella_pdf> [-o=N]"
    exit 1
fi

N_COMMITS="$1"
PDF_DIR="$2"
PAGE_OPT="${3:-}"

if ! [[ "$N_COMMITS" =~ ^[1-9][0-9]*$ ]]; then
    echo "Errore: <N_commit> deve essere un intero positivo."
    exit 1
fi

if [ ! -d "$PDF_DIR" ]; then
    echo "Errore: cartella PDF non trovata: $PDF_DIR"
    exit 1
fi

REPO_ROOT="$(git rev-parse --show-toplevel)"
ABS_PDF_DIR="$(realpath "$PDF_DIR")"
TMP_BASE="$(mktemp -d /tmp/vlc_commits_bench_XXXXXX)"

cleanup() {
    for wt in "$TMP_BASE"/wt_*; do
        [ -d "$wt" ] && git -C "$REPO_ROOT" worktree remove --force "$wt" >/dev/null 2>&1 || true
    done
    rm -rf "$TMP_BASE"
}
trap cleanup EXIT

mapfile -t COMMITS < <(git -C "$REPO_ROOT" log -n "$N_COMMITS" --pretty=format:"%H")

echo "================================================================================"
echo "BENCHMARK ULTIMI ${#COMMITS[@]} COMMIT SU: $ABS_PDF_DIR"
echo "================================================================================"

SUMMARY_LOG="$TMP_BASE/summary.txt"
touch "$SUMMARY_LOG"

# Baseline pdftotext una volta sola (a cache calda dopo primo pass)
mapfile -d '' PDF_FILES < <(find "$ABS_PDF_DIR" -type f -iname "*.pdf" -print0 | sort -z)
TOTAL_FILES=${#PDF_FILES[@]}

PAGE_ARGS_PDF=()
PAGE_ARGS_VLC=()
if [ -n "$PAGE_OPT" ]; then
    MAX_P="${PAGE_OPT#-o=}"
    PAGE_ARGS_PDF=("-f" "1" "-l" "$MAX_P")
    PAGE_ARGS_VLC=("-f=1" "-t=$MAX_P")
fi

# Warm-up cache disco
for f in "${PDF_FILES[@]}"; do
    cat "$f" >/dev/null
done

T0_PDF=$(date +%s%N)
for f in "${PDF_FILES[@]}"; do
    pdftotext "${PAGE_ARGS_PDF[@]}" "$f" - >/dev/null 2>&1 || true
done
T1_PDF=$(date +%s%N)
PDF_SEC=$(awk -v d="$((T1_PDF - T0_PDF))" 'BEGIN { printf "%.3f", d / 1e9 }')

printf "%-10s | %-42s | %10s | %10s | %8s
" "COMMIT" "MESSAGGIO" "TOTALE (s)" "MEDIA (ms)" "SPEEDUP"
echo "------------------------------------------------------------------------------------------------"
printf "%-10s | %-42s | %10s | %10.2f | %8s
" "pdftotext" "Poppler baseline (warm cache)" "$PDF_SEC" "$(awk -v s="$PDF_SEC" -v n="$TOTAL_FILES" 'BEGIN { printf "%.2f", (s*1000)/n }')" "1.00x"

idx=0
for sha in "${COMMITS[@]}"; do
    idx=$((idx + 1))
    short_sha="${sha:0:7}"
    msg="$(git -C "$REPO_ROOT" log -n 1 --pretty=format:"%s" "$sha")"
    wt="$TMP_BASE/wt_$idx"

    git -C "$REPO_ROOT" worktree add --detach "$wt" "$sha" >/dev/null 2>&1
    build_ok=1
    (
        cd "$wt"
        autoreconf -fi >/dev/null 2>&1 &&
        ./configure >/dev/null 2>&1 &&
        make -j"$(nproc)" >/dev/null 2>&1
    ) || build_ok=0

    bin_exe=""
    for candidate in "$wt/examples/c/console/vlcpdftools" "$wt/examples/c/console/.libs/vlcpdftools" "$wt/src/vlcpdftools" "$wt/vlcpdftools"; do
        if [ -x "$candidate" ]; then
            bin_exe="$candidate"
            break
        fi
    done

    if [ "$build_ok" -eq 0 ] || [ -z "$bin_exe" ]; then
        printf "%-10s | %-42.42s | %10s | %10s | %8s\n" "$short_sha" "$msg" "SKIP" "-" "-"
        git -C "$REPO_ROOT" worktree remove --force "$wt" >/dev/null 2>&1 || true
        continue
    fi

    T0=$(date +%s%N)
    for f in "${PDF_FILES[@]}"; do
        "$bin_exe" -e="$f" "${PAGE_ARGS_VLC[@]}" >/dev/null 2>&1 || true
    done
    T1=$(date +%s%N)

    sec=$(awk -v d="$((T1 - T0))" 'BEGIN { printf "%.3f", d / 1e9 }')
    ms=$(awk -v s="$sec" -v n="$TOTAL_FILES" 'BEGIN { printf "%.2f", (s * 1000.0) / n }')
    spd=$(awk -v p="$PDF_SEC" -v v="$sec" 'BEGIN { printf "%.2fx", (v > 0) ? (p / v) : 0 }')

    printf "%-10s | %-42.42s | %10s | %10s | %8s
" "$short_sha" "$msg" "$sec" "$ms" "$spd"
    git -C "$REPO_ROOT" worktree remove --force "$wt" >/dev/null 2>&1 || true
done
echo "================================================================================"
