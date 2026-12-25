"""vlcpdftools.py -- Python binding (ctypes) for libvlcpdftools. No dependencies, Python >= 3.8.

    import vlcpdftools
    with vlcpdftools.Context() as ctx:
        ctx.on_page_text(lambda f, page, text: print(page, text))   # return False to stop
        ctx.process_file("document.pdf")

All strings are UTF-8 (ctypes bytes <-> str conversions are done here). An exception raised in a
callback stops the processing and is re-raised by process_file()/process_directory().
The library is searched in the usual places; set the VLCPDFTOOLS_LIB environment variable to a
full path to use a specific file.
"""
import ctypes
import ctypes.util
import os
import sys

VLCPDF_OK = 0
VLCPDF_ERR_INVALID_ARGUMENT = 1
VLCPDF_ERR_OUT_OF_MEMORY = 2
VLCPDF_ERR_FILE_OPEN = 3
VLCPDF_ERR_NOT_A_PDF = 4
VLCPDF_ERR_CORRUPTED = 5
VLCPDF_ERR_ENCRYPTED = 6
VLCPDF_ERR_UNSUPPORTED = 7
VLCPDF_ERR_CANCELLED = 8
VLCPDF_ERR_FILE_ERRORS = 9
VLCPDF_ERR_INTERNAL = 99

MSG_INFO, MSG_WARNING, MSG_ERROR = 0, 1, 2

OPT_SORT_GLYPHS = 1
OPT_SHOW_ERRORS = 2
OPT_SHOW_WARNINGS = 3
OPT_MATCH_MODE = 4
OPT_LAYOUT = 5
OPT_DEHYPHENATE = 6
OPT_SENTENCE_EXACT_SPACES = 7

DEHYPHENATE_NONE, DEHYPHENATE_SOFT, DEHYPHENATE_ALL = 0, 1, 2

# How the words to search are compared with the words of the text (OPT_MATCH_MODE).
MATCH_WORD, MATCH_PREFIX, MATCH_SUFFIX, MATCH_CONTAINS = 0, 1, 2, 3

IMG_TYPE_IMAGE, IMG_TYPE_MASK, IMG_TYPE_SMASK = 0, 1, 2
IMG_FMT_LIST, IMG_FMT_ALL, IMG_FMT_PNG, IMG_FMT_JPEG, IMG_FMT_PPM = 0, 1, 2, 3, 4
WORD_ORDER_FREQ, WORD_ORDER_ALPHA = 0, 1


class _RawImageInfo(ctypes.Structure):
    _fields_ = [
        ("page_number", ctypes.c_int32),
        ("image_index", ctypes.c_int32),
        ("obj_num", ctypes.c_int32),
        ("obj_gen", ctypes.c_int32),
        ("is_inline", ctypes.c_int32),
        ("image_type", ctypes.c_int32),
        ("width", ctypes.c_int32),
        ("height", ctypes.c_int32),
        ("components", ctypes.c_int32),
        ("bits_per_component", ctypes.c_int32),
        ("interpolated", ctypes.c_int32),
        ("x_ppi", ctypes.c_double),
        ("y_ppi", ctypes.c_double),
        ("encoded_size", ctypes.c_size_t),
        ("color_space", ctypes.c_char_p),
        ("encoding", ctypes.c_char_p),
        ("suggested_ext", ctypes.c_char_p),
    ]


class ImageInfo:
    def __init__(self, raw):
        self.page_number = raw.page_number
        self.image_index = raw.image_index
        self.obj_num = raw.obj_num
        self.obj_gen = raw.obj_gen
        self.is_inline = bool(raw.is_inline)
        self.image_type = raw.image_type
        self.width = raw.width
        self.height = raw.height
        self.components = raw.components
        self.bits_per_component = raw.bits_per_component
        self.interpolated = bool(raw.interpolated)
        self.x_ppi = raw.x_ppi
        self.y_ppi = raw.y_ppi
        self.encoded_size = raw.encoded_size
        self.color_space = _s(raw.color_space)
        self.encoding = _s(raw.encoding)
        self.suggested_ext = _s(raw.suggested_ext)


