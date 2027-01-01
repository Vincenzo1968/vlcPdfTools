// VlcPdfTools.java -- Java JNI wrapper around libvlcpdftools (Java >= 11).
//
// Set VLCPDFTOOLS_JNI_LIB to the full path of libvlcpdftools_jni.so if not in java.library.path.

import java.io.ByteArrayOutputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Paths;
import java.util.ArrayList;
import java.util.List;
import java.util.Objects;

public final class VlcPdfTools
{
	static
	{
		String env = System.getenv("VLCPDFTOOLS_JNI_LIB");
		if (env != null && !env.isEmpty())
			System.load(Paths.get(env).toAbsolutePath().normalize().toString());
		else
			System.loadLibrary("vlcpdftools_jni");
	}

	private VlcPdfTools() {}

	public enum MatchMode
	{
		WORD(0), PREFIX(1), SUFFIX(2), CONTAINS(3);
		public final int code;
		MatchMode(int c) { this.code = c; }
	}

	public enum DehyphenateMode
	{
		NONE(0), SOFT(1), ALL(2);
		public final int code;
		DehyphenateMode(int c) { this.code = c; }
	}

	public enum Status
	{
		OK(0), INVALID_ARGUMENT(1), OUT_OF_MEMORY(2), FILE_OPEN(3), NOT_A_PDF(4),
		CORRUPTED(5), ENCRYPTED(6), UNSUPPORTED(7), CANCELLED(8), FILE_ERRORS(9), INTERNAL(99);
		public final int code;
		Status(int c) { this.code = c; }
		public static Status fromCode(int c)
		{
			for (Status s : values())
				if (s.code == c) return s;
			return INTERNAL;
		}
	}

	public enum MessageLevel
	{
		INFO(0), WARNING(1), ERROR(2);
		public final int code;
		MessageLevel(int c) { this.code = c; }
		public static MessageLevel fromCode(int c)
		{
			for (MessageLevel l : values())
				if (l.code == c) return l;
			return INFO;
		}
	}

	public enum ImageType
	{
		IMAGE(0), MASK(1), SMASK(2);
		public final int code;
		ImageType(int c) { this.code = c; }
		public static ImageType fromCode(int c)
		{
			for (ImageType t : values())
				if (t.code == c) return t;
			return IMAGE;
		}
	}

	public enum ImageFormat
	{
		LIST(0), ALL(1), PNG(2), JPEG(3), PPM(4);
		public final int code;
		ImageFormat(int c) { this.code = c; }
	}

	public enum WordOrder
	{
		FREQ(0), ALPHA(1);
		public final int code;
		WordOrder(int c) { this.code = c; }
	}

	public static final class ImageInfo
	{
		public final int pageNumber, imageIndex, objNum, objGen;
		public final boolean isInline, interpolated;
		public final ImageType type;
		public final int width, height, components, bitsPerComponent;
		public final double xPpi, yPpi;
		public final long encodedSize;
		public final String colorSpace, encoding, suggestedExt;

		ImageInfo(int pageNumber, int imageIndex, int objNum, int objGen, boolean isInline,
		          ImageType type, int width, int height, int components, int bitsPerComponent,
		          boolean interpolated, double xPpi, double yPpi, long encodedSize,
		          String colorSpace, String encoding, String suggestedExt)
		{
			this.pageNumber = pageNumber;
			this.imageIndex = imageIndex;
			this.objNum = objNum;
			this.objGen = objGen;
			this.isInline = isInline;
			this.type = type;
			this.width = width;
			this.height = height;
			this.components = components;
			this.bitsPerComponent = bitsPerComponent;
			this.interpolated = interpolated;
			this.xPpi = xPpi;
			this.yPpi = yPpi;
			this.encodedSize = encodedSize;
			this.colorSpace = colorSpace;
			this.encoding = encoding;
			this.suggestedExt = suggestedExt;
		}
	}

	public static final class VlcPdfException extends RuntimeException
	{
		public final Status status;
		public VlcPdfException(Status st, String msg)
		{
			super(msg);
			this.status = st;
		}
	}

	public static final class Library implements AutoCloseable
	{
		private boolean closed;
		public Library()
		{
			int st = nativeInit();
			if (st != Status.OK.code)
				throw new VlcPdfException(Status.fromCode(st), "vlcpdf_Init: " + statusString(Status.fromCode(st)));
		}
		public static String version() { return utf8(nativeGetVersion()); }
		public static int[] versionNumbers() { return nativeGetVersionNumbers(); }
		public static boolean isCompatible(int maj, int min, int pat) { return nativeIsCompatible(maj, min, pat); }
		public static String statusString(Status s) { return utf8(nativeStatusString(s.code)); }
		@Override public void close()
		{
			if (!closed) { closed = true; nativeShutdown(); }
		}
	}

