#!/usr/bin/env bash
set -u

# ==============================================================================
# Benchmark: vlcpdftools vs pdftotext (Poppler)
# Uso: ./benchmark_pdftotext.sh <cartella_pdf> [-o=N] [--first-pdftotext] [--verbose]
# ==============================================================================

PDF_DIR=""
MAX_PAGES=""
FIRST_PDFTOTEXT=0
VERBOSE=0

# Parsing degli argomenti da riga di comando
for arg in "$@"; do
    case "$arg" in
        --first-pdftotext)
            FIRST_PDFTOTEXT=1
            ;;
        --verbose)
            VERBOSE=1
            ;;
        -o=*)
            MAX_PAGES="${arg#*=}"
            if ! [[ "$MAX_PAGES" =~ ^[1-9][0-9]*$ ]]; then
                echo "Errore: il parametro -o deve essere un numero intero positivo (es. -o=10)."
                exit 1
            fi
            ;;
        *)
            if [ -z "$PDF_DIR" ]; then
                PDF_DIR="$arg"
            else
                echo "Errore: parametro non riconosciuto '$arg'."
                echo "Uso: $0 <cartella_pdf> [-o=N] [--first-pdftotext] [--verbose]"
                exit 1
            fi
            ;;
    esac
done

if [ -z "$PDF_DIR" ] || [ ! -d "$PDF_DIR" ]; then
    echo "Uso: $0 <cartella_pdf> [-o=N] [--first-pdftotext] [--verbose]"
    exit 1
fi

# Individuazione eseguibile vlcpdftools
if command -v vlcpdftools >/dev/null 2>&1; then
    VLC_BIN="vlcpdftools"
elif [ -x "./build/vlcpdftools" ]; then
    VLC_BIN="./build/vlcpdftools"
elif [ -x "./vlcpdftools" ]; then
    VLC_BIN="./vlcpdftools"
else
    echo "Errore: eseguibile 'vlcpdftools' non trovato."
    exit 1
fi

# Individuazione automatica della versione più recente di pdftotext nel PATH
PDFTOTEXT_BIN=""
PDFTOTEXT_VER=""
while IFS= read -r dir; do
    [ -d "$dir" ] || continue
    for cand in "$dir"/pdftotext*; do
        [ -f "$cand" ] && [ -x "$cand" ] || continue
        ver=$("$cand" -v 2>&1 | awk '/pdftotext version/ {print $3; exit}')
        [ -z "$ver" ] && continue
        if [ -z "$PDFTOTEXT_VER" ] || [ "$(printf '%s\n%s\n' "$PDFTOTEXT_VER" "$ver" | sort -V | tail -n1)" = "$ver" ]; then
            if [ "$ver" != "$PDFTOTEXT_VER" ] || [ "$(basename "$cand")" = "pdftotext" ]; then
                PDFTOTEXT_VER="$ver"
                PDFTOTEXT_BIN="$cand"
            fi
        fi
    done
done < <(printf '%s\n' "$PATH" | tr ':' '\n')

if [ -z "$PDFTOTEXT_BIN" ]; then
    echo "Errore: 'pdftotext' non trovato. Installa poppler-utils."
    exit 1
fi

if [ ! -x "/usr/bin/time" ]; then
    echo "Errore: '/usr/bin/time' non trovato. Installa il pacchetto 'time'."
    exit 1
fi

# Risoluzione percorso assoluto della cartella di test
ABS_PDF_DIR="$(realpath "$PDF_DIR")"

