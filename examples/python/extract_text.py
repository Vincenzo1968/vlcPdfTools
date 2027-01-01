#!/usr/bin/env python3
"""Extracts the text of a PDF, or searches words in a PDF or in a folder.

    python3 extract_text.py file.pdf                 # text of every page
    python3 extract_text.py folder "word1 word2"     # where the words are found
    python3 extract_text.py folder "pre" --prefix    # words of the text that START with 'pre'
                                                     # (also --suffix, --contains)
    python3 extract_text.py file.pdf --show-object=1 # inspect indirect object 1
    python3 extract_text.py file.pdf --qdf           # export entire PDF in QDF mode
"""
import os
import sys
import unicodedata

import vlcpdftools as mp


MODES = {"--prefix": mp.MATCH_PREFIX, "--suffix": mp.MATCH_SUFFIX, "--contains": mp.MATCH_CONTAINS}


def _display_width(text):
    w = 0
    for ch in text:
        if unicodedata.combining(ch):
            continue
        w += 2 if unicodedata.east_asian_width(ch) in ("W", "F") else 1
    return w


def _parse_pos_int(arg, prefix):
    val_str = arg[len(prefix):]
    if not val_str.isdigit() or not 1 <= int(val_str) <= 0x7FFFFFFF:
        return None
    return int(val_str)


def _parse_range(value):
    """'MIN-MAX' with 1 <= MIN <= MAX, or None."""
    parts = value.split("-")
    if len(parts) != 2 or not all(x.isascii() and x.isdigit() for x in parts):
        return None
    low, high = int(parts[0]), int(parts[1])
    return (low, high) if 1 <= low <= high <= 0x7FFFFFFF else None