class VlcpdfError(Exception):
    def __init__(self, status, message):
        super().__init__(message)
        self.status = status


def _load():
    env = os.environ.get("VLCPDFTOOLS_LIB")
    if env:
        return ctypes.CDLL(env)
    names = []
    found = ctypes.util.find_library("vlcpdftools")
    if found:
        names.append(found)
    if sys.platform.startswith("win"):
        names += ["vlcpdftools.dll", "libvlcpdftools-0.dll"]
    elif sys.platform == "darwin":
        names += ["libvlcpdftools.0.dylib", "libvlcpdftools.dylib"]
    else:
        names += ["libvlcpdftools.so.0", "libvlcpdftools.so"]
    last = None
    for n in names:
        try:
            return ctypes.CDLL(n)
        except OSError as e:
            last = e
    raise OSError("libvlcpdftools not found (set VLCPDFTOOLS_LIB): %s" % last)


_lib = _load()

# CFUNCTYPE = cdecl, as VLCPDF_CALL.
_FileStartCb = ctypes.CFUNCTYPE(None, ctypes.c_void_p, ctypes.c_char_p)
_PageStartCb = ctypes.CFUNCTYPE(None, ctypes.c_void_p, ctypes.c_char_p, ctypes.c_int32)
_PageTextCb = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_void_p, ctypes.c_char_p, ctypes.c_int32,
                               ctypes.c_void_p, ctypes.c_size_t)
_WordFoundCb = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_void_p, ctypes.c_char_p, ctypes.c_int32, ctypes.c_char_p)
_ExtractedWordCb = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_void_p, ctypes.c_char_p, ctypes.c_char_p, ctypes.c_uint32)
_MessageCb = ctypes.CFUNCTYPE(None, ctypes.c_void_p, ctypes.c_int, ctypes.c_char_p, ctypes.c_char_p)
_PasswordCb = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_void_p, ctypes.c_char_p, ctypes.c_char_p,
                               ctypes.c_void_p, ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t))
_ObjectDataCb = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_void_p, ctypes.c_char_p, ctypes.c_int32,
                                 ctypes.c_int32, ctypes.c_void_p, ctypes.c_size_t)
_QdfDataCb = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_void_p, ctypes.c_char_p, ctypes.c_void_p, ctypes.c_size_t)
_ImageDataCb = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_void_p, ctypes.c_char_p, ctypes.POINTER(_RawImageInfo), ctypes.c_void_p, ctypes.c_size_t)


def _sig(name, restype, *argtypes):
    f = getattr(_lib, name)
    f.restype = restype
    f.argtypes = list(argtypes)
    return f


_Ctx = ctypes.c_void_p
_GetVersion = _sig("vlcpdf_GetVersion", ctypes.c_char_p)
_GetVersionNumbers = _sig("vlcpdf_GetVersionNumbers", None, ctypes.POINTER(ctypes.c_int32),
                          ctypes.POINTER(ctypes.c_int32), ctypes.POINTER(ctypes.c_int32))