	@FunctionalInterface public interface FileStartFn { void accept(String file); }
	@FunctionalInterface public interface PageTextFn { boolean apply(String file, int page, String text); }
	@FunctionalInterface public interface WordFoundFn { boolean apply(String file, int page, String word); }
	@FunctionalInterface public interface ExtractedWordFn { boolean apply(String file, String word, long count); }
	@FunctionalInterface public interface MessageFn { void accept(MessageLevel level, String file, String msg); }
	@FunctionalInterface public interface ObjectDataFn { boolean apply(String file, int objNum, boolean isStream, byte[] data); }
	@FunctionalInterface public interface QdfDataFn { boolean apply(String file, byte[] data); }
	@FunctionalInterface public interface ImageDataFn { boolean apply(String file, ImageInfo info, byte[] data); }

	// Internal raw byte[] callback interfaces called by JNI
	interface RawFileStart { void call(byte[] f); }
	interface RawPageText { boolean call(byte[] f, int p, byte[] t); }
	interface RawWordFound { boolean call(byte[] f, int p, byte[] w); }
	interface RawMessage { void call(int l, byte[] f, byte[] m); }
	interface RawExtractedWord { boolean call(byte[] f, byte[] w, long c); }
	interface RawObjectData { boolean call(byte[] f, int n, boolean s, byte[] d); }
	interface RawQdfData { boolean call(byte[] f, byte[] d); }
	interface RawImageData { boolean call(byte[] f, int p, int idx, int on, int og, boolean inl, int it, int w, int h, int comp, int bpc, boolean itp, double xp, double yp, long es, byte[] cs, byte[] enc, byte[] ext, byte[] d); }

	public static final class Context implements AutoCloseable
	{
		private static final int OPT_SORT_GLYPHS = 1, OPT_MATCH_MODE = 4, OPT_LAYOUT = 5,
		                         OPT_DEHYPHENATE = 6, OPT_SENTENCE_EXACT_SPACES = 7;

		private long handle;
		private RuntimeException pending;

		public Context()
		{
			handle = nativeCreateContext();
			if (handle == 0)
				throw new VlcPdfException(Status.OUT_OF_MEMORY, "vlcpdf_CreateContext failed");
		}

		private void ensureOpen()
		{
			if (handle == 0) throw new IllegalStateException("Context is closed");
		}

		public String lastError() { ensureOpen(); return utf8(nativeGetLastError(handle)); }

		private void check(int stCode)
		{
			if (stCode != Status.OK.code)
			{
				Status st = Status.fromCode(stCode);
				throw new VlcPdfException(st, Library.statusString(st) + ": " + lastError());
			}
		}

		private Status run(int stCode)
		{
			if (pending != null)
			{
				RuntimeException e = pending;
				pending = null;
				throw e;
			}
			return Status.fromCode(stCode);
		}

		public void setSearchWords(String words) { ensureOpen(); check(nativeSetSearchWords(handle, bytes(words))); }
		public void setSearchSentence(String s) { ensureOpen(); check(nativeSetSearchSentence(handle, bytes(s))); }
		public void setSentenceExactSpaces(boolean on) { ensureOpen(); check(nativeSetOptionInt(handle, OPT_SENTENCE_EXACT_SPACES, on ? 1L : 0L)); }
		public long lastMatchCount() { ensureOpen(); return nativeGetLastMatchCount(handle); }
		public void setPageRange(int first, int last) { ensureOpen(); check(nativeSetPageRange(handle, first, last)); }
		public void setSortGlyphsByRow(boolean on) { ensureOpen(); check(nativeSetOptionInt(handle, OPT_SORT_GLYPHS, on ? 1L : 0L)); }
		public void setLayout(boolean on) { ensureOpen(); check(nativeSetOptionInt(handle, OPT_LAYOUT, on ? 1L : 0L)); }
		public void setDehyphenateMode(DehyphenateMode m) { ensureOpen(); check(nativeSetOptionInt(handle, OPT_DEHYPHENATE, m.code)); }
		public void setMatchMode(MatchMode m) { ensureOpen(); check(nativeSetOptionInt(handle, OPT_MATCH_MODE, m.code)); }

		public void onFileStart(FileStartFn fn)
		{
			ensureOpen();
			nativeSetFileStartCallback(handle, fn == null ? null : (RawFileStart) f -> {
				try { fn.accept(utf8(f)); } catch (RuntimeException e) { pending = e; }
			});
		}

		public void onPageText(PageTextFn fn)
		{
			ensureOpen();
			nativeSetPageTextCallback(handle, fn == null ? null : (RawPageText) (f, p, t) -> {
				try { return fn.apply(utf8(f), p, utf8(t)); } catch (RuntimeException e) { pending = e; return false; }
			});
		}

		public void onWordFound(WordFoundFn fn)
		{
			ensureOpen();
			nativeSetWordFoundCallback(handle, fn == null ? null : (RawWordFound) (f, p, w) -> {
				try { return fn.apply(utf8(f), p, utf8(w)); } catch (RuntimeException e) { pending = e; return false; }
			});
		}

		public void onMessage(MessageFn fn)
		{
			ensureOpen();
			nativeSetMessageCallback(handle, fn == null ? null : (RawMessage) (l, f, m) -> {
				try { fn.accept(MessageLevel.fromCode(l), utf8(f), utf8(m)); } catch (RuntimeException e) { pending = e; }
			});
		}

