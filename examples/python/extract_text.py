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

import vlcpdftools as mp


MODES = {"--prefix": mp.MATCH_PREFIX, "--suffix": mp.MATCH_SUFFIX, "--contains": mp.MATCH_CONTAINS}


def main(argv):
    use_layout = "--layout" in argv[1:]
    argv = [argv[0]] + [a for a in argv[1:] if a != "--layout"]
    flags = [a for a in argv[1:] if a in MODES]
    argv = [argv[0]] + [a for a in argv[1:] if a not in MODES]
    if len(argv) < 2 or len(argv) > 5 or len(flags) > 1 or (flags and len(argv) < 3):
        print("usage: %s <file.pdf | folder> [words [--prefix | --suffix | --contains] | --info | --show-object=N | --qdf [from_page [to_page]] | --list-images]" % argv[0], file=sys.stderr)
        return 1
    path = argv[1]
    arg2 = argv[2] if len(argv) == 3 else ""
    is_show_obj = arg2.startswith("--show-object=")
    is_qdf = (arg2 == "--qdf")
    is_info = (arg2 == "--info")
    is_list_imgs = (arg2 == "--list-images")
    words = arg2 if (not is_show_obj and not is_qdf and not is_info and not is_list_imgs) else ""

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
    sys.exit(main(sys.argv))
