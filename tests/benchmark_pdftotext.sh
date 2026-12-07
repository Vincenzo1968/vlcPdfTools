#!/usr/bin/env python3
import os
import shutil
import statistics
import subprocess
import sys
import time

def run_measured(cmd):
    """Esegue cmd e restituisce (returncode, elapsed_seconds, peak_rss_mb)."""
    t0 = time.perf_counter()
    proc = subprocess.Popen(
        cmd,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL
    )
    _, status, rusage = os.wait4(proc.pid, 0)
    dt = time.perf_counter() - t0
    rc = os.waitstatus_to_exitcode(status)
    # Su Linux ru_maxrss e' espresso in KiB -> convertiamo in MiB
    peak_mb = rusage.ru_maxrss / 1024.0
    return rc, dt, peak_mb

def main():
    run_mt = "--mt" in sys.argv[1:]
    args = [a for a in sys.argv[1:] if a != "--mt"]
    if len(args) != 1 or not os.path.isdir(args[0]):
        print(f"Uso: {sys.argv[0]} /percorso/cartella/pdf [--mt]")
        sys.exit(1)

    pdf_dir = args[0]
    vlc_exe = "/usr/local/bin/vlcpdftools"
    nph = 3 if run_mt else 2

    if not os.path.isfile(vlc_exe) or not os.access(vlc_exe, os.X_OK):
        print(f"ERRORE: eseguibile non trovato o non eseguibile: {vlc_exe}")
        sys.exit(1)

    if shutil.which("pdftotext") is None:
        print("ERRORE: pdftotext (poppler-utils) non trovato.")
        sys.exit(1)

    pdf_files = []
    for root, _, files in os.walk(pdf_dir):
        for fn in sorted(files):
            if fn.lower().endswith(".pdf"):
                pdf_files.append(os.path.join(root, fn))

    total = len(pdf_files)
    print(f"File PDF trovati: {total} | CPU: {os.cpu_count() or 1}")
    if total == 0:
        sys.exit(0)

    # --- [1/n] vlcpdftools (file per file) ---
    print(f"\n=== [1/{nph}] vlcpdftools (estrazione testo file per file) ===")
    vlc_times = []
    vlc_rss = []
    vlc_ok = 0
    vlc_err = 0
    t_start = time.perf_counter()
    for idx, path in enumerate(pdf_files, 1):
        rel = os.path.relpath(path, pdf_dir)
        print(f"\r[{idx}/{total}] vlcpdftools -> {rel[:65]:<65}", end="", flush=True)
        rc, dt, peak_mb = run_measured([vlc_exe, f"--extracttextfrom={path}"])
        vlc_times.append(dt)
        vlc_rss.append(peak_mb)
        if rc == 0:
            vlc_ok += 1
        else:
            vlc_err += 1
    tot_vlc = time.perf_counter() - t_start
    print()

    # --- [2/n] pdftotext (file per file) ---
    print(f"\n=== [2/{nph}] pdftotext (estrazione testo file per file) ===")
    pop_times = []
    pop_rss = []
    pop_ok = 0
    pop_err = 0
    t_start = time.perf_counter()
    for idx, path in enumerate(pdf_files, 1):
        rel = os.path.relpath(path, pdf_dir)
        print(f"\r[{idx}/{total}] pdftotext   -> {rel[:65]:<65}", end="", flush=True)
        rc, dt, peak_mb = run_measured(["pdftotext", "-q", path, "-"])
        pop_times.append(dt)
        pop_rss.append(peak_mb)
        if rc == 0:
            pop_ok += 1
        else:
            pop_err += 1
    tot_pop = time.perf_counter() - t_start
    print()

    # --- [3/n] vlcpdftools: ricerca multithread intera cartella (-p= / -w=), solo con --mt ---
    if run_mt:
        print(f"\n=== [3/{nph}] vlcpdftools (ricerca multithread intera cartella: -p= -w=) ===")
        rc, tot_vlc_mt, mt_peak_mb = run_measured([vlc_exe, f"-p={pdf_dir}", "-w=the"])
        print(f"Completato in {tot_vlc_mt:.3f}s (picco RSS: {mt_peak_mb:.2f} MiB, exit {rc})")

    if os.path.exists("AAA_vlcpdftools_parsing_errors.txt"):
        os.remove("AAA_vlcpdftools_parsing_errors.txt")

    # --- Calcoli statistiche ---
    avg_vlc = (tot_vlc / total) * 1000.0
    avg_pop = (tot_pop / total) * 1000.0
    speedup_seq = tot_pop / tot_vlc if tot_vlc > 0 else 0.0
    if run_mt:
        avg_mt = (tot_vlc_mt / total) * 1000.0
        speedup_mt = tot_pop / tot_vlc_mt if tot_vlc_mt > 0 else 0.0

    vlc_max_rss = max(vlc_rss)
    vlc_avg_rss = statistics.mean(vlc_rss)
    vlc_med_rss = statistics.median(vlc_rss)

    pop_max_rss = max(pop_rss)
    pop_avg_rss = statistics.mean(pop_rss)
    pop_med_rss = statistics.median(pop_rss)

    # --- Tabella 1: Tempi di esecuzione ---
    print("\n" + "=" * 80)
    print("CONFRONTO TEMPI DI ESECUZIONE")
    print("=" * 80)
    print(f"{'MODALITÀ / STRUMENTO':<36} | {'OK/ERR':<9} | {'TOTALE (s)':>10} | {'MEDIA (ms)':>10}")
    print("-" * 80)
    print(f"{'vlcpdftools (1 processo/file)':<36} | {f'{vlc_ok}/{vlc_err}':<9} | {tot_vlc:>10.3f} | {avg_vlc:>10.2f}")
    print(f"{'pdftotext   (1 processo/file)':<36} | {f'{pop_ok}/{pop_err}':<9} | {tot_pop:>10.3f} | {avg_pop:>10.2f}")
    if run_mt:
        print(f"{'vlcpdftools (cartella multithread)':<36} | {f'{total}/-':<9} | {tot_vlc_mt:>10.3f} | {avg_mt:>10.2f}")
    print("=" * 80)
    print(f"Speedup vlcpdftools vs pdftotext (file per file):     {speedup_seq:.2f}x")
    if run_mt:
        print(f"Speedup vlcpdftools multithread vs pdftotext seq:     {speedup_mt:.2f}x")

    # --- Tabella 2: Picchi di memoria RAM (RSS) ---
    print("\n" + "=" * 80)
    print("CONFRONTO PICCHI DI MEMORIA RAM (Peak RSS in MiB)")
    print("=" * 80)
    print(f"{'MODALITÀ / STRUMENTO':<36} | {'PICCO MAX':>10} | {'MEDIA':>10} | {'MEDIANA':>10}")
    print("-" * 80)
    print(f"{'vlcpdftools (1 processo/file)':<36} | {vlc_max_rss:>8.2f} M | {vlc_avg_rss:>8.2f} M | {vlc_med_rss:>8.2f} M")
    print(f"{'pdftotext   (1 processo/file)':<36} | {pop_max_rss:>8.2f} M | {pop_avg_rss:>8.2f} M | {pop_med_rss:>8.2f} M")
    if run_mt:
        print(f"{'vlcpdftools (cartella multithread)':<36} | {mt_peak_mb:>8.2f} M | {'-':>10} | {'-':>10}")
    print("=" * 80)

if __name__ == "__main__":
    main()
