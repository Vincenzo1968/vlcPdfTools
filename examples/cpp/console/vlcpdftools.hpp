// vlcpdftools.hpp -- thin C++17 wrapper (header only) around the C API of libvlcpdftools.
//
// It only uses vlcpdftools.h: exceptions for fatal errors, RAII for the context and std::function
// for the callbacks. All strings are UTF-8 std::string. A callback returns true to continue,
// false to stop the processing (the C API then returns VLCPDF_ERR_CANCELLED).
// An exception thrown by a callback is caught, stops the processing and is rethrown by
// processFile()/processDirectory() (exceptions must never cross the C library).
#ifndef VLCPDFTOOLS_HPP
#define VLCPDFTOOLS_HPP

#include <cstddef>
#include <cstdint>
#include <exception>
#include <functional>
#include <stdexcept>
#include <string>
#include <utility>

#include "vlcpdftools.h"

namespace vlcpdf {

class Error : public std::runtime_error
{
public:
	Error(vlcpdf_Status status, const std::string &what) : std::runtime_error(what), status_(status) {}
	vlcpdf_Status status() const noexcept { return status_; }
private:
	vlcpdf_Status status_;
};

// One per process: initializes and releases the global state of the library (OpenSSL).
class Library
{
public:
	Library()
	{
		vlcpdf_Status st = vlcpdf_Init();
		if (st != VLCPDF_OK)
			throw Error(st, std::string("vlcpdf_Init: ") + vlcpdf_StatusString(st));
	}
	~Library() { vlcpdf_Shutdown(); }
	Library(const Library &) = delete;
	Library &operator=(const Library &) = delete;

	static std::string version() { return vlcpdf_GetVersion(); }
	static void versionNumbers(std::int32_t &major, std::int32_t &minor, std::int32_t &patch)
	{
		vlcpdf_GetVersionNumbers(&major, &minor, &patch);
	}
	static bool isCompatible(std::int32_t reqMajor, std::int32_t reqMinor = 0, std::int32_t reqPatch = 0)
	{
		return vlcpdf_IsCompatible(reqMajor, reqMinor, reqPatch) != 0;
	}
};

class Context
{
public:
	using PageTextFn  = std::function<bool(const std::string &file, int page, const std::string &text)>;
	using WordFoundFn = std::function<bool(const std::string &file, int page, const std::string &word)>;
	using ExtractedWordFn = std::function<bool(const std::string &file, const std::string &word, std::uint32_t count)>;
	using MessageFn   = std::function<void(vlcpdf_MessageLevel level, const std::string &file, const std::string &message)>;
	using FileStartFn = std::function<void(const std::string &file)>;
	using ObjectDataFn = std::function<bool(const std::string &file, int objNum, bool isStream, const unsigned char *data, std::size_t len)>;
	using QdfDataFn    = std::function<bool(const std::string &file, const unsigned char *data, std::size_t len)>;
	using ImageDataFn  = std::function<bool(const std::string &file, const vlcpdf_ImageInfo &info, const unsigned char *data, std::size_t len)>;

	Context() : ctx_(vlcpdf_CreateContext())
	{
		if (!ctx_)
			throw Error(VLCPDF_ERR_OUT_OF_MEMORY, "vlcpdf_CreateContext failed");
	}
	~Context() { vlcpdf_DestroyContext(ctx_); }
	Context(const Context &) = delete;
	Context &operator=(const Context &) = delete;

