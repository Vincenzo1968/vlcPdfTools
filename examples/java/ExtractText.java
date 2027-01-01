// Java console example: text extraction and word search with libvlcpdftools.

import java.io.OutputStreamWriter;
import java.io.PrintWriter;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Paths;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;

public final class ExtractText
{
	private static int parsePosInt(String arg, String prefix)
	{
		String sub = arg.substring(prefix.length());
		if (sub.isEmpty())
			return -1;
		for (int i = 0; i < sub.length(); i++)
			if (sub.charAt(i) < '0' || sub.charAt(i) > '9') return -1;
		try
		{
			int val = Integer.parseInt(sub);
			return (val >= 1) ? val : -1;
		}
		catch (NumberFormatException e)
		{
			return -1;
		}
	}

	// "MIN-MAX" with 1 <= MIN <= MAX, or null.
	private static int[] parseRange(String value)
	{
		int dash = value.indexOf('-');
		if (dash < 0)
			return null;
		int low = parsePosInt(value.substring(0, dash), "");
		int high = parsePosInt(value.substring(dash + 1), "");
		return (low >= 1 && high >= low) ? new int[] { low, high } : null;
	}

	private static int[] measureWord(String w)
	{
		int charLen = w.codePointCount(0, w.length());
		int width = 0;
		for (int i = 0; i < w.length(); )
		{
			int cp = w.codePointAt(i);
			i += Character.charCount(cp);
			int type = Character.getType(cp);
			if (type == Character.NON_SPACING_MARK || type == Character.ENCLOSING_MARK || type == Character.FORMAT)
				continue;
			if ((cp >= 0x1100 && cp <= 0x115F) || (cp >= 0x2E80 && cp <= 0xA4CF) ||
			    (cp >= 0xAC00 && cp <= 0xD7A3) || (cp >= 0xF900 && cp <= 0xFAFF) ||
			    (cp >= 0xFE10 && cp <= 0xFE6F) || (cp >= 0xFF00 && cp <= 0xFF60) ||
			    (cp >= 0xFFE0 && cp <= 0xFFE6) || (cp >= 0x20000 && cp <= 0x2FA1F))
				width += 2;
			else
				width += 1;
		}
		return new int[] { charLen, width };
	}

	private static final class WordRow
	{
		final String word;
		final long count;
		final int dispWidth;
		WordRow(String word, long count, int dispWidth)
		{
			this.word = word;
			this.count = count;
			this.dispWidth = dispWidth;
		}
	}

