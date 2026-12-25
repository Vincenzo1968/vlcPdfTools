// .NET console example: text extraction and word search with libvlcpdftools.
//
//   dotnet run -- <file.pdf | folder> [words]
using System;
using System.IO;
using System.Text;
using VlcPdfTools;

if (args.Length < 1 || args.Length > 4)
{
    Console.Error.WriteLine("usage: VlcPdfToolsExample <file.pdf | folder> [words | --info | --show-object=N | --qdf [fromPage [toPage]] | --list-images]");
    return 1;
}

Console.OutputEncoding = new UTF8Encoding(false);
string path = args[0];
string arg2 = args.Length == 2 ? args[1] : "";
bool isShowObj = arg2.StartsWith("--show-object=", StringComparison.Ordinal);
bool isQdf = arg2 == "--qdf";
bool isInfo = arg2 == "--info";
bool isListImgs = arg2 == "--list-images";
string words = (!isShowObj && !isQdf && !isInfo && !isListImgs) ? arg2 : "";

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
else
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
    int fP = args.Length >= 3 ? int.Parse(args[2]) : 0, tP = args.Length >= 4 ? int.Parse(args[3]) : 0;
    st = ctx.ExportQdf(path, true, (file, data) => { stdout.Write(data, 0, data.Length); return true; }, fP, tP);
}
else if (isListImgs)
{
    st = ctx.ExtractImages(path, ImageFormat.List, (file, info, data) => {
        Console.WriteLine($"page={info.PageNumber} idx={info.ImageIndex} {info.Width}x{info.Height} color={info.ColorSpace} enc={info.Encoding} obj={info.ObjNum}");
        return true;
    });
}
else
{
    st = Directory.Exists(path) ? ctx.ProcessDirectory(path) : ctx.ProcessFile(path);
}

var (done, withErrors, withWarnings) = ctx.Stats();
Console.Error.WriteLine($"{done} file(s), {withErrors} with errors, {withWarnings} with warnings");

if (st != Status.Ok && st != Status.Encrypted)
{
    Console.Error.WriteLine($"{Library.StatusString(st)}: {ctx.LastError}");
    return st == Status.FileErrors ? 2 : 1;
}
return 0;
