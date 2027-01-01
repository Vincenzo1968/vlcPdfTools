// .NET console example: text extraction and word search with libvlcpdftools.
//
//   dotnet run -- <file.pdf | folder> [words]
using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text;
using VlcPdfTools;

static bool TryParsePosInt(string arg, string prefix, out int val)
{
    val = 0;
    string sub = arg.Substring(prefix.Length);
    return sub.Length > 0 && int.TryParse(sub, out val) && val >= 1;
}

// "MIN-MAX" with 1 <= MIN <= MAX.
static bool TryParseRange(string value, out int low, out int high)
{
    low = 0;
    high = 0;
    string[] parts = value.Split('-');
    return parts.Length == 2
        && int.TryParse(parts[0], NumberStyles.None, CultureInfo.InvariantCulture, out low)
        && int.TryParse(parts[1], NumberStyles.None, CultureInfo.InvariantCulture, out high)
        && low >= 1 && high >= low;
}

static (int CharLen, int DispWidth) MeasureWord(string w)
{
    int charLen = new StringInfo(w).LengthInTextElements;
    int width = 0;
    foreach (var rune in w.EnumerateRunes())
    {
        int cp = rune.Value;
        var cat = Rune.GetUnicodeCategory(rune);
        if (cat == UnicodeCategory.NonSpacingMark || cat == UnicodeCategory.EnclosingMark || cat == UnicodeCategory.Format)
            continue;
        if ((cp >= 0x1100 && cp <= 0x115F) || (cp >= 0x2E80 && cp <= 0xA4CF) ||
            (cp >= 0xAC00 && cp <= 0xD7A3) || (cp >= 0xF900 && cp <= 0xFAFF) ||
            (cp >= 0xFE10 && cp <= 0xFE6F) || (cp >= 0xFF00 && cp <= 0xFF60) ||
            (cp >= 0xFFE0 && cp <= 0xFFE6) || (cp >= 0x20000 && cp <= 0x2FA1F))
            width += 2;
        else
            width += 1;
    }
    return (charLen, width);
}

int minCount = 0;
int minLength = 0;
int maxCount = 0;
int maxLength = 0;
WordOrder wordOrder = WordOrder.Freq;
var posArgs = new List<string>();

foreach (string a in args)
{
    if (a.StartsWith("--min-count=", StringComparison.Ordinal) || a.StartsWith("-c", StringComparison.Ordinal))
    {
        string pfx = a.StartsWith("--min-count=", StringComparison.Ordinal) ? "--min-count="
                   : a.StartsWith("-c=", StringComparison.Ordinal) ? "-c=" : "-c";
        if (!TryParsePosInt(a, pfx, out minCount))
        {
            string optName = pfx.TrimEnd('=');
            string req = optName.StartsWith("--", StringComparison.Ordinal) ? "'=N'" : "N or '=N'";
            Console.Error.WriteLine($"Error: option '{optName}' requires {req} (positive integer >= 1)");
            return 1;
        }
        if (maxCount > 0)
        {
            Console.Error.WriteLine("Error: '-c (--min-count)' and '--min-max-count' cannot be used together");
            return 1;
        }
    }
    else if (a.StartsWith("--min-length=", StringComparison.Ordinal) || a.StartsWith("-l", StringComparison.Ordinal))
    {
        string pfx = a.StartsWith("--min-length=", StringComparison.Ordinal) ? "--min-length="
                   : a.StartsWith("-l=", StringComparison.Ordinal) ? "-l=" : "-l";
        if (!TryParsePosInt(a, pfx, out minLength))
        {
            string optName = pfx.TrimEnd('=');
            string req = optName.StartsWith("--", StringComparison.Ordinal) ? "'=N'" : "N or '=N'";
            Console.Error.WriteLine($"Error: option '{optName}' requires {req} (positive integer >= 1)");
            return 1;
        }
        if (maxLength > 0)
        {
            Console.Error.WriteLine("Error: '-l (--min-length)' and '--min-max-length' cannot be used together");
            return 1;
        }
    }
    else if (a.StartsWith("--min-max-count=", StringComparison.Ordinal))
    {
        if (!TryParseRange(a.Substring("--min-max-count=".Length), out int low, out int high))
        {
            Console.Error.WriteLine("Error: option '--min-max-count' requires '=MIN-MAX' (1 <= MIN <= MAX)");
            return 1;
        }
        if (minCount > 0 && maxCount == 0)
        {
            Console.Error.WriteLine("Error: '-c (--min-count)' and '--min-max-count' cannot be used together");
            return 1;
        }
        minCount = low;
        maxCount = high;
    }
    else if (a.StartsWith("--min-max-length=", StringComparison.Ordinal))
    {
        if (!TryParseRange(a.Substring("--min-max-length=".Length), out int low, out int high))
        {
            Console.Error.WriteLine("Error: option '--min-max-length' requires '=MIN-MAX' (1 <= MIN <= MAX)");
            return 1;
        }
        if (minLength > 0 && maxLength == 0)
        {
            Console.Error.WriteLine("Error: '-l (--min-length)' and '--min-max-length' cannot be used together");
            return 1;
        }
        minLength = low;
        maxLength = high;
    }
    else if (a == "--word-order=freq")
        wordOrder = WordOrder.Freq;
    else if (a == "--word-order=alpha")
        wordOrder = WordOrder.Alpha;
    else
        posArgs.Add(a);
}