def main(argv):
    min_count = 0
    min_length = 0
    max_count = 0
    max_length = 0
    word_order = mp.WORD_ORDER_FREQ
    filtered_args = []
    for a in argv[1:]:
        if a.startswith(("-c", "--min-count=")):
            pfx = "--min-count=" if a.startswith("--min-count=") else ("-c=" if a.startswith("-c=") else "-c")
            v = _parse_pos_int(a, pfx)
            if v is None:
                opt = pfx.rstrip("=")
                req = "'=N'" if opt.startswith("--") else "N or '=N'"
                print("Error: option '%s' requires %s (positive integer >= 1)" % (opt, req), file=sys.stderr)
                return 1
            if max_count:
                print("Error: '-c (--min-count)' and '--min-max-count' cannot be used together", file=sys.stderr)
                return 1
            min_count = v
        elif a.startswith(("-l", "--min-length=")):
            pfx = "--min-length=" if a.startswith("--min-length=") else ("-l=" if a.startswith("-l=") else "-l")
            v = _parse_pos_int(a, pfx)
            if v is None:
                opt = pfx.rstrip("=")
                req = "'=N'" if opt.startswith("--") else "N or '=N'"
                print("Error: option '%s' requires %s (positive integer >= 1)" % (opt, req), file=sys.stderr)
                return 1
            if max_length:
                print("Error: '-l (--min-length)' and '--min-max-length' cannot be used together", file=sys.stderr)
                return 1
            min_length = v
        elif a.startswith("--min-max-count="):
            r = _parse_range(a.split("=", 1)[1])
            if r is None:
                print("Error: option '--min-max-count' requires '=MIN-MAX' (1 <= MIN <= MAX)", file=sys.stderr)
                return 1
            if min_count and not max_count:
                print("Error: '-c (--min-count)' and '--min-max-count' cannot be used together", file=sys.stderr)
                return 1
            min_count, max_count = r
        elif a.startswith("--min-max-length="):
            r = _parse_range(a.split("=", 1)[1])
            if r is None:
                print("Error: option '--min-max-length' requires '=MIN-MAX' (1 <= MIN <= MAX)", file=sys.stderr)
                return 1
            if min_length and not max_length:
                print("Error: '-l (--min-length)' and '--min-max-length' cannot be used together", file=sys.stderr)
                return 1
            min_length, max_length = r
        elif a == "--word-order=freq":
            word_order = mp.WORD_ORDER_FREQ
        elif a == "--word-order=alpha":
            word_order = mp.WORD_ORDER_ALPHA
        else:
            filtered_args.append(a)
    argv = [argv[0]] + filtered_args

    use_layout = "--layout" in argv[1:]
    argv = [argv[0]] + [a for a in argv[1:] if a != "--layout"]
    flags = [a for a in argv[1:] if a in MODES]
    argv = [argv[0]] + [a for a in argv[1:] if a not in MODES]
    if len(argv) < 2 or len(argv) > 5 or len(flags) > 1 or (flags and len(argv) < 3):
        print("usage: %s <file.pdf | folder> [words [--prefix | --suffix | --contains] | --info | --show-object=N | --qdf [from_page [to_page]] | --list-images | --extractwordsfrom [-c=N | --min-max-count=MIN-MAX] [-l=N | --min-max-length=MIN-MAX] [--word-order=freq|alpha]]" % argv[0], file=sys.stderr)
        return 1
    path = argv[1]
    arg2 = argv[2] if len(argv) >= 3 else ""
    is_show_obj = arg2.startswith("--show-object=")
    is_qdf = (arg2 == "--qdf")
    is_info = (arg2 == "--info")
    is_list_imgs = (arg2 == "--list-images")
    is_extract_words = (arg2 == "--extractwordsfrom")
    words = arg2 if (not is_show_obj and not is_qdf and not is_info and not is_list_imgs and not is_extract_words) else ""

    if (min_count > 0 or min_length > 0) and not is_extract_words:
        print("Error: word count and length filters can only be used together with '--extractwordsfrom'", file=sys.stderr)
        return 1

    with mp.Context() as ctx:
        print("libvlcpdftools", mp.version(), file=sys.stderr)
        ctx.on_message(lambda lvl, f, m: print("[%s] %s%s" % (("INFO", "WARNING", "ERROR")[lvl], f + ": " if f else "", m), file=sys.stderr))
        if is_info:
            sys.stdout.write(ctx.get_pdf_info(path))
            return 0
        if is_show_obj:
            obj_num = int(arg2.split("=", 1)[1])
            data = ctx.get_object(path, obj_num, decode_stream=True)
            sys.stdout.buffer.write(data)
            return 0
        if is_qdf:
            data = ctx.export_qdf(path, decode_streams=True, from_page=int(argv[3]) if len(argv) >= 4 else 0, to_page=int(argv[4]) if len(argv) >= 5 else 0)
            sys.stdout.buffer.write(data)
            return 0
        if is_list_imgs:
            ctx.extract_images(path, fmt=mp.IMG_FMT_LIST, on_image=lambda f, info, _: print(
                "page=%d idx=%d %dx%d color=%s enc=%s obj=%d" % (info.page_number, info.image_index, info.width, info.height, info.color_space, info.encoding, info.obj_num)))
            return 0
        if is_extract_words:
            items = ctx.extract_words(path, order=word_order)
            rows = []
            max_word_w = 15
            max_count_w = 6
            for w, cnt in items:
                if min_count > 0 and cnt < min_count:
                    continue
                if max_count > 0 and cnt > max_count:
                    continue
                if min_length > 0 and len(w) < min_length:
                    continue
                if max_length > 0 and len(w) > max_length:
                    continue
                dw = _display_width(w)
                if dw > max_word_w:
                    max_word_w = dw
                if len(str(cnt)) > max_count_w:
                    max_count_w = len(str(cnt))
                rows.append((w, cnt, dw))
            table_w = max_word_w + 3 + max_count_w + 2
            banner_w = max(table_w, 22 + len(path))
            print("=" * banner_w)
            print("EXTRACTED WORDS FROM: %s" % path)
            print("=" * banner_w)
            print("%s | %s |" % ("WORD".ljust(max_word_w), "COUNT".rjust(max_count_w)))
            print("-" * table_w)
            for w, cnt, dw in rows:
                print("%s%s | %s |" % (w, " " * (max_word_w - dw), str(cnt).rjust(max_count_w)))
            print("=" * table_w)
            return 0
        if use_layout:
            ctx.set_layout(True)
        ctx.on_file_start(lambda f: print("==", f))
        if words:
            ctx.set_search_words(words)
            if flags:
                ctx.set_match_mode(MODES[flags[0]])
            ctx.on_word_found(lambda f, page, w: print("\u200E  '%s' found on page %d (%d %s)" % (w, page, n := ctx.last_match_count(), "occurrence" if n == 1 else "occurrences")))
        else:
            ctx.on_page_text(lambda f, page, text: print("--- page %d ---\n%s" % (page, text)))

        st = ctx.process_directory(path) if os.path.isdir(path) else ctx.process_file(path)
        done, errs, warns = ctx.stats()
        print("%d file(s), %d with errors, %d with warnings" % (done, errs, warns), file=sys.stderr)
        if st not in (mp.VLCPDF_OK, mp.VLCPDF_ERR_ENCRYPTED):
            print("%s: %s" % (mp.status_string(st), ctx.last_error()), file=sys.stderr)
            return 2 if st == mp.VLCPDF_ERR_FILE_ERRORS else 1
    return 0


if __name__ == "__main__":
    # stdout in UTF-8 whatever the console
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    try:
        sys.exit(main(sys.argv))
    except BrokenPipeError:
        sys.stderr.close()
        sys.exit(0)
