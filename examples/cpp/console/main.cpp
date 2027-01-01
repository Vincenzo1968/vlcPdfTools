// C++17 example: text extraction and word search with libvlcpdftools (console only).
//
//   vlcpdftools-cpp <file.pdf | folder> [words]
//
// Without 'words' prints the text of every page; with 'words' (separated by spaces) prints where they
// are found. Standalone build with the installed library:
//   c++ -std=c++17 main.cpp $(pkg-config --cflags --libs vlcpdftools) -o vlcpdftools-cpp
#include <algorithm>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <iomanip>
#include <iostream>
#include <string>
#include <sys/stat.h>
#include <utility>
#include <vector>

#include "vlcpdftools.hpp"

// Computes character count and terminal display width for a UTF-8 word.
static void measureUtf8Word(const std::string &word, std::size_t &charLen, std::size_t &dispWidth)
{
	std::vector<wchar_t> wide(word.size() + 1, L'\0');
	std::size_t conv = std::mbstowcs(wide.data(), word.c_str(), wide.size());
	if (conv != static_cast<std::size_t>(-1))
	{
		charLen = conv;
#if !defined(_WIN64) && !defined(_WIN32)
		int w = ::wcswidth(wide.data(), conv);
		dispWidth = (w >= 0) ? static_cast<std::size_t>(w) : conv;
#else
		dispWidth = 0;
		for (std::size_t i = 0; i < conv; ++i)
		{
			wchar_t ch = wide[i];
			if ((ch >= 0x1100 && ch <= 0x115F) || (ch >= 0x2E80 && ch <= 0xA4CF) ||
				(ch >= 0xAC00 && ch <= 0xD7A3) || (ch >= 0xF900 && ch <= 0xFAFF) ||
				(ch >= 0xFE10 && ch <= 0xFE6F) || (ch >= 0xFF00 && ch <= 0xFF60) ||
				(ch >= 0xFFE0 && ch <= 0xFFE6))
				dispWidth += 2;
			else
				dispWidth += 1;
		}
#endif
	}
	else
	{
		charLen = word.size();
		dispWidth = word.size();
	}
}

static bool parsePositiveIntOpt(const std::string &arg, const std::string &prefix, int &outVal)
{
	std::string numStr = arg.substr(prefix.size());
	if (numStr.empty())
		return false;
	int val = 0;
	for (char c : numStr)
	{
		if (c < '0' || c > '9')
			return false;
		if (val > (INT_MAX - (c - '0')) / 10)
			return false;
		val = val * 10 + (c - '0');
	}
	if (val < 1)
		return false;
	outVal = val;
	return true;
}

// "MIN-MAX" with 1 <= MIN <= MAX.
static bool parseRangeOpt(const std::string &arg, const std::string &prefix, int &outMin, int &outMax)
{
	const std::string value = arg.substr(prefix.size());
	const std::size_t dash = value.find('-');
	int low = 0, high = 0;
	if (dash == std::string::npos || !parsePositiveIntOpt(value.substr(0, dash), "", low) ||
		!parsePositiveIntOpt(value.substr(dash + 1), "", high) || low > high)
		return false;
	outMin = low;
	outMax = high;
	return true;
}