if (posArgs.Count < 1 || posArgs.Count > 4)
{
    Console.Error.WriteLine("usage: VlcPdfToolsExample <file.pdf | folder> [words | --info | --show-object=N | --qdf [fromPage [toPage]] | --list-images | --extractwordsfrom [-c=N | --min-max-count=MIN-MAX] [-l=N | --min-max-length=MIN-MAX] [--word-order=freq|alpha]]");
    return 1;
}

Console.OutputEncoding = new UTF8Encoding(false);
string path = posArgs[0];
string arg2 = posArgs.Count >= 2 ? posArgs[1] : "";
bool isShowObj = arg2.StartsWith("--show-object=", StringComparison.Ordinal);
bool isQdf = arg2 == "--qdf";
bool isInfo = arg2 == "--info";
bool isListImgs = arg2 == "--list-images";
bool isExtractWords = arg2 == "--extractwordsfrom";
string words = (!isShowObj && !isQdf && !isInfo && !isListImgs && !isExtractWords) ? arg2 : "";

if ((minCount > 0 || minLength > 0) && !isExtractWords)
{
    Console.Error.WriteLine("Error: word count and length filters can only be used together with '--extractwordsfrom'");
    return 1;
}

using var lib = new Library();      // vlcpdf_Init / vlcpdf_Shutdown
using var ctx = new Context();

Console.Error.WriteLine("libvlcpdftools " + Library.Version);

ctx.OnMessage((level, file, msg) =>
    Console.Error.WriteLine($"[{level.ToString().ToUpperInvariant()}] {(file.Length > 0 ? file + ": " : "")}{msg}"));
ctx.OnFileStart(file => Console.WriteLine("== " + file));

if (words.Length > 0)
{
    ctx.SetSearchWords(words);
    ctx.OnWordFound((file, page, word) => { uint n = ctx.LastMatchCount; Console.WriteLine($"\u200E  '{word}' found on page {page} ({n} {(n == 1 ? "occurrence" : "occurrences")})"); return true; });
}
else if (!isInfo && !isShowObj && !isQdf && !isListImgs && !isExtractWords)
{
    ctx.OnPageText((file, page, text) => { Console.WriteLine($"--- page {page} ---\n{text}"); return true; });
}

Status st;
using var stdout = Console.OpenStandardOutput();
if (isInfo)
{
    Console.Write(ctx.GetPdfInfo(path));
    st = Status.Ok;
}
else if (isShowObj)
{
    int objNum = int.Parse(arg2.Substring("--show-object=".Length));
    st = ctx.GetObject(path, objNum, true, (file, num, isStm, data) => { stdout.Write(data, 0, data.Length); return true; });
}
else if (isQdf)
{
    int fP = posArgs.Count >= 3 ? int.Parse(posArgs[2]) : 0, tP = posArgs.Count >= 4 ? int.Parse(posArgs[3]) : 0;
    st = ctx.ExportQdf(path, true, (file, data) => { stdout.Write(data, 0, data.Length); return true; }, fP, tP);
}
else if (isListImgs)
{
    st = ctx.ExtractImages(path, ImageFormat.List, (file, info, data) => {
        Console.WriteLine($"page={info.PageNumber} idx={info.ImageIndex} {info.Width}x{info.Height} color={info.ColorSpace} enc={info.Encoding} obj={info.ObjNum}");
        return true;
    });
}
else if (isExtractWords)
{
    var rows = new List<(string Word, uint Count, int DispWidth)>();
    int maxWordW = 15;
    int maxCountW = 6;
    st = ctx.ExtractWords(path, wordOrder, (file, w, cnt) => {
        if (minCount > 0 && cnt < (uint)minCount)
            return true;
        if (maxCount > 0 && cnt > (uint)maxCount)
            return true;
        var (charLen, dispW) = MeasureWord(w);
        if (minLength > 0 && charLen < minLength)
            return true;
        if (maxLength > 0 && charLen > maxLength)
            return true;
        if (dispW > maxWordW) maxWordW = dispW;
        int cntW = cnt.ToString().Length;
        if (cntW > maxCountW) maxCountW = cntW;
        rows.Add((w, cnt, dispW));
        return true;
    });
    if (st == Status.Ok || st == Status.FileErrors)
    {
        int tableW = maxWordW + 3 + maxCountW + 2;
        int bannerW = Math.Max(tableW, 22 + path.Length);
        Console.WriteLine(new string('=', bannerW));
        Console.WriteLine($"EXTRACTED WORDS FROM: {path}");
        Console.WriteLine(new string('=', bannerW));
        Console.WriteLine($"{"WORD".PadRight(maxWordW)} | {"COUNT".PadLeft(maxCountW)} |");
        Console.WriteLine(new string('-', tableW));
        foreach (var r in rows)
            Console.WriteLine($"{r.Word}{new string(' ', maxWordW - r.DispWidth)} | {r.Count.ToString().PadLeft(maxCountW)} |");
        Console.WriteLine(new string('=', tableW));
    }
}
else
{
    st = Directory.Exists(path) ? ctx.ProcessDirectory(path) : ctx.ProcessFile(path);
}

if (!isInfo && !isShowObj && !isQdf && !isListImgs && !isExtractWords)
{
    var (done, withErrors, withWarnings) = ctx.Stats();
    Console.Error.WriteLine($"{done} file(s), {withErrors} with errors, {withWarnings} with warnings");
}

if (st != Status.Ok && st != Status.Encrypted)
{
    Console.Error.WriteLine($"{Library.StatusString(st)}: {ctx.LastError}");
    return st == Status.FileErrors ? 2 : 1;
}
return 0;