		public Status processFile(String path)
		{
			ensureOpen();
			return run(nativeProcessFile(handle, bytes(path)));
		}

		public Status processDirectory(String dir, boolean recursive)
		{
			ensureOpen();
			return run(nativeProcessDirectory(handle, bytes(dir), recursive));
		}

		public String getPdfInfo(String path)
		{
			ensureOpen();
			int[] stOut = new int[1];
			byte[] res = nativeGetPdfInfo(handle, bytes(path), stOut);
			check(stOut[0]);
			return utf8(res);
		}

		public Status extractWords(String path, WordOrder order, ExtractedWordFn fn)
		{
			ensureOpen();
			Objects.requireNonNull(fn);
			return run(nativeExtractWords(handle, bytes(path), order.code, (RawExtractedWord) (f, w, cnt) -> {
				try { return fn.apply(utf8(f), utf8(w), cnt); } catch (RuntimeException e) { pending = e; return false; }
			}));
		}

		public Status getObject(String path, int objNum, boolean decodeStream, ObjectDataFn fn)
		{
			ensureOpen();
			Objects.requireNonNull(fn);
			return run(nativeGetObject(handle, bytes(path), objNum, decodeStream, (RawObjectData) (f, num, isStm, data) -> {
				try { return fn.apply(utf8(f), num, isStm, data); } catch (RuntimeException e) { pending = e; return false; }
			}));
		}

		public byte[] getObject(String path, int objNum, boolean decodeStream)
		{
			ByteArrayOutputStream out = new ByteArrayOutputStream();
			Status st = getObject(path, objNum, decodeStream, (f, n, s, d) -> { out.write(d, 0, d.length); return true; });
			check(st.code);
			return out.toByteArray();
		}

		public Status exportQdf(String path, boolean decodeStreams, QdfDataFn fn, int fromPage, int toPage)
		{
			ensureOpen();
			Objects.requireNonNull(fn);
			if (fromPage > 0 || toPage > 0) setPageRange(fromPage, toPage);
			return run(nativeExportQdf(handle, bytes(path), decodeStreams, (RawQdfData) (f, data) -> {
				try { return fn.apply(utf8(f), data); } catch (RuntimeException e) { pending = e; return false; }
			}));
		}

		public Status extractImages(String path, ImageFormat fmt, ImageDataFn fn)
		{
			ensureOpen();
			Objects.requireNonNull(fn);
			return run(nativeExtractImages(handle, bytes(path), fmt.code, (RawImageData) (f, p, idx, on, og, inl, it, w, h, comp, bpc, itp, xp, yp, es, cs, enc, ext, d) -> {
				try
				{
					ImageInfo info = new ImageInfo(p, idx, on, og, inl, ImageType.fromCode(it), w, h, comp, bpc, itp, xp, yp, es, utf8(cs), utf8(enc), utf8(ext));
					return fn.apply(utf8(f), info, d);
				}
				catch (RuntimeException e) { pending = e; return false; }
			}));
		}

		public long[] stats() { ensureOpen(); return nativeGetStats(handle); }

		@Override public void close()
		{
			if (handle != 0) { nativeDestroyContext(handle); handle = 0; }
		}
	}

	private static byte[] bytes(String s) { return (s == null) ? new byte[0] : s.getBytes(StandardCharsets.UTF_8); }
	private static String utf8(byte[] b) { return (b == null) ? "" : new String(b, StandardCharsets.UTF_8); }

	private static native byte[] nativeGetVersion();
	private static native int[] nativeGetVersionNumbers();
	private static native boolean nativeIsCompatible(int reqMajor, int reqMinor, int reqPatch);
	private static native byte[] nativeStatusString(int status);
	private static native int nativeInit();
	private static native void nativeShutdown();
	private static native long nativeCreateContext();
	private static native void nativeDestroyContext(long handle);
	private static native byte[] nativeGetLastError(long handle);
	private static native int nativeSetSearchWords(long handle, byte[] words);
	private static native int nativeSetSearchSentence(long handle, byte[] sent);
	private static native long nativeGetLastMatchCount(long handle);
	private static native int nativeSetPageRange(long handle, int first, int last);
	private static native int nativeSetOptionInt(long handle, int opt, long val);
	private static native void nativeSetFileStartCallback(long handle, Object cb);
	private static native void nativeSetPageTextCallback(long handle, Object cb);
	private static native void nativeSetWordFoundCallback(long handle, Object cb);
	private static native void nativeSetMessageCallback(long handle, Object cb);
	private static native int nativeProcessFile(long handle, byte[] path);
	private static native int nativeProcessDirectory(long handle, byte[] dir, boolean rec);
	private static native byte[] nativeGetPdfInfo(long handle, byte[] path, int[] outSt);
	private static native int nativeExtractWords(long handle, byte[] path, int order, Object cb);
	private static native int nativeGetObject(long handle, byte[] path, int objNum, boolean dec, Object cb);
	private static native int nativeExportQdf(long handle, byte[] path, boolean dec, Object cb);
	private static native int nativeExtractImages(long handle, byte[] path, int fmt, Object cb);
	private static native long[] nativeGetStats(long handle);
}