	// ---- options ---------------------------------------------------------------------------
	void setSearchWords(const std::string &words) { check(vlcpdf_SetSearchWords(ctx_, words.c_str())); }
	void setSearchSentence(const std::string &sentence) { check(vlcpdf_SetSearchSentence(ctx_, sentence.c_str())); }
	void setSentenceExactSpaces(bool on) { check(vlcpdf_SetOptionInt(ctx_, VLCPDF_OPT_SENTENCE_EXACT_SPACES, on ? 1 : 0)); }
	std::uint32_t lastMatchCount() const { return vlcpdf_GetLastMatchCount(ctx_); }
	void setPageRange(int first, int last)        { check(vlcpdf_SetPageRange(ctx_, first, last)); }
	void setSortGlyphsByRow(bool on)              { check(vlcpdf_SetOptionInt(ctx_, VLCPDF_OPT_SORT_GLYPHS, on ? 1 : 0)); }
	void setLayout(bool on)                       { check(vlcpdf_SetOptionInt(ctx_, VLCPDF_OPT_LAYOUT, on ? 1 : 0)); }
	void setDehyphenateMode(vlcpdf_DehyphenateMode mode) { check(vlcpdf_SetOptionInt(ctx_, VLCPDF_OPT_DEHYPHENATE, static_cast<int64_t>(mode))); }
	// VLCPDF_MATCH_WORD (default), VLCPDF_MATCH_PREFIX, VLCPDF_MATCH_SUFFIX or VLCPDF_MATCH_CONTAINS. With the partial
	// modes the word found callback receives the word of the text that matches, not the word searched.
	void setMatchMode(vlcpdf_MatchMode mode)       { check(vlcpdf_SetOptionInt(ctx_, VLCPDF_OPT_MATCH_MODE, static_cast<int64_t>(mode))); }

	// ---- callbacks (the std::function objects live as long as the Context) -----------------
	void onFileStart(FileStartFn fn) { fileStart_ = std::move(fn); vlcpdf_SetFileStartCallback(ctx_, fileStart_ ? &fileStartTramp : nullptr, this); }
	void onPageText(PageTextFn fn)   { pageText_ = std::move(fn);  vlcpdf_SetPageTextCallback(ctx_, pageText_ ? &pageTextTramp : nullptr, this); }
	void onWordFound(WordFoundFn fn) { wordFound_ = std::move(fn); vlcpdf_SetWordFoundCallback(ctx_, wordFound_ ? &wordFoundTramp : nullptr, this); }
	void onMessage(MessageFn fn)     { message_ = std::move(fn);   vlcpdf_SetMessageCallback(ctx_, message_ ? &messageTramp : nullptr, this); }

	// ---- processing: return the status of the C API (VLCPDF_OK, VLCPDF_ERR_FILE_ERRORS, ...) --
	vlcpdf_Status processFile(const std::string &path)                       { return run(vlcpdf_ProcessFile(ctx_, path.c_str())); }
	vlcpdf_Status processDirectory(const std::string &path, bool recursive)  { return run(vlcpdf_ProcessDirectory(ctx_, path.c_str(), recursive ? 1 : 0)); }
	vlcpdf_Status getObject(const std::string &path, int objNum, bool decodeStream, ObjectDataFn fn)
	{
		objectData_ = std::move(fn);
		return run(vlcpdf_GetObject(ctx_, path.c_str(), objNum, decodeStream ? 1 : 0, objectData_ ? &objectDataTramp : nullptr, this));
	}
	vlcpdf_Status exportQdf(const std::string &path, bool decodeStreams, QdfDataFn fn, int fromPage = 0, int toPage = 0)
	{
		if (fromPage > 0 || toPage > 0) setPageRange(fromPage, toPage);
		qdfData_ = std::move(fn);
		return run(vlcpdf_ExportQdf(ctx_, path.c_str(), decodeStreams ? 1 : 0, qdfData_ ? &qdfDataTramp : nullptr, this));
	}
	vlcpdf_Status extractWords(const std::string &path, vlcpdf_WordOrder order, ExtractedWordFn fn)
	{
		extractedWord_ = std::move(fn);
		return run(vlcpdf_ExtractWords(ctx_, path.c_str(), order, extractedWord_ ? &extractedWordTramp : nullptr, this));
	}
	vlcpdf_Status extractImages(const std::string &path, vlcpdf_ImageFormat format, ImageDataFn fn)
	{
		imageData_ = std::move(fn);
		return run(vlcpdf_ExtractImages(ctx_, path.c_str(), format, imageData_ ? &imageDataTramp : nullptr, this));
	}

