// C++17 example: text extraction and word search with libvlcpdftools (console only).
//
//   vlcpdftools-cpp <file.pdf | folder> [words]
//
// Without 'words' prints the text of every page; with 'words' (separated by spaces) prints where they
// are found. Standalone build with the installed library:
//   c++ -std=c++17 main.cpp $(pkg-config --cflags --libs vlcpdftools) -o vlcpdftools-cpp
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <sys/stat.h>

#include "vlcpdftools.hpp"

static bool isDirectory(const std::string &path)
{
	struct stat st;
	return stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

int main(int argc, char **argv)
{
	if (argc < 2 || argc > 5)
	{
		std::cerr << "usage: " << argv[0] << " <file.pdf | folder> [words | --info | --show-object=N | --qdf [fromPage [toPage]] | --list-images]\n";
		return EXIT_FAILURE;
	}

	const std::string path = argv[1];
	const std::string arg2 = (argc == 3) ? argv[2] : "";
	const bool isShowObj = (arg2.rfind("--show-object=", 0) == 0);
	const bool isQdf = (arg2 == "--qdf");
	const bool isInfo = (arg2 == "--info");
	const bool isListImgs = (arg2 == "--list-images");
	const std::string words = (!isShowObj && !isQdf && !isInfo && !isListImgs) ? arg2 : "";

	try
	{
		vlcpdf::Library lib;                 // vlcpdf_Init / vlcpdf_Shutdown
		vlcpdf::Context ctx;

		std::cerr << "libvlcpdftools " << vlcpdf::Library::version() << "\n";

		ctx.onMessage([](vlcpdf_MessageLevel level, const std::string &file, const std::string &msg)
		{
			const char *tag = (level == VLCPDF_MSG_ERROR) ? "ERROR" : (level == VLCPDF_MSG_WARNING) ? "WARNING" : "INFO";
			std::cerr << "[" << tag << "] " << (file.empty() ? "" : file + ": ") << msg << "\n";
		});

		ctx.onFileStart([](const std::string &file) { std::cout << "== " << file << "\n"; });

		if (words.empty())
		{
			ctx.onPageText([](const std::string &, int page, const std::string &text)
			{
				std::cout << "--- page " << page << " ---\n" << text << "\n";
				return true;                // false would stop the processing
			});
		}
		else
		{
			ctx.setSearchWords(words);
			ctx.onWordFound([&ctx](const std::string &, int page, const std::string &word)
			{
				std::uint32_t n = ctx.lastMatchCount();
				std::cout << "\xE2\x80\x8E  '" << word << "' found on page " << page << " (" << n << (n == 1 ? " occurrence" : " occurrences") << ")\n";
				return true;
			});
		}


		vlcpdf_Status st = VLCPDF_OK;
		if (isInfo)
		{
			std::cout << ctx.getPdfInfo(path);
		}
		else if (isShowObj)
		{
			int objNum = std::stoi(arg2.substr(14));
			st = ctx.getObject(path, objNum, true, [](const std::string &, int, bool, const unsigned char *data, std::size_t len) {
				std::cout.write(reinterpret_cast<const char *>(data), static_cast<std::streamsize>(len));
				return static_cast<bool>(std::cout);
			});
		}
		else if (isQdf)
		{
			int fP = (argc >= 4) ? std::stoi(argv[3]) : 0, tP = (argc >= 5) ? std::stoi(argv[4]) : 0;
			st = ctx.exportQdf(path, true, [](const std::string &, const unsigned char *data, std::size_t len) {
				std::cout.write(reinterpret_cast<const char *>(data), static_cast<std::streamsize>(len));
				return static_cast<bool>(std::cout);
			}, fP, tP);
		}
		else if (isListImgs)
		{
			st = ctx.extractImages(path, VLCPDF_IMG_FMT_LIST, [](const std::string &, const vlcpdf_ImageInfo &info, const unsigned char *, std::size_t) {
				std::cout << "page=" << info.page_number << " idx=" << info.image_index << " " << info.width << "x" << info.height
				          << " color=" << info.color_space << " enc=" << info.encoding << " obj=" << info.obj_num << "\n";
				return true;
			});
		}
		else
		{
			st = isDirectory(path) ? ctx.processDirectory(path, true) : ctx.processFile(path);
		}

		std::int64_t done = 0, withErrors = 0, withWarnings = 0;
		ctx.stats(done, withErrors, withWarnings);
		std::cerr << done << " file(s), " << withErrors << " with errors, " << withWarnings << " with warnings\n";

		if (st != VLCPDF_OK && st != VLCPDF_ERR_ENCRYPTED)
		{
			std::cerr << vlcpdf_StatusString(st) << ": " << ctx.lastError() << "\n";
			return (st == VLCPDF_ERR_FILE_ERRORS) ? 2 : EXIT_FAILURE;
		}
	}
	catch (const std::exception &e)
	{
		std::cerr << "error: " << e.what() << "\n";
		return EXIT_FAILURE;
	}

	return EXIT_SUCCESS;
}