_IsCompatible = _sig("vlcpdf_IsCompatible", ctypes.c_int32, ctypes.c_int32, ctypes.c_int32, ctypes.c_int32)
_StatusString = _sig("vlcpdf_StatusString", ctypes.c_char_p, ctypes.c_int)
_GetLastError = _sig("vlcpdf_GetLastError", ctypes.c_char_p, _Ctx)
_Init = _sig("vlcpdf_Init", ctypes.c_int)
_Shutdown = _sig("vlcpdf_Shutdown", None)
_CreateContext = _sig("vlcpdf_CreateContext", _Ctx)
_DestroyContext = _sig("vlcpdf_DestroyContext", None, _Ctx)
_SetFileStart = _sig("vlcpdf_SetFileStartCallback", None, _Ctx, _FileStartCb, ctypes.c_void_p)
_SetPageStart = _sig("vlcpdf_SetPageStartCallback", None, _Ctx, _PageStartCb, ctypes.c_void_p)
_SetPageText = _sig("vlcpdf_SetPageTextCallback", None, _Ctx, _PageTextCb, ctypes.c_void_p)
_SetWordFound = _sig("vlcpdf_SetWordFoundCallback", None, _Ctx, _WordFoundCb, ctypes.c_void_p)
_SetMessage = _sig("vlcpdf_SetMessageCallback", None, _Ctx, _MessageCb, ctypes.c_void_p)
_SetPassword = _sig("vlcpdf_SetPasswordCallback", None, _Ctx, _PasswordCb, ctypes.c_void_p)
_SetSearchWords = _sig("vlcpdf_SetSearchWords", ctypes.c_int, _Ctx, ctypes.c_char_p)
_SetSearchSentence = _sig("vlcpdf_SetSearchSentence", ctypes.c_int, _Ctx, ctypes.c_char_p)
_GetLastMatchCount = _sig("vlcpdf_GetLastMatchCount", ctypes.c_uint32, _Ctx)
_ExtractWords = _sig("vlcpdf_ExtractWords", ctypes.c_int, _Ctx, ctypes.c_char_p, ctypes.c_int32, _ExtractedWordCb, ctypes.c_void_p)
_SetPageRange = _sig("vlcpdf_SetPageRange", ctypes.c_int, _Ctx, ctypes.c_int32, ctypes.c_int32)
_SetOptionInt = _sig("vlcpdf_SetOptionInt", ctypes.c_int, _Ctx, ctypes.c_int, ctypes.c_int64)
_ProcessFile = _sig("vlcpdf_ProcessFile", ctypes.c_int, _Ctx, ctypes.c_char_p)
_ProcessDirectory = _sig("vlcpdf_ProcessDirectory", ctypes.c_int, _Ctx, ctypes.c_char_p, ctypes.c_int32)
_GetObject = _sig("vlcpdf_GetObject", ctypes.c_int, _Ctx, ctypes.c_char_p, ctypes.c_int32, ctypes.c_int32, _ObjectDataCb, ctypes.c_void_p)
_ExportQdf = _sig("vlcpdf_ExportQdf", ctypes.c_int, _Ctx, ctypes.c_char_p, ctypes.c_int32, _QdfDataCb, ctypes.c_void_p)
_ExtractImages = _sig("vlcpdf_ExtractImages", ctypes.c_int, _Ctx, ctypes.c_char_p, ctypes.c_int32, _ImageDataCb, ctypes.c_void_p)
_GetPdfInfo = _sig("vlcpdf_GetPdfInfo", ctypes.c_int, _Ctx, ctypes.c_char_p, ctypes.POINTER(ctypes.c_void_p))
_Free = _sig("vlcpdf_Free", None, ctypes.c_void_p)
_GetStats = _sig("vlcpdf_GetStats", None, _Ctx, ctypes.POINTER(ctypes.c_int64),
                 ctypes.POINTER(ctypes.c_int64), ctypes.POINTER(ctypes.c_int64))

_init_count = 0


def version():
    return _GetVersion().decode("utf-8")


def version_numbers():
    maj, min_, pat = ctypes.c_int32(), ctypes.c_int32(), ctypes.c_int32()
    _GetVersionNumbers(ctypes.byref(maj), ctypes.byref(min_), ctypes.byref(pat))
    return (maj.value, min_.value, pat.value)


def is_compatible(major, minor=0, patch=0):
    return bool(_IsCompatible(major, minor, patch))


def status_string(status):
    return _StatusString(status).decode("utf-8")


def init():
    """vlcpdf_Init: once per process (done automatically by Context; calls are counted)."""
    global _init_count
    if _init_count == 0:
        st = _Init()
        if st != VLCPDF_OK:
            raise VlcpdfError(st, "vlcpdf_Init: " + status_string(st))
    _init_count += 1


def shutdown():
    global _init_count
    if _init_count > 0:
        _init_count -= 1
        if _init_count == 0:
            _Shutdown()


def _s(b):
    return b.decode("utf-8", "replace") if b is not None else ""