# Raccolta file PDF
mapfile -d '' PDF_FILES < <(find "$ABS_PDF_DIR" -type f -iname "*.pdf" -print0 | sort -z)
TOTAL_FILES=${#PDF_FILES[@]}

if [ "$TOTAL_FILES" -eq 0 ]; then
    echo "Nessun file PDF trovato in: $ABS_PDF_DIR"
    exit 1
fi

CPU_COUNT=$(nproc 2>/dev/null || echo 1)
if [ -n "$MAX_PAGES" ]; then
    echo "File PDF trovati: $TOTAL_FILES | CPU: $CPU_COUNT | Limite pagine: prime $MAX_PAGES | pdftotext: v$PDFTOTEXT_VER ($PDFTOTEXT_BIN)"
else
    echo "File PDF trovati: $TOTAL_FILES | CPU: $CPU_COUNT | Limite pagine: tutte | pdftotext: v$PDFTOTEXT_VER ($PDFTOTEXT_BIN)"
fi

# Directory temporanea per log e output
TMP_DIR=$(mktemp -d /tmp/vlc_bench_XXXXXX)
trap 'rm -rf "$TMP_DIR"' EXIT
trap 'echo -e "\nBenchmark interrotto dall\x27utente."; exit 130' INT TERM

VLC_TIMES_LOG="$TMP_DIR/vlc_times.log"
VLC_ERRORS_LOG="$TMP_DIR/vlc_errors.log"
VLC_SIZES_LOG="$TMP_DIR/vlc_sizes.log"
VLC_RSS_LOG="$TMP_DIR/vlc_rss.log"
PDF_RSS_LOG="$TMP_DIR/pdf_rss.log"

touch "$VLC_TIMES_LOG" "$VLC_ERRORS_LOG" "$VLC_SIZES_LOG" "$VLC_RSS_LOG" "$PDF_RSS_LOG"

# Preparazione opzioni limite pagine
VLC_PAGE_ARGS=()
PDF_PAGE_ARGS=()
if [ -n "$MAX_PAGES" ]; then
    VLC_PAGE_ARGS=("-f=1" "-t=$MAX_PAGES")
    PDF_PAGE_ARGS=("-f" "1" "-l" "$MAX_PAGES")
fi

svuota_cache() {
    echo "Sto svuotando la cache dei file per $1"
    sync
    if [ -w /proc/sys/vm/drop_caches ]; then
        echo 3 > /proc/sys/vm/drop_caches
    else
        sudo sh -c "sync; echo 3 > /proc/sys/vm/drop_caches" 2>/dev/null || echo "Attenzione: permessi insuf. per svuotare la cache."
    fi
}

# ==============================================================================
run_vlcpdftools() {
local step_lbl="$1"
# ==============================================================================
echo ""
echo "=== [$step_lbl] vlcpdftools (estrazione testo file per file) ==="
svuota_cache "vlcpdftools"

VLC_OK=0
VLC_ERR=0
VLC_TOTAL_NS=0
IDX=0

for file in "${PDF_FILES[@]}"; do
    IDX=$((IDX + 1))
    REL_PATH="${file#$ABS_PDF_DIR/}"
    printf "\r[%d/%d] vlcpdftools -> %-60.60s" "$IDX" "$TOTAL_FILES" "$REL_PATH"


    TIME_OUT="$TMP_DIR/time_vlc.txt"
    START_NS=$(date +%s%N)
    /usr/bin/time -v -o "$TIME_OUT" "$VLC_BIN" -e="$file" "${VLC_PAGE_ARGS[@]}" </dev/null >/dev/null 2>&1
    EXIT_CODE=$?
    END_NS=$(date +%s%N)

    ELAPSED_NS=$((END_NS - START_NS))
    VLC_TOTAL_NS=$((VLC_TOTAL_NS + ELAPSED_NS))

    # Estrazione Maximum resident set size (in KB)
    RSS_KB=$(awk -F': ' '/Maximum resident set size/ {print $2}' "$TIME_OUT")
    [ -z "$RSS_KB" ] && RSS_KB=0
    echo "$RSS_KB" >> "$VLC_RSS_LOG"

    if [ "$EXIT_CODE" -eq 0 ]; then
        VLC_OK=$((VLC_OK + 1))
        printf "%s\t%s\n" "$ELAPSED_NS" "$file" >> "$VLC_TIMES_LOG"
    else
        VLC_ERR=$((VLC_ERR + 1))
        printf "%s (exit code: %d)\n" "$file" "$EXIT_CODE" >> "$VLC_ERRORS_LOG"
    fi
done
echo ""

# ==============================================================================
}

run_pdftotext() {
local step_lbl="$1"
# ==============================================================================
echo ""
echo "=== [$step_lbl] pdftotext (estrazione testo file per file) ==="
svuota_cache "pdftotext"

PDF_OK=0
PDF_ERR=0
PDF_TOTAL_NS=0
IDX=0

for file in "${PDF_FILES[@]}"; do
    IDX=$((IDX + 1))
    REL_PATH="${file#$ABS_PDF_DIR/}"
    printf "\r[%d/%d] pdftotext   -> %-60.60s" "$IDX" "$TOTAL_FILES" "$REL_PATH"

    TIME_OUT="$TMP_DIR/time_pdf.txt"
    START_NS=$(date +%s%N)
    /usr/bin/time -v -o "$TIME_OUT" "$PDFTOTEXT_BIN" "${PDF_PAGE_ARGS[@]}" "$file" - </dev/null >/dev/null 2>&1
    EXIT_CODE=$?
    END_NS=$(date +%s%N)

    ELAPSED_NS=$((END_NS - START_NS))
    PDF_TOTAL_NS=$((PDF_TOTAL_NS + ELAPSED_NS))

    RSS_KB=$(awk -F': ' '/Maximum resident set size/ {print $2}' "$TIME_OUT")
    [ -z "$RSS_KB" ] && RSS_KB=0
    echo "$RSS_KB" >> "$PDF_RSS_LOG"

    if [ "$EXIT_CODE" -eq 0 ]; then
        PDF_OK=$((PDF_OK + 1))
    else
        PDF_ERR=$((PDF_ERR + 1))
    fi
done
echo ""

# ==============================================================================
}

for f in "${PDF_FILES[@]}"; do
    printf "%s\t%s\n" "$(stat -c%s "$f" 2>/dev/null || echo 0)" "$f" >> "$VLC_SIZES_LOG"
done

if [ "$FIRST_PDFTOTEXT" -eq 1 ]; then
    run_pdftotext "1/2"
    run_vlcpdftools "2/2"
else
    run_vlcpdftools "1/2"
    run_pdftotext "2/2"
fi

# Calcolo statistiche e stampa tabelle
# ==============================================================================
calc_rss_stats() {
    local log_file="$1"
    sort -n "$log_file" | awk '
    {
        vals[NR] = $1 / 1024.0
        sum += vals[NR]
        if (vals[NR] > max) max = vals[NR]
    }
    END {
        if (NR == 0) {
            printf "0.00|0.00|0.00"
            exit
        }
        mean = sum / NR
        if (NR % 2 == 1) {
            median = vals[(NR + 1) / 2]
        } else {
            median = (vals[NR / 2] + vals[NR / 2 + 1]) / 2.0
        }
        printf "%.2f|%.2f|%.2f", max, mean, median
    }'
}

VLC_RSS_STATS=$(calc_rss_stats "$VLC_RSS_LOG")
PDF_RSS_STATS=$(calc_rss_stats "$PDF_RSS_LOG")

IFS='|' read -r VLC_MAX_M VLC_MEAN_M VLC_MED_M <<< "$VLC_RSS_STATS"
IFS='|' read -r PDF_MAX_M PDF_MEAN_M PDF_MED_M <<< "$PDF_RSS_STATS"

awk -v vlc_ns="$VLC_TOTAL_NS" -v pdf_ns="$PDF_TOTAL_NS" -v total="$TOTAL_FILES" \
    -v vlc_ok="$VLC_OK" -v vlc_err="$VLC_ERR" -v pdf_ok="$PDF_OK" -v pdf_err="$PDF_ERR" \
    -v vlc_max="$VLC_MAX_M" -v vlc_mean="$VLC_MEAN_M" -v vlc_med="$VLC_MED_M" \
    -v pdf_max="$PDF_MAX_M" -v pdf_mean="$PDF_MEAN_M" -v pdf_med="$PDF_MED_M" '
BEGIN {
    vlc_s = vlc_ns / 1e9
    pdf_s = pdf_ns / 1e9
    vlc_ms = (vlc_ns / 1e6) / total
    pdf_ms = (pdf_ns / 1e6) / total
    speedup = (vlc_ns > 0) ? (pdf_ns / vlc_ns) : 0

    printf "\n================================================================================\n"
    printf "CONFRONTO TEMPI DI ESECUZIONE\n"
    printf "================================================================================\n"
    printf "%-36s | %-9s | %10s | %10s\n", "MODALITÀ / STRUMENTO", "OK/ERR", "TOTALE (s)", "MEDIA (ms)"
    printf "--------------------------------------------------------------------------------\n"
    printf "%-36s | %d/%-6d | %10.3f | %10.2f\n", "vlcpdftools (1 processo/file)", vlc_ok, vlc_err, vlc_s, vlc_ms
    printf "%-36s | %d/%-6d | %10.3f | %10.2f\n", "pdftotext   (1 processo/file)", pdf_ok, pdf_err, pdf_s, pdf_ms
    printf "================================================================================\n"
    printf "Speedup vlcpdftools vs pdftotext (file per file): %8.2fx\n", speedup

    printf "\n================================================================================\n"
    printf "CONFRONTO PICCHI DI MEMORIA RAM (Peak RSS in MiB)\n"
    printf "================================================================================\n"
    printf "%-36s | %10s | %10s | %10s\n", "MODALITÀ / STRUMENTO", "PICCO MAX", "MEDIA", "MEDIANA"
    printf "--------------------------------------------------------------------------------\n"
    printf "%-36s | %8.2f M | %8.2f M | %8.2f M\n", "vlcpdftools (1 processo/file)", vlc_max, vlc_mean, vlc_med
    printf "%-36s | %8.2f M | %8.2f M | %8.2f M\n", "pdftotext   (1 processo/file)", pdf_max, pdf_mean, pdf_med
    printf "================================================================================\n"
}'

# ==============================================================================
# Report diagnostico vlcpdftools
# ==============================================================================
echo ""
stampa_hardware() {
    local cpu_model ram_tot dev_part dev_base disk_model disk_type
    cpu_model=$(awk -F": " "/model name/ {print \$2; exit}" /proc/cpuinfo 2>/dev/null)
    [ -z "$cpu_model" ] && cpu_model="Sconosciuto"
    ram_tot=$(free -h 2>/dev/null | awk "/^Mem:/ {print \$2}")
    [ -z "$ram_tot" ] && ram_tot="Sconosciuta"
    dev_part=$(df -P "$ABS_PDF_DIR" 2>/dev/null | awk "NR==2 {print \$1}")
    dev_base=$(lsblk -no PKNAME "$dev_part" 2>/dev/null | head -n1)
    [ -z "$dev_base" ] && dev_base=$(basename "$dev_part" | sed -E "s/p?[0-9]+$//")
    if [ -n "$dev_base" ] && [ -b "/dev/$dev_base" ]; then
        disk_model=$(lsblk -no MODEL "/dev/$dev_base" 2>/dev/null | xargs)
        if [ "$(cat "/sys/block/$dev_base/queue/rotational" 2>/dev/null)" = "0" ]; then
            disk_type="SSD"
        else
            disk_type="HDD"
        fi
    fi
    printf "Processore   : %s (%s core)\n" "$cpu_model" "$CPU_COUNT"
    printf "Memoria RAM  : %s\n" "$ram_tot"
    printf "Disco fisso  : %s [%s] (%s)\n" "${disk_model:-Sconosciuto}" "${disk_type:-N/D}" "$dev_part"
}

# Per-file details (slowest files, largest files, errors), printed only with --verbose
print_details() {
    echo "================================================================================"
    echo "1. TOP 5 FILE PIÙ LENTI (vlcpdftools)"
    echo "================================================================================"
    if [ -s "$VLC_TIMES_LOG" ]; then
        sort -rn -k1,1 "$VLC_TIMES_LOG" | head -n 5 | awk -F'\t' '{
            printf "%8.2f ms | %s\n", $1 / 1e6, $2
        }'
    else
        echo "Nessun file elaborato con successo."
    fi

    echo ""
    echo "================================================================================"
    echo "2. TOP 5 FILE PIÙ GRANDI (ordine decrescente di dimensione)"
    echo "================================================================================"
    if [ -s "$VLC_SIZES_LOG" ]; then
        sort -rn -k1,1 "$VLC_SIZES_LOG" | head -n 5 | awk -F'\t' '{
            printf "%8.2f MiB | %s\n", $1 / (1024.0 * 1024.0), $2
        }'
    else
        echo "Nessun file analizzato."
    fi

    echo ""
    echo "================================================================================"
    echo "3. FILE CON ERRORI IN VLCPDFTOOLS ($VLC_ERR)"
    echo "================================================================================"
    if [ -s "$VLC_ERRORS_LOG" ]; then
        cat "$VLC_ERRORS_LOG"
    else
        echo "Nessun errore riscontrato."
    fi
    echo "================================================================================"
    echo ""
}

HW_TITLE="SPECIFICHE HARDWARE DI TEST"
if [ "$VERBOSE" -eq 1 ]; then
    print_details
    HW_TITLE="4. $HW_TITLE"
fi

echo "================================================================================"
echo "$HW_TITLE"
echo "================================================================================"
stampa_hardware
echo "================================================================================"
