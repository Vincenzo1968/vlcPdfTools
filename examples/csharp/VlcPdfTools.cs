// VlcPdfTools.cs -- P/Invoke binding for libvlcpdftools (.NET 6 or later).
//
// The native library is "vlcpdftools": the runtime looks for vlcpdftools.dll (Windows),
// libvlcpdftools.so (Linux; the development symlink installed with the library) or
// libvlcpdftools.dylib (macOS). Put it next to the executable or in the library path.
//
// All strings are UTF-8. Exceptions thrown by a callback stop the processing and are re-thrown
// by ProcessFile()/ProcessDirectory(): they never cross the native library.
using System;
using System.Runtime.InteropServices;

namespace VlcPdfTools
{
    /// <summary>How the words to search are compared with the words of the text.</summary>
    public enum MatchMode
    {
        Word = 0,       // whole word (default)
        Prefix = 1,     // the word of the text starts with the word searched
        Suffix = 2,     // ... ends with it
        Contains = 3    // ... contains it
    }

    public enum DehyphenateMode
    {
        None = 0,
        Soft = 1,
        All = 2
    }

    public enum Status
    {
        Ok = 0, InvalidArgument = 1, OutOfMemory = 2, FileOpen = 3, NotAPdf = 4, Corrupted = 5,
        Encrypted = 6, Unsupported = 7, Cancelled = 8, FileErrors = 9, Internal = 99
    }

    public enum MessageLevel { Info = 0, Warning = 1, Error = 2 }

    public enum ImageType { Image = 0, Mask = 1, SMask = 2 }

    public enum ImageFormat { List = 0, All = 1, Png = 2, Jpeg = 3, Ppm = 4 }

    public enum WordOrder { Freq = 0, Alpha = 1 }

    public sealed class ImageInfo
    {
        public int PageNumber { get; init; }
        public int ImageIndex { get; init; }
        public int ObjNum { get; init; }
        public int ObjGen { get; init; }
        public bool IsInline { get; init; }
        public ImageType Type { get; init; }
        public int Width { get; init; }
        public int Height { get; init; }
        public int Components { get; init; }
        public int BitsPerComponent { get; init; }
        public bool Interpolated { get; init; }
        public double XPpi { get; init; }
        public double YPpi { get; init; }
        public ulong EncodedSize { get; init; }
        public string ColorSpace { get; init; } = "";
        public string Encoding { get; init; } = "";
        public string SuggestedExt { get; init; } = "";
    }

    public sealed class VlcPdfException : Exception
    {
        public Status Status { get; }
        public VlcPdfException(Status status, string message) : base(message) { Status = status; }
    }

    internal static class Native
    {
        const string Lib = "vlcpdftools";