class Context:
    """A processing context. Not thread-safe: use one per thread."""

    def __init__(self):
        init()
        self._h = _CreateContext()
        if not self._h:
            shutdown()
            raise VlcpdfError(VLCPDF_ERR_OUT_OF_MEMORY, "vlcpdf_CreateContext failed")
        self._cb = {}            # keeps the ctypes callbacks alive (otherwise garbage collected -> crash)
        self._pending = None     # exception raised by a callback

    # ---- life cycle -----------------------------------------------------------------------
    def close(self):
        if self._h:
            _DestroyContext(self._h)
            self._h = None
            shutdown()

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()

    def __del__(self):
        try:
            self.close()
        except Exception:
            pass

    # ---- helpers --------------------------------------------------------------------------
    def _check(self, st):
        if st != VLCPDF_OK:
            raise VlcpdfError(st, "%s: %s" % (status_string(st), self.last_error()))

    def _guard(self, fn, default):
        def wrapper(*a):
            try:
                return fn(*a)
            except BaseException as e:      # never let an exception cross the C library
                self._pending = e
                return default
        return wrapper

    def last_error(self):
        return _s(_GetLastError(self._h))

    # ---- options --------------------------------------------------------------------------
    def set_search_words(self, words):
        self._check(_SetSearchWords(self._h, words.encode("utf-8")))

    def set_search_sentence(self, sentence):
        self._check(_SetSearchSentence(self._h, sentence.encode("utf-8")))

    def set_sentence_exact_spaces(self, on=True):
        self._check(_SetOptionInt(self._h, OPT_SENTENCE_EXACT_SPACES, 1 if on else 0))

    def last_match_count(self):
        return int(_GetLastMatchCount(self._h))

    def set_page_range(self, first=0, last=0):
        self._check(_SetPageRange(self._h, first, last))

    def set_sort_glyphs_by_row(self, on=True):
        self._check(_SetOptionInt(self._h, OPT_SORT_GLYPHS, 1 if on else 0))

    def set_layout(self, on=True):
        self._check(_SetOptionInt(self._h, OPT_LAYOUT, 1 if on else 0))

    def set_dehyphenate_mode(self, mode):
        self._check(_SetOptionInt(self._h, OPT_DEHYPHENATE, int(mode)))

    def set_match_mode(self, mode):
        """MATCH_WORD (default), MATCH_PREFIX, MATCH_SUFFIX or MATCH_CONTAINS.
        With the partial modes on_word_found receives the word found in the text, not the word searched."""
        self._check(_SetOptionInt(self._h, OPT_MATCH_MODE, int(mode)))

    # ---- callbacks (return False from on_page_text/on_word_found to stop) -------------------
    def on_file_start(self, fn):
        cb = _FileStartCb(self._guard(lambda u, f: fn(_s(f)), None))
        self._cb["file_start"] = cb
        _SetFileStart(self._h, cb, None)

    def on_page_text(self, fn):
        cb = _PageTextCb(self._guard(
            lambda u, f, page, text, n: 0 if fn(_s(f), page, ctypes.string_at(text, n).decode("utf-8", "replace")) is not False else 1, 1))
        self._cb["page_text"] = cb
        _SetPageText(self._h, cb, None)

    def on_word_found(self, fn):
        cb = _WordFoundCb(self._guard(
            lambda u, f, page, w: 0 if fn(_s(f), page, _s(w)) is not False else 1, 1))
        self._cb["word_found"] = cb
        _SetWordFound(self._h, cb, None)

    def on_message(self, fn):
        cb = _MessageCb(self._guard(lambda u, lvl, f, m: fn(lvl, _s(f), _s(m)), None))
        self._cb["message"] = cb
        _SetMessage(self._h, cb, None)

    # ---- processing -----------------------------------------------------------------------
    def _run(self, st):
        if self._pending is not None:
            e, self._pending = self._pending, None
            raise e
        return st

    def get_pdf_info(self, path):
        """Returns a UTF-8 diagnostic report on header, xref, trailer, encryption and /Info."""
        ptr = ctypes.c_void_p()
        self._check(_GetPdfInfo(self._h, os.fsencode(path), ctypes.byref(ptr)))
        try:
            raw = ctypes.cast(ptr, ctypes.c_char_p).value
            return raw.decode("utf-8", "replace") if raw is not None else ""
        finally:
            _Free(ptr)

    def extract_words(self, path, order=WORD_ORDER_FREQ, on_word=None):
        items = [] if on_word is None else None
        def _handler(u, f, w, cnt):
            if items is not None:
                items.append((_s(w), int(cnt)))
                return 0
            return 0 if on_word(_s(f), _s(w), int(cnt)) is not False else 1
        cb = _ExtractedWordCb(self._guard(_handler, 1))
        st = self._run(_ExtractWords(self._h, os.fsencode(path), int(order), cb, None))
        if items is not None:
            self._check(st)
            return items
        return st

    def process_file(self, path):
        """Returns the status (VLCPDF_OK, VLCPDF_ERR_ENCRYPTED, VLCPDF_ERR_FILE_ERRORS, ...)."""
        return self._run(_ProcessFile(self._h, os.fsencode(path)))

    def process_directory(self, path, recursive=True):
        return self._run(_ProcessDirectory(self._h, os.fsencode(path), 1 if recursive else 0))

    def get_object(self, path, obj_num, decode_stream=True, on_data=None):
        """Extracts indirect object `obj_num`. If `on_data` is None, returns `bytes`; otherwise calls `on_data(file, obj_num, is_stream, chunk)`."""
        if from_page > 0 or to_page > 0:
            self.set_page_range(from_page, to_page)
        chunks = [] if on_data is None else None
        def _handler(u, f, num, is_stm, ptr, n):
            chunk = ctypes.string_at(ptr, n) if n > 0 else b""
            if chunks is not None:
                chunks.append(chunk)
                return 1
            return 1 if on_data(_s(f), int(num), bool(is_stm), chunk) is not False else 0
        cb = _ObjectDataCb(self._guard(_handler, 0))
        st = self._run(_GetObject(self._h, os.fsencode(path), int(obj_num), 1 if decode_stream else 0, cb, None))
        if chunks is not None:
            self._check(st)
            return b"".join(chunks)
        return st

    def export_qdf(self, path, decode_streams=True, on_data=None, from_page=0, to_page=0):
        """Exports the PDF in QDF mode. If `on_data` is None, returns `bytes`; otherwise calls `on_data(file, chunk)`."""
        chunks = [] if on_data is None else None
        def _handler(u, f, ptr, n):
            chunk = ctypes.string_at(ptr, n) if n > 0 else b""
            if chunks is not None:
                chunks.append(chunk)
                return 1
            return 1 if on_data(_s(f), chunk) is not False else 0
        cb = _QdfDataCb(self._guard(_handler, 0))
        st = self._run(_ExportQdf(self._h, os.fsencode(path), 1 if decode_streams else 0, cb, None))
        if chunks is not None:
            self._check(st)
            return b"".join(chunks)
        return st

    def extract_images(self, path, fmt=IMG_FMT_ALL, on_image=None):
        """Extracts or lists embedded images. If `on_image` is None, returns list of `(ImageInfo, bytes)`."""
        items = [] if on_image is None else None
        def _handler(u, f, info_ptr, ptr, n):
            info = ImageInfo(info_ptr.contents)
            data = ctypes.string_at(ptr, n) if (ptr and n > 0) else b""
            if items is not None:
                items.append((info, data))
                return 1
            return 1 if on_image(_s(f), info, data) is not False else 0
        cb = _ImageDataCb(self._guard(_handler, 0))
        st = self._run(_ExtractImages(self._h, os.fsencode(path), int(fmt), cb, None))
        if items is not None:
            self._check(st)
            return items
        return st

    def stats(self):
        a, b, c = ctypes.c_int64(), ctypes.c_int64(), ctypes.c_int64()
        _GetStats(self._h, ctypes.byref(a), ctypes.byref(b), ctypes.byref(c))
        return a.value, b.value, c.value