static bool isDirectory(const std::string &path)
{
	struct stat st;
	return stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

int main(int argc, char **argv)
{
	std::setlocale(LC_ALL, "C.UTF-8");

	int minCount = 0;
	int minLength = 0;
	int maxCount = 0;
	int maxLength = 0;
	vlcpdf_WordOrder wordOrder = VLCPDF_WORD_ORDER_FREQ;
	std::vector<std::string> posArgs;

	for (int i = 1; i < argc; ++i)
	{
		std::string arg = argv[i];
		if (arg.rfind("-c=", 0) == 0 || arg.rfind("-c", 0) == 0)
		{
			const std::string pfx = (arg.rfind("-c=", 0) == 0) ? "-c=" : "-c";
			if (!parsePositiveIntOpt(arg, pfx, minCount))
			{
				std::cerr << "Error: option '-c' requires N or '=N' (positive integer >= 1)\n";
				return EXIT_FAILURE;
			}
			if (maxCount > 0)
			{
				std::cerr << "Error: '-c (--min-count)' and '--min-max-count' cannot be used together\n";
				return EXIT_FAILURE;
			}
		}
		else if (arg.rfind("--min-count=", 0) == 0)
		{
			if (!parsePositiveIntOpt(arg, "--min-count=", minCount))
			{
				std::cerr << "Error: option '--min-count' requires '=N' (positive integer >= 1)\n";
				return EXIT_FAILURE;
			}
			if (maxCount > 0)
			{
				std::cerr << "Error: '-c (--min-count)' and '--min-max-count' cannot be used together\n";
				return EXIT_FAILURE;
			}
		}
		else if (arg.rfind("-l=", 0) == 0 || arg.rfind("-l", 0) == 0)
		{
			const std::string pfx = (arg.rfind("-l=", 0) == 0) ? "-l=" : "-l";
			if (!parsePositiveIntOpt(arg, pfx, minLength))
			{
				std::cerr << "Error: option '-l' requires N or '=N' (positive integer >= 1)\n";
				return EXIT_FAILURE;
			}
			if (maxLength > 0)
			{
				std::cerr << "Error: '-l (--min-length)' and '--min-max-length' cannot be used together\n";
				return EXIT_FAILURE;
			}
		}
		else if (arg.rfind("--min-length=", 0) == 0)
		{
			if (!parsePositiveIntOpt(arg, "--min-length=", minLength))
			{
				std::cerr << "Error: option '--min-length' requires '=N' (positive integer >= 1)\n";
				return EXIT_FAILURE;
			}
			if (maxLength > 0)
			{
				std::cerr << "Error: '-l (--min-length)' and '--min-max-length' cannot be used together\n";
				return EXIT_FAILURE;
			}
		}
		else if (arg.rfind("--min-max-count=", 0) == 0)
		{
			const bool onlyMin = (minCount > 0 && maxCount == 0);
			if (!parseRangeOpt(arg, "--min-max-count=", minCount, maxCount))
			{
				std::cerr << "Error: option '--min-max-count' requires '=MIN-MAX' (1 <= MIN <= MAX)\n";
				return EXIT_FAILURE;
			}
			if (onlyMin)
			{
				std::cerr << "Error: '-c (--min-count)' and '--min-max-count' cannot be used together\n";
				return EXIT_FAILURE;
			}
		}
		else if (arg.rfind("--min-max-length=", 0) == 0)
		{
			const bool onlyMin = (minLength > 0 && maxLength == 0);
			if (!parseRangeOpt(arg, "--min-max-length=", minLength, maxLength))
			{
				std::cerr << "Error: option '--min-max-length' requires '=MIN-MAX' (1 <= MIN <= MAX)\n";
				return EXIT_FAILURE;
			}
			if (onlyMin)
			{
				std::cerr << "Error: '-l (--min-length)' and '--min-max-length' cannot be used together\n";
				return EXIT_FAILURE;
			}
		}
		else if (arg == "--word-order=freq")
		{
			wordOrder = VLCPDF_WORD_ORDER_FREQ;
		}
		else if (arg == "--word-order=alpha")
		{
			wordOrder = VLCPDF_WORD_ORDER_ALPHA;
		}
		else
		{
			posArgs.push_back(arg);
		}
	}

	if (posArgs.empty() || posArgs.size() > 4)
	{
		std::cerr << "usage: " << argv[0] << " <file.pdf | folder> [words | --info | --show-object=N | --qdf [fromPage [toPage]] | --list-images | --extractwordsfrom [-c=N | --min-max-count=MIN-MAX] [-l=N | --min-max-length=MIN-MAX] [--word-order=freq|alpha]]\n";
		return EXIT_FAILURE;
	}

	const std::string path = posArgs[0];
	const std::string arg2 = (posArgs.size() >= 2) ? posArgs[1] : "";
	const bool isShowObj = (arg2.rfind("--show-object=", 0) == 0);
	const bool isQdf = (arg2 == "--qdf");
	const bool isInfo = (arg2 == "--info");
	const bool isListImgs = (arg2 == "--list-images");
	const bool isExtractWords = (arg2 == "--extractwordsfrom");
	const std::string words = (!isShowObj && !isQdf && !isInfo && !isListImgs && !isExtractWords) ? arg2 : "";

	if ((minCount > 0 || minLength > 0) && !isExtractWords)
	{
		std::cerr << "Error: word count and length filters can only be used together with '--extractwordsfrom'\n";
		return EXIT_FAILURE;
	}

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

		if (!words.empty())
		{
			ctx.setSearchWords(words);
			ctx.onWordFound([&ctx](const std::string &, int page, const std::string &word)
			{
				std::uint32_t n = ctx.lastMatchCount();
				std::cout << "\xE2\x80\x8E  '" << word << "' found on page " << page << " (" << n << (n == 1 ? " occurrence" : " occurrences") << ")\n";
				return true;
			});
		}
		else if (!isInfo && !isShowObj && !isQdf && !isListImgs && !isExtractWords)
		{
			ctx.onPageText([](const std::string &, int page, const std::string &text)
			{
				std::cout << "--- page " << page << " ---\n" << text << "\n";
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
			int fP = (posArgs.size() >= 3) ? std::stoi(posArgs[2]) : 0, tP = (posArgs.size() >= 4) ? std::stoi(posArgs[3]) : 0;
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
		else if (isExtractWords)
		{
			struct WordRow { std::string word; std::uint32_t count; std::size_t dispWidth; };
			std::vector<WordRow> rows;
			std::size_t maxWordW = 15;
			std::size_t maxCountW = 6;

			st = ctx.extractWords(path, wordOrder, [&](const std::string &, const std::string &w, std::uint32_t cnt) {
				if (minCount > 0 && cnt < static_cast<std::uint32_t>(minCount))
					return true;
				if (maxCount > 0 && cnt > static_cast<std::uint32_t>(maxCount))
					return true;
				std::size_t charLen = 0, dispW = 0;
				measureUtf8Word(w, charLen, dispW);
				if (minLength > 0 && charLen < static_cast<std::size_t>(minLength))
					return true;
				if (maxLength > 0 && charLen > static_cast<std::size_t>(maxLength))
					return true;
				maxWordW = std::max(maxWordW, dispW);
				maxCountW = std::max(maxCountW, std::to_string(cnt).size());
				rows.push_back({w, cnt, dispW});
				return true;
			});

			if (st == VLCPDF_OK || st == VLCPDF_ERR_FILE_ERRORS)
			{
				std::size_t tableW = maxWordW + 3 + maxCountW + 2;
				std::size_t titleLen = 22 + path.size();
				std::size_t bannerW = std::max(tableW, titleLen);
				std::cout << std::string(bannerW, '=') << "\n";
				std::cout << "EXTRACTED WORDS FROM: " << path << "\n";
				std::cout << std::string(bannerW, '=') << "\n";
				std::cout << std::left << std::setw(static_cast<int>(maxWordW)) << "WORD"
				          << " | " << std::right << std::setw(static_cast<int>(maxCountW)) << "COUNT" << " |\n";
				std::cout << std::string(tableW, '-') << "\n";
				for (const auto &r : rows)
				{
					std::size_t pad = (maxWordW > r.dispWidth) ? (maxWordW - r.dispWidth) : 0;
					std::cout << r.word << std::string(pad, ' ')
					          << " | " << std::right << std::setw(static_cast<int>(maxCountW)) << r.count << " |\n";
				}
				std::cout << std::string(tableW, '=') << "\n";
			}
		}
		else
		{
			st = isDirectory(path) ? ctx.processDirectory(path, true) : ctx.processFile(path);
		}

		if (!isInfo && !isShowObj && !isQdf && !isListImgs && !isExtractWords)
		{
			std::int64_t done = 0, withErrors = 0, withWarnings = 0;
			ctx.stats(done, withErrors, withWarnings);
			std::cerr << done << " file(s), " << withErrors << " with errors, " << withWarnings << " with warnings\n";
		}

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