        [UnmanagedFunctionPointer(CallingConvention.Cdecl)] public delegate void FileStartCb(IntPtr user, IntPtr file);
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)] public delegate int PageTextCb(IntPtr user, IntPtr file, int page, IntPtr text, UIntPtr byteLen);
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)] public delegate int WordFoundCb(IntPtr user, IntPtr file, int page, IntPtr word);
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)] public delegate int ExtractedWordCb(IntPtr user, IntPtr file, IntPtr word, uint count);
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)] public delegate void MessageCb(IntPtr user, int level, IntPtr file, IntPtr message);
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)] public delegate int ObjectDataCb(IntPtr user, IntPtr file, int objNum, int isStream, IntPtr data, UIntPtr byteLen);
        [UnmanagedFunctionPointer(CallingConvention.Cdecl)] public delegate int QdfDataCb(IntPtr user, IntPtr file, IntPtr data, UIntPtr byteLen);

        [StructLayout(LayoutKind.Sequential)]
        public struct RawImageInfo
        {
            public int page_number, image_index, obj_num, obj_gen, is_inline;
            public ImageType image_type;
            public int width, height, components, bits_per_component, interpolated;
            public double x_ppi, y_ppi;
            public UIntPtr encoded_size;
            public IntPtr color_space, encoding, suggested_ext;
        }

        [UnmanagedFunctionPointer(CallingConvention.Cdecl)] public delegate int ImageDataCb(IntPtr user, IntPtr file, ref RawImageInfo info, IntPtr data, UIntPtr byteLen);

        [DllImport(Lib)] public static extern IntPtr vlcpdf_GetVersion();
        [DllImport(Lib)] public static extern void vlcpdf_GetVersionNumbers(out int major, out int minor, out int patch);
        [DllImport(Lib)] public static extern int vlcpdf_IsCompatible(int reqMajor, int reqMinor, int reqPatch);
        [DllImport(Lib)] public static extern IntPtr vlcpdf_StatusString(int status);
        [DllImport(Lib)] public static extern IntPtr vlcpdf_GetLastError(IntPtr ctx);
        [DllImport(Lib)] public static extern int vlcpdf_Init();
        [DllImport(Lib)] public static extern void vlcpdf_Shutdown();
        [DllImport(Lib)] public static extern IntPtr vlcpdf_CreateContext();
        [DllImport(Lib)] public static extern void vlcpdf_DestroyContext(IntPtr ctx);
        [DllImport(Lib)] public static extern void vlcpdf_SetFileStartCallback(IntPtr ctx, FileStartCb? cb, IntPtr user);
        [DllImport(Lib)] public static extern void vlcpdf_SetPageTextCallback(IntPtr ctx, PageTextCb? cb, IntPtr user);
        [DllImport(Lib)] public static extern void vlcpdf_SetWordFoundCallback(IntPtr ctx, WordFoundCb? cb, IntPtr user);
        [DllImport(Lib)] public static extern void vlcpdf_SetMessageCallback(IntPtr ctx, MessageCb? cb, IntPtr user);
        [DllImport(Lib)] public static extern int vlcpdf_SetSearchWords(IntPtr ctx, [MarshalAs(UnmanagedType.LPUTF8Str)] string? words);
        [DllImport(Lib)] public static extern int vlcpdf_SetSearchSentence(IntPtr ctx, [MarshalAs(UnmanagedType.LPUTF8Str)] string? sentence);
        [DllImport(Lib)] public static extern uint vlcpdf_GetLastMatchCount(IntPtr ctx);
        [DllImport(Lib)] public static extern int vlcpdf_ExtractWords(IntPtr ctx, [MarshalAs(UnmanagedType.LPUTF8Str)] string path, WordOrder order, ExtractedWordCb cb, IntPtr user);
        [DllImport(Lib)] public static extern int vlcpdf_SetPageRange(IntPtr ctx, int first, int last);
        [DllImport(Lib)] public static extern int vlcpdf_SetOptionInt(IntPtr ctx, int option, long value);
        [DllImport(Lib)] public static extern int vlcpdf_ProcessFile(IntPtr ctx, [MarshalAs(UnmanagedType.LPUTF8Str)] string path);
        [DllImport(Lib)] public static extern int vlcpdf_ProcessDirectory(IntPtr ctx, [MarshalAs(UnmanagedType.LPUTF8Str)] string path, int recursive);
        [DllImport(Lib)] public static extern int vlcpdf_GetObject(IntPtr ctx, [MarshalAs(UnmanagedType.LPUTF8Str)] string path, int objNum, int decodeStream, ObjectDataCb cb, IntPtr user);
        [DllImport(Lib)] public static extern int vlcpdf_ExportQdf(IntPtr ctx, [MarshalAs(UnmanagedType.LPUTF8Str)] string path, int decodeStreams, QdfDataCb cb, IntPtr user);
        [DllImport(Lib)] public static extern int vlcpdf_ExtractImages(IntPtr ctx, [MarshalAs(UnmanagedType.LPUTF8Str)] string path, ImageFormat format, ImageDataCb cb, IntPtr user);
        [DllImport(Lib)] public static extern int vlcpdf_GetPdfInfo(IntPtr ctx, [MarshalAs(UnmanagedType.LPUTF8Str)] string path, out IntPtr outUtf8Info);
        [DllImport(Lib)] public static extern void vlcpdf_Free(IntPtr ptr);
        [DllImport(Lib)] public static extern void vlcpdf_GetStats(IntPtr ctx, out long processed, out long withErrors, out long withWarnings);
    }

    /// <summary>Process-wide initialization (vlcpdf_Init / vlcpdf_Shutdown): create one and keep it alive.</summary>
    public sealed class Library : IDisposable
    {
        public Library()
        {
            int st = Native.vlcpdf_Init();
            if (st != 0) throw new VlcPdfException((Status)st, "vlcpdf_Init failed");
        }
        public static string Version => Marshal.PtrToStringUTF8(Native.vlcpdf_GetVersion()) ?? "";
        public static (int Major, int Minor, int Patch) VersionNumbers
        {
            get { Native.vlcpdf_GetVersionNumbers(out int maj, out int min, out int pat); return (maj, min, pat); }
        }
        public static bool IsCompatible(int reqMajor, int reqMinor = 0, int reqPatch = 0)
            => Native.vlcpdf_IsCompatible(reqMajor, reqMinor, reqPatch) != 0;
        public static string StatusString(Status s) => Marshal.PtrToStringUTF8(Native.vlcpdf_StatusString((int)s)) ?? "";
        public void Dispose() => Native.vlcpdf_Shutdown();
    }

    public sealed class Context : IDisposable
    {
        IntPtr _ctx;
        Exception? _pending;

        // The delegates must stay referenced while registered: otherwise the GC collects them.
        Native.FileStartCb? _fileStart;
        Native.PageTextCb? _pageText;
        Native.WordFoundCb? _wordFound;
        Native.MessageCb? _message;

        public Context()
        {
            _ctx = Native.vlcpdf_CreateContext();
            if (_ctx == IntPtr.Zero) throw new VlcPdfException(Status.OutOfMemory, "vlcpdf_CreateContext failed");
        }

        public string LastError => Marshal.PtrToStringUTF8(Native.vlcpdf_GetLastError(_ctx)) ?? "";

        void Check(int st)
        {
            if (st != 0) throw new VlcPdfException((Status)st, Library.StatusString((Status)st) + ": " + LastError);
        }

        // ---- options ----------------------------------------------------------------------
        public void SetSearchWords(string words) => Check(Native.vlcpdf_SetSearchWords(_ctx, words));
        public void SetSearchSentence(string sentence) => Check(Native.vlcpdf_SetSearchSentence(_ctx, sentence));
        public void SetSentenceExactSpaces(bool on) => Check(Native.vlcpdf_SetOptionInt(_ctx, 7, on ? 1 : 0));
        public uint LastMatchCount => Native.vlcpdf_GetLastMatchCount(_ctx);
        public void SetPageRange(int first, int last) => Check(Native.vlcpdf_SetPageRange(_ctx, first, last));
        public void SetSortGlyphsByRow(bool on) => Check(Native.vlcpdf_SetOptionInt(_ctx, 1, on ? 1 : 0));
        public void SetLayout(bool on) => Check(Native.vlcpdf_SetOptionInt(_ctx, 5, on ? 1 : 0));
        public void SetDehyphenateMode(DehyphenateMode mode) => Check(Native.vlcpdf_SetOptionInt(_ctx, 6, (long)mode));
        // With the partial modes OnWordFound receives the word of the text that matches, not the word searched.
        public void SetMatchMode(MatchMode mode) => Check(Native.vlcpdf_SetOptionInt(_ctx, 4, (long)mode));

        // ---- callbacks (return false from OnPageText / OnWordFound to stop) ------------------
        public void OnFileStart(Action<string> fn)
        {
            _fileStart = (u, f) => { try { fn(Marshal.PtrToStringUTF8(f) ?? ""); } catch (Exception e) { _pending = e; } };
            Native.vlcpdf_SetFileStartCallback(_ctx, _fileStart, IntPtr.Zero);
        }

        public void OnPageText(Func<string, int, string, bool> fn)
        {
            _pageText = (u, f, page, text, len) =>
            {
                try { return fn(Marshal.PtrToStringUTF8(f) ?? "", page, Marshal.PtrToStringUTF8(text, (int)len) ?? "") ? 0 : 1; }
                catch (Exception e) { _pending = e; return 1; }
            };
            Native.vlcpdf_SetPageTextCallback(_ctx, _pageText, IntPtr.Zero);
        }

        public void OnWordFound(Func<string, int, string, bool> fn)
        {
            _wordFound = (u, f, page, w) =>
            {
                try { return fn(Marshal.PtrToStringUTF8(f) ?? "", page, Marshal.PtrToStringUTF8(w) ?? "") ? 0 : 1; }
                catch (Exception e) { _pending = e; return 1; }
            };
            Native.vlcpdf_SetWordFoundCallback(_ctx, _wordFound, IntPtr.Zero);
        }

        public void OnMessage(Action<MessageLevel, string, string> fn)
        {
            _message = (u, level, f, m) =>
            {
                try { fn((MessageLevel)level, Marshal.PtrToStringUTF8(f) ?? "", Marshal.PtrToStringUTF8(m) ?? ""); }
                catch (Exception e) { _pending = e; }
            };
            Native.vlcpdf_SetMessageCallback(_ctx, _message, IntPtr.Zero);
        }

        // ---- processing -------------------------------------------------------------------
        Status Run(int st)
        {
            if (_pending != null) { var e = _pending; _pending = null; throw e; }
            return (Status)st;
        }

        public string GetPdfInfo(string path)
        {
            Check(Native.vlcpdf_GetPdfInfo(_ctx, path, out IntPtr ptr));
            try { return Marshal.PtrToStringUTF8(ptr) ?? ""; }
            finally { Native.vlcpdf_Free(ptr); }
        }

        public Status ProcessFile(string path) => Run(Native.vlcpdf_ProcessFile(_ctx, path));
        public Status ExtractWords(string path, WordOrder order, Func<string, string, uint, bool> fn)
        {
            Native.ExtractedWordCb cb = (u, f, w, cnt) =>
            {
                try { return fn(Marshal.PtrToStringUTF8(f) ?? "", Marshal.PtrToStringUTF8(w) ?? "", cnt) ? 0 : 1; }
                catch (Exception e) { _pending = e; return 1; }
            };
            int st = Native.vlcpdf_ExtractWords(_ctx, path, order, cb, IntPtr.Zero);
            GC.KeepAlive(cb);
            return Run(st);
        }
        public Status ProcessDirectory(string path, bool recursive = true) => Run(Native.vlcpdf_ProcessDirectory(_ctx, path, recursive ? 1 : 0));

        public Status GetObject(string path, int objNum, bool decodeStream, Func<string, int, bool, byte[], bool> fn)
        {
            Native.ObjectDataCb cb = (u, f, num, isStm, data, len) =>
            {
                try
                {
                    byte[] buf = new byte[(int)len];
                    if (buf.Length > 0) Marshal.Copy(data, buf, 0, buf.Length);
                    return fn(Marshal.PtrToStringUTF8(f) ?? "", num, isStm != 0, buf) ? 1 : 0;
                }
                catch (Exception e) { _pending = e; return 0; }
            };
            int st = Native.vlcpdf_GetObject(_ctx, path, objNum, decodeStream ? 1 : 0, cb, IntPtr.Zero);
            GC.KeepAlive(cb);
            return Run(st);
        }

        public Status ExportQdf(string path, bool decodeStreams, Func<string, byte[], bool> fn, int fromPage = 0, int toPage = 0)
        {
            if (fromPage > 0 || toPage > 0) SetPageRange(fromPage, toPage);
            Native.QdfDataCb cb = (u, f, data, len) =>
            {
                try
                {
                    byte[] buf = new byte[(int)len];
                    if (buf.Length > 0) Marshal.Copy(data, buf, 0, buf.Length);
                    return fn(Marshal.PtrToStringUTF8(f) ?? "", buf) ? 1 : 0;
                }
                catch (Exception e) { _pending = e; return 0; }
            };
            int st = Native.vlcpdf_ExportQdf(_ctx, path, decodeStreams ? 1 : 0, cb, IntPtr.Zero);
            GC.KeepAlive(cb);
            return Run(st);
        }

        public Status ExtractImages(string path, ImageFormat format, Func<string, ImageInfo, byte[], bool> fn)
        {
            Native.ImageDataCb cb = (IntPtr u, IntPtr f, ref Native.RawImageInfo raw, IntPtr data, UIntPtr len) =>
            {
                try
                {
                    var info = new ImageInfo
                    {
                        PageNumber = raw.page_number, ImageIndex = raw.image_index,
                        ObjNum = raw.obj_num, ObjGen = raw.obj_gen, IsInline = raw.is_inline != 0,
                        Type = raw.image_type, Width = raw.width, Height = raw.height,
                        Components = raw.components, BitsPerComponent = raw.bits_per_component,
                        Interpolated = raw.interpolated != 0, XPpi = raw.x_ppi, YPpi = raw.y_ppi,
                        EncodedSize = (ulong)raw.encoded_size,
                        ColorSpace = Marshal.PtrToStringUTF8(raw.color_space) ?? "",
                        Encoding = Marshal.PtrToStringUTF8(raw.encoding) ?? "",
                        SuggestedExt = Marshal.PtrToStringUTF8(raw.suggested_ext) ?? ""
                    };
                    byte[] buf = new byte[(int)len];
                    if (buf.Length > 0 && data != IntPtr.Zero) Marshal.Copy(data, buf, 0, buf.Length);
                    return fn(Marshal.PtrToStringUTF8(f) ?? "", info, buf) ? 1 : 0;
                }
                catch (Exception e) { _pending = e; return 0; }
            };
            int st = Native.vlcpdf_ExtractImages(_ctx, path, format, cb, IntPtr.Zero);
            GC.KeepAlive(cb);
            return Run(st);
        }

        public (long Processed, long WithErrors, long WithWarnings) Stats()
        {
            Native.vlcpdf_GetStats(_ctx, out long p, out long e, out long w);
            return (p, e, w);
        }

        public void Dispose()
        {
            if (_ctx != IntPtr.Zero) { Native.vlcpdf_DestroyContext(_ctx); _ctx = IntPtr.Zero; }
            GC.SuppressFinalize(this);
        }
    }
}