	public static void main(String[] args) throws Exception
	{
		PrintWriter out = new PrintWriter(new OutputStreamWriter(System.out, StandardCharsets.UTF_8), true);
		PrintWriter err = new PrintWriter(new OutputStreamWriter(System.err, StandardCharsets.UTF_8), true);

		int minCount = 0;
		int minLength = 0;
		int maxCount = 0;
		int maxLength = 0;
		VlcPdfTools.WordOrder wordOrder = VlcPdfTools.WordOrder.FREQ;
		boolean useLayout = false;
		VlcPdfTools.MatchMode matchMode = null;
		int flagCount = 0;
		List<String> pos = new ArrayList<>();

		for (String a : args)
		{
			if (a.startsWith("--min-count=") || a.startsWith("-c"))
			{
				String pfx = a.startsWith("--min-count=") ? "--min-count=" : (a.startsWith("-c=") ? "-c=" : "-c");
				int v = parsePosInt(a, pfx);
				if (v < 0)
				{
					String opt = pfx.endsWith("=") ? pfx.substring(0, pfx.length() - 1) : pfx;
					String req = opt.startsWith("--") ? "'=N'" : "N or '=N'";
					err.println("Error: option '" + opt + "' requires " + req + " (positive integer >= 1)");
					System.exit(1);
				}
				if (maxCount > 0)
				{
					err.println("Error: '-c (--min-count)' and '--min-max-count' cannot be used together");
					System.exit(1);
				}
				minCount = v;
			}
			else if (a.startsWith("--min-length=") || a.startsWith("-l"))
			{
				String pfx = a.startsWith("--min-length=") ? "--min-length=" : (a.startsWith("-l=") ? "-l=" : "-l");
				int v = parsePosInt(a, pfx);
				if (v < 0)
				{
					String opt = pfx.endsWith("=") ? pfx.substring(0, pfx.length() - 1) : pfx;
					String req = opt.startsWith("--") ? "'=N'" : "N or '=N'";
					err.println("Error: option '" + opt + "' requires " + req + " (positive integer >= 1)");
					System.exit(1);
				}
				if (maxLength > 0)
				{
					err.println("Error: '-l (--min-length)' and '--min-max-length' cannot be used together");
					System.exit(1);
				}
				minLength = v;
			}
			else if (a.startsWith("--min-max-count="))
			{
				int[] r = parseRange(a.substring("--min-max-count=".length()));
				if (r == null)
				{
					err.println("Error: option '--min-max-count' requires '=MIN-MAX' (1 <= MIN <= MAX)");
					System.exit(1);
				}
				if (minCount > 0 && maxCount == 0)
				{
					err.println("Error: '-c (--min-count)' and '--min-max-count' cannot be used together");
					System.exit(1);
				}
				minCount = r[0];
				maxCount = r[1];
			}
			else if (a.startsWith("--min-max-length="))
			{
				int[] r = parseRange(a.substring("--min-max-length=".length()));
				if (r == null)
				{
					err.println("Error: option '--min-max-length' requires '=MIN-MAX' (1 <= MIN <= MAX)");
					System.exit(1);
				}
				if (minLength > 0 && maxLength == 0)
				{
					err.println("Error: '-l (--min-length)' and '--min-max-length' cannot be used together");
					System.exit(1);
				}
				minLength = r[0];
				maxLength = r[1];
			}
			else if ("--word-order=freq".equals(a)) wordOrder = VlcPdfTools.WordOrder.FREQ;
			else if ("--word-order=alpha".equals(a)) wordOrder = VlcPdfTools.WordOrder.ALPHA;
			else if ("--layout".equals(a)) useLayout = true;
			else if ("--prefix".equals(a)) { matchMode = VlcPdfTools.MatchMode.PREFIX; flagCount++; }
			else if ("--suffix".equals(a)) { matchMode = VlcPdfTools.MatchMode.SUFFIX; flagCount++; }
			else if ("--contains".equals(a)) { matchMode = VlcPdfTools.MatchMode.CONTAINS; flagCount++; }
			else pos.add(a);
		}

		if (pos.isEmpty() || pos.size() > 4 || flagCount > 1 || (flagCount > 0 && pos.size() < 2))
		{
			err.println("usage: java ExtractText <file.pdf | folder> [words [--prefix | --suffix | --contains] | --info | --show-object=N | --qdf [from_page [to_page]] | --list-images | --extractwordsfrom [-c=N | --min-max-count=MIN-MAX] [-l=N | --min-max-length=MIN-MAX] [--word-order=freq|alpha]]");
			System.exit(1);
		}

		String path = pos.get(0);
		String arg2 = (pos.size() >= 2) ? pos.get(1) : "";
		boolean isShowObj = arg2.startsWith("--show-object=");
		boolean isQdf = "--qdf".equals(arg2);
		boolean isInfo = "--info".equals(arg2);
		boolean isListImgs = "--list-images".equals(arg2);
		boolean isExtractWords = "--extractwordsfrom".equals(arg2);
		String words = (!isShowObj && !isQdf && !isInfo && !isListImgs && !isExtractWords) ? arg2 : "";

		if ((minCount > 0 || minLength > 0) && !isExtractWords)
		{
			err.println("Error: word count and length filters can only be used together with '--extractwordsfrom'");
			System.exit(1);
		}

		try (VlcPdfTools.Library lib = new VlcPdfTools.Library();
		     VlcPdfTools.Context ctx = new VlcPdfTools.Context())
		{
			err.println("libvlcpdftools " + VlcPdfTools.Library.version());
			ctx.onMessage((lvl, f, msg) -> err.println("[" + lvl.name() + "] " + (f.isEmpty() ? "" : f + ": ") + msg));

			if (isInfo)
			{
				out.print(ctx.getPdfInfo(path));
				out.flush();
				return;
			}
			if (isShowObj)
			{
				int objNum = Integer.parseInt(arg2.substring("--show-object=".length()));
				byte[] data = ctx.getObject(path, objNum, true);
				System.out.write(data);
				System.out.flush();
				return;
			}
			if (isQdf)
			{
				int fP = (pos.size() >= 3) ? Integer.parseInt(pos.get(2)) : 0;
				int tP = (pos.size() >= 4) ? Integer.parseInt(pos.get(3)) : 0;
				VlcPdfTools.Status st = ctx.exportQdf(path, true, (f, d) -> {
					System.out.write(d, 0, d.length);
					return true;
				}, fP, tP);
				System.out.flush();
				if (st != VlcPdfTools.Status.OK) System.exit(1);
				return;
			}
			if (isListImgs)
			{
				ctx.extractImages(path, VlcPdfTools.ImageFormat.LIST, (f, info, d) -> {
					out.printf(Locale.ROOT, "page=%d idx=%d %dx%d color=%s enc=%s obj=%d%n",
					           info.pageNumber, info.imageIndex, info.width, info.height,
					           info.colorSpace, info.encoding, info.objNum);
					return true;
				});
				return;
			}
			if (isExtractWords)
			{
				List<WordRow> rows = new ArrayList<>();
				int[] maxW = { 15, 6 };
				int fc = minCount, fl = minLength, xc = maxCount, xl = maxLength;
				VlcPdfTools.Status st = ctx.extractWords(path, wordOrder, (f, w, cnt) -> {
					if (fc > 0 && cnt < fc) return true;
					if (xc > 0 && cnt > xc) return true;
					int[] m = measureWord(w);
					if (fl > 0 && m[0] < fl) return true;
					if (xl > 0 && m[0] > xl) return true;
					if (m[1] > maxW[0]) maxW[0] = m[1];
					int cw = Long.toString(cnt).length();
					if (cw > maxW[1]) maxW[1] = cw;
					rows.add(new WordRow(w, cnt, m[1]));
					return true;
				});
				if (st == VlcPdfTools.Status.OK || st == VlcPdfTools.Status.FILE_ERRORS)
				{
					int tableW = maxW[0] + 3 + maxW[1] + 2;
					int bannerW = Math.max(tableW, 22 + path.length());
					out.println("=".repeat(bannerW));
					out.println("EXTRACTED WORDS FROM: " + path);
					out.println("=".repeat(bannerW));
					out.printf("%-" + maxW[0] + "s | %" + maxW[1] + "s |%n", "WORD", "COUNT");
					out.println("-".repeat(tableW));
					for (WordRow r : rows)
					{
						int pad = Math.max(0, maxW[0] - r.dispWidth);
						out.printf("%s%s | %" + maxW[1] + "d |%n", r.word, " ".repeat(pad), r.count);
					}
					out.println("=".repeat(tableW));
				}
				return;
			}

			if (useLayout) ctx.setLayout(true);
			ctx.onFileStart(f -> out.println("== " + f));
			if (!words.isEmpty())
			{
				ctx.setSearchWords(words);
				if (matchMode != null) ctx.setMatchMode(matchMode);
				ctx.onWordFound((f, page, w) -> {
					long n = ctx.lastMatchCount();
					out.println("\u200E  '" + w + "' found on page " + page + " (" + n + (n == 1 ? " occurrence" : " occurrences") + ")");
					return true;
				});
			}
			else
			{
				ctx.onPageText((f, page, text) -> {
					out.println("--- page " + page + " ---\n" + text);
					return true;
				});
			}

			VlcPdfTools.Status st = Files.isDirectory(Paths.get(path))
			    ? ctx.processDirectory(path, true)
			    : ctx.processFile(path);
			long[] stats = ctx.stats();
			err.println(stats[0] + " file(s), " + stats[1] + " with errors, " + stats[2] + " with warnings");
			if (st != VlcPdfTools.Status.OK && st != VlcPdfTools.Status.ENCRYPTED)
			{
				err.println(VlcPdfTools.Library.statusString(st) + ": " + ctx.lastError());
				System.exit(st == VlcPdfTools.Status.FILE_ERRORS ? 2 : 1);
			}
		}
	}
}