	std::string getPdfInfo(const std::string &path)
	{
		char *raw = nullptr;
		check(vlcpdf_GetPdfInfo(ctx_, path.c_str(), &raw));
		std::string res = raw ? raw : "";
		vlcpdf_Free(raw);
		return res;
	}

	std::string lastError() const { return vlcpdf_GetLastError(ctx_); }

	void stats(std::int64_t &processed, std::int64_t &withErrors, std::int64_t &withWarnings) const
	{
		vlcpdf_GetStats(ctx_, &processed, &withErrors, &withWarnings);
	}

private:
	static Context *self(void *u) { return static_cast<Context *>(u); }
	static std::string str(const char *s) { return s ? std::string(s) : std::string(); }

	void check(vlcpdf_Status st)
	{
		if (st != VLCPDF_OK)
			throw Error(st, std::string(vlcpdf_StatusString(st)) + ": " + lastError());
	}

	vlcpdf_Status run(vlcpdf_Status st)
	{
		if (pending_)
		{
			std::exception_ptr e = pending_;
			pending_ = nullptr;
			std::rethrow_exception(e);
		}
		return st;
	}

	// The trampolines must not let exceptions escape into the C library.
	static void VLCPDF_CALL fileStartTramp(void *u, const char *file)
	{
		Context *c = self(u);
		try { c->fileStart_(str(file)); } catch (...) { c->pending_ = std::current_exception(); }
	}
	static int VLCPDF_CALL pageTextTramp(void *u, const char *file, std::int32_t page, const char *text, std::size_t len)
	{
		Context *c = self(u);
		try { return c->pageText_(str(file), page, std::string(text, len)) ? 0 : 1; }
		catch (...) { c->pending_ = std::current_exception(); return 1; }
	}
	static int VLCPDF_CALL wordFoundTramp(void *u, const char *file, std::int32_t page, const char *word)
	{
		Context *c = self(u);
		try { return c->wordFound_(str(file), page, str(word)) ? 0 : 1; }
		catch (...) { c->pending_ = std::current_exception(); return 1; }
	}
	static int VLCPDF_CALL objectDataTramp(void *u, const char *file, std::int32_t objNum, std::int32_t isStream, const unsigned char *data, std::size_t len)
	{
		Context *c = self(u);
		try { return c->objectData_(str(file), objNum, isStream != 0, data, len) ? 1 : 0; }
		catch (...) { c->pending_ = std::current_exception(); return 0; }
	}
	static int VLCPDF_CALL qdfDataTramp(void *u, const char *file, const unsigned char *data, std::size_t len)
	{
		Context *c = self(u);
		try { return c->qdfData_(str(file), data, len) ? 1 : 0; }
		catch (...) { c->pending_ = std::current_exception(); return 0; }
	}
	static void VLCPDF_CALL messageTramp(void *u, vlcpdf_MessageLevel level, const char *file, const char *msg)
	{
		Context *c = self(u);
		try { c->message_(level, str(file), str(msg)); } catch (...) { c->pending_ = std::current_exception(); }
	}

	vlcpdf_Context *ctx_;
	FileStartFn fileStart_;
	PageTextFn pageText_;
	WordFoundFn wordFound_;
	MessageFn message_;
	ObjectDataFn objectData_;
	static int VLCPDF_CALL imageDataTramp(void *u, const char *file, const vlcpdf_ImageInfo *info, const unsigned char *data, std::size_t len)
	{
		Context *c = self(u);
		try { return (info && c->imageData_(str(file), *info, data, len)) ? 1 : 0; }
		catch (...) { c->pending_ = std::current_exception(); return 0; }
	}
	QdfDataFn qdfData_;
	static int VLCPDF_CALL extractedWordTramp(void *u, const char *file, const char *word, std::uint32_t count)
	{
		Context *c = self(u);
		try { return c->extractedWord_(str(file), str(word), count) ? 0 : 1; }
		catch (...) { c->pending_ = std::current_exception(); return 1; }
	}
	ImageDataFn imageData_;
	ExtractedWordFn extractedWord_;
	std::exception_ptr pending_;
};

} // namespace vlcpdf

#endif // VLCPDFTOOLS_HPP
