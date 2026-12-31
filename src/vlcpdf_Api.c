/*
Copyright (C) 2013-2026 Vincenzo Lo Cicero

Author: Vincenzo Lo Cicero.
e-mail: vincenzolocicero68@gmail.com

This file is part of vlcpdftools.

vlcpdftools is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any side version.

vlcpdftools is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty
MERCHANTABILITY or FITNESS FOR PARTICULAR PURPOSE. See the
GNU General Public License for details.

You should have received a copy of the GNU General Public License
along with vlcpdftools. If not, see <http://www.gnu.org/licenses/>.
*/

// Implementation of the public API (see vlcpdftools.h).
//
// NOTE (stage 3b, step 2): page text, found words, and the beginning of each file are
// output via callbacks. The message callback is not yet connected (step 3).

#include <sys/stat.h>

#include "vlcpdf_Internal.h"
#include "vlcpdf_Utils.h"
#include "vlc_Crypt.h"
#include "vlc_Parser.h"
#include "vlc_Scanner.h"
#include "vlc_UnicodeNFC.h"
#include "vlc_PdfExtras.h"

#ifndef VERSION
#define VERSION "0.0.0"
#endif

struct vlcpdf_Context
{
	Params params;

	vlcpdf_PasswordCallback pfnPassword;
	void *pPasswordUser;

	char szLastError[512];
};

static void FreeWordsToSearch(Params *pParams);
static int PasswordAdapter(void *pUser, const char *pdf_filename, const char *error_msg, char *out_password, size_t max_len, size_t *out_len);
static int Utf8ToWide(const char *s, wchar_t *out, int cap);
static vlcpdf_Status RunParse(vlcpdf_Context *ctx, FilesList *pList, int bSingleFile);

/* ------------------------------------------------------------------------ */

const char *VLCPDF_CALL vlcpdf_GetVersion(void)
{
	return VERSION;
}

void VLCPDF_CALL vlcpdf_GetVersionNumbers(int32_t *major, int32_t *minor, int32_t *patch)
{
	if (NULL != major)
		*major = VLCPDF_VERSION_MAJOR;
	if (NULL != minor)
		*minor = VLCPDF_VERSION_MINOR;
	if (NULL != patch)
		*patch = VLCPDF_VERSION_PATCH;
}

int32_t VLCPDF_CALL vlcpdf_IsCompatible(int32_t req_major, int32_t req_minor, int32_t req_patch)
{
	if (VLCPDF_VERSION_MAJOR != req_major)
		return 0;
	if (VLCPDF_VERSION_MINOR > req_minor)
		return 1;
	if (VLCPDF_VERSION_MINOR < req_minor)
		return 0;
	return (VLCPDF_VERSION_PATCH >= req_patch) ? 1 : 0;
}

const char *VLCPDF_CALL vlcpdf_StatusString(vlcpdf_Status status)
{
	switch (status)
	{
	case VLCPDF_OK:
		return "OK";
	case VLCPDF_ERR_INVALID_ARGUMENT:
		return "invalid argument";
	case VLCPDF_ERR_OUT_OF_MEMORY:
		return "out of memory";
	case VLCPDF_ERR_FILE_OPEN:
		return "cannot open file";
	case VLCPDF_ERR_NOT_A_PDF:
		return "not a PDF file";
	case VLCPDF_ERR_CORRUPTED:
		return "corrupted PDF structure";
	case VLCPDF_ERR_ENCRYPTED:
		return "encrypted PDF: password missing or wrong";
	case VLCPDF_ERR_UNSUPPORTED:
		return "unsupported feature";
	case VLCPDF_ERR_CANCELLED:
		return "cancelled by callback";
	case VLCPDF_ERR_FILE_ERRORS:
		return "processed, but with errors on one or more files";
	case VLCPDF_ERR_INTERNAL:
		return "internal error";
	default:
		return "unknown status";
	}
}

const char *VLCPDF_CALL vlcpdf_GetLastError(const vlcpdf_Context *ctx)
{
	if (NULL == ctx)
		return "";
	return ctx->szLastError;
}

/* ------------------------------------------------------------------------ */

vlcpdf_Status VLCPDF_CALL vlcpdf_Init(void)
{
	if (!PdfCryptoInitialize())
		return VLCPDF_ERR_INTERNAL;
	return VLCPDF_OK;
}

void VLCPDF_CALL vlcpdf_Shutdown(void)
{
	PdfCryptoShutdown();
}

/* ------------------------------------------------------------------------ */

static void FreeWordsToSearch(Params *pParams)
{
	int i;

	if (NULL == pParams->pWordsToSearchArray)
		return;

	for (i = 0; i < pParams->countWordsToSearch; i++)
		free(pParams->pWordsToSearchArray[i]);

	free(pParams->pWordsToSearchArray);
	pParams->pWordsToSearchArray = NULL;
	pParams->countWordsToSearch = 0;
}

static void FreeSentenceToSearch(Params *pParams)
{
	if (NULL != pParams->pSentenceToSearch)
	{
		free(pParams->pSentenceToSearch);
		pParams->pSentenceToSearch = NULL;
	}
	pParams->nSentenceToSearchLen = 0;
}

vlcpdf_Context *VLCPDF_CALL vlcpdf_CreateContext(void)
{
	vlcpdf_Context *ctx = (vlcpdf_Context *)calloc(1, sizeof(vlcpdf_Context));
	if (NULL == ctx)
		return NULL;

	// Same initial values as the command-line program (main.c).
	ctx->params.countWordsToSearch = 0;
	ctx->params.pWordsToSearchArray = NULL;
	ctx->params.bOptVersionOrHelp = 0;
	ctx->params.szPath[0] = '\0';
	ctx->params.szFilePdf[0] = '\0';
	ctx->params.fromPage = 0;
	ctx->params.toPage = 0;
	ctx->params.bNoSubDirs = 0;
	ctx->params.nSortGlyphs = SORT_GLYPHS_BY_APPEARANCE;
	ctx->params.bLayout = 0;
	ctx->params.nDehyphenateMode = VLCPDF_DEHYPHENATE_NONE;
	ctx->params.pHeldPageText = NULL;
	ctx->params.nHeldPageLen = 0;
	ctx->params.nHeldPage = 0;
	ctx->params.bPageStartDeferred = 0;
	ctx->params.pHeldSearchPrefix = NULL;
	ctx->params.nHeldSearchPage = 0;
	ctx->params.bHeldSearchDeferred = 0;
	tstInit(&(ctx->params.heldSearchTST));
	ctx->params.pHeldPageWordPosMap = NULL;
	ctx->params.nHeldPageTokenIndex = 0;
	ctx->params.pHeldSearchPageText = NULL;
	ctx->params.nHeldSearchPageTextLen = 0;
	ctx->params.pHeldSearchPageGlyphBBoxes = NULL;
	ctx->params.nHeldSearchPageGlyphBBoxes = 0;
	ctx->params.nHeldSearchPageGlyphBBoxesCap = 0;
	ctx->params.pHeldSearchNormText = NULL;
	ctx->params.nHeldSearchNormTextLen = 0;
	ctx->params.szOutputFile[0] = '\0';
	ctx->params.fpOutput = NULL;
	ctx->params.fpErrors = NULL; // The log file, if needed, belongs to the caller (message callback)

	checkEndianness(&(ctx->params));

	return ctx;
}

void VLCPDF_CALL vlcpdf_DestroyContext(vlcpdf_Context *ctx)
{
	if (NULL == ctx)
		return;

	FreeWordsToSearch(&(ctx->params));
	FreeSentenceToSearch(&(ctx->params));
	free(ctx->params.pPageGlyphBBoxes);

	free(ctx);
}

// Callback ----------------------------------------------------------------------------------------------

void VLCPDF_CALL vlcpdf_SetPageTextCallback(vlcpdf_Context *ctx, vlcpdf_PageTextCallback cb, void *user_data)
{
	if (NULL == ctx)
		return;
	ctx->params.pfnPageText = cb;
	ctx->params.pPageTextUser = user_data;
}

void VLCPDF_CALL vlcpdf_SetWordFoundCallback(vlcpdf_Context *ctx, vlcpdf_WordFoundCallback cb, void *user_data)
{
	if (NULL == ctx)
		return;
	ctx->params.pfnWordFound = cb;
	ctx->params.pWordFoundUser = user_data;
}

void VLCPDF_CALL vlcpdf_SetPageStartCallback(vlcpdf_Context *ctx, vlcpdf_PageStartCallback cb, void *user_data)
{
	if (NULL == ctx)
		return;
	ctx->params.pfnPageStart = cb;
	ctx->params.pPageStartUser = user_data;
}

void VLCPDF_CALL vlcpdf_SetFileStartCallback(vlcpdf_Context *ctx, vlcpdf_FileStartCallback cb, void *user_data)
{
	if (NULL == ctx)
		return;
	ctx->params.pfnFileStart = cb;
	ctx->params.pFileStartUser = user_data;
}

void VLCPDF_CALL vlcpdf_SetMessageCallback(vlcpdf_Context *ctx, vlcpdf_MessageCallback cb, void *user_data)
{
	if (NULL == ctx)
		return;
	ctx->params.pfnMessage = cb;
	ctx->params.pMessageUser = user_data;
}

// Adapter: from the internal callback (pUser = context) to the public one.
static int PasswordAdapter(void *pUser, const char *pdf_filename, const char *error_msg,
						   char *out_password, size_t max_len, size_t *out_len)
{
	vlcpdf_Context *ctx = (vlcpdf_Context *)pUser;

	if (NULL == ctx || NULL == ctx->pfnPassword)
		return 0;

	return ctx->pfnPassword(ctx->pPasswordUser, pdf_filename, error_msg, out_password, max_len, out_len);
}

void VLCPDF_CALL vlcpdf_SetPasswordCallback(vlcpdf_Context *ctx, vlcpdf_PasswordCallback cb, void *user_data)
{
	if (NULL == ctx)
		return;
	ctx->pfnPassword = cb;
	ctx->pPasswordUser = user_data;
	SetOnUserPasswordCallback(&(ctx->params), (NULL != cb) ? PasswordAdapter : NULL, ctx);
}

/* ------------------------------------------------------------------------ */
/* Options                                                                 */
/* ------------------------------------------------------------------------ */

// Decodes UTF-8 to wchar_t without depending on the process locale (the library does not call setlocale).
// Returns the number of wchar_t characters written, or -1 if the sequence is invalid or does not fit within 'cap'.
static int Utf8ToWide(const char *s, wchar_t *out, int cap)
{
	const unsigned char *p = (const unsigned char *)s;
	int n = 0;

	while (*p)
	{
		uint32_t cp;
		int extra;

		if (*p < 0x80)
		{
			cp = *p;
			extra = 0;
		}
		else if ((*p & 0xE0) == 0xC0)
		{
			cp = *p & 0x1F;
			extra = 1;
		}
		else if ((*p & 0xF0) == 0xE0)
		{
			cp = *p & 0x0F;
			extra = 2;
		}
		else if ((*p & 0xF8) == 0xF0)
		{
			cp = *p & 0x07;
			extra = 3;
		}
		else
			return -1;
		p++;

		while (extra-- > 0)
		{
			if ((*p & 0xC0) != 0x80)
				return -1;
			cp = (cp << 6) | (*p & 0x3F);
			p++;
		}

		if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
			return -1;

#if defined(_WIN32) || defined(_WIN64)
		if (cp >= 0x10000) // wchar_t to 16 bit: surrogate couple
		{
			if (n + 2 > cap)
				return -1;
			cp -= 0x10000;
			out[n++] = (wchar_t)(0xD800 + (cp >> 10));
			out[n++] = (wchar_t)(0xDC00 + (cp & 0x3FF));
			continue;
		}
#endif

		if (n + 1 > cap)
			return -1;
		out[n++] = (wchar_t)cp;
	}

	out[n] = L'\0';
	return n;
}

vlcpdf_Status VLCPDF_CALL vlcpdf_SetSearchWords(vlcpdf_Context *ctx, const char *utf8_words)
{
	if (NULL == ctx)
		return VLCPDF_ERR_INVALID_ARGUMENT;

	FreeWordsToSearch(&(ctx->params));
	FreeSentenceToSearch(&(ctx->params));
	ctx->params.szWordsToSearch[0] = L'\0';

	if (NULL == utf8_words || '\0' == utf8_words[0])
		return VLCPDF_OK;

	if (Utf8ToWide(utf8_words, ctx->params.szWordsToSearch, MAX_LEN_STR) < 0)
	{
		snprintf(ctx->szLastError, sizeof(ctx->szLastError), "search words: invalid UTF-8 or text too long");
		return VLCPDF_ERR_INVALID_ARGUMENT;
	}

	// The array of words must be allocated beforehand (mySplitWords populates it), just as the command-line program does.
	ctx->params.pWordsToSearchArray = (wchar_t **)calloc(MAX_WORDS_TO_SEARCH, sizeof(wchar_t *));
	if (NULL == ctx->params.pWordsToSearchArray)
		return VLCPDF_ERR_OUT_OF_MEMORY;
	ctx->params.countWordsToSearch = 0;

	if (!mySplitWords(&(ctx->params), ctx->params.szWordsToSearch))
	{
		FreeWordsToSearch(&(ctx->params));
		snprintf(ctx->szLastError, sizeof(ctx->szLastError), "search words: cannot split the query");
		return VLCPDF_ERR_INVALID_ARGUMENT;
	}

	return VLCPDF_OK;
}

vlcpdf_Status VLCPDF_CALL vlcpdf_SetSearchSentence(vlcpdf_Context *ctx, const char *utf8_sentence)
{
	size_t byteLen;
	wchar_t *pWide = NULL;
	wchar_t *pNorm = NULL;
	size_t normLen = 0;
	int wideLen;

	if (NULL == ctx)
		return VLCPDF_ERR_INVALID_ARGUMENT;

	FreeWordsToSearch(&(ctx->params));
	FreeSentenceToSearch(&(ctx->params));
	ctx->params.szWordsToSearch[0] = L'\0';

	if (NULL == utf8_sentence || '\0' == utf8_sentence[0])
		return VLCPDF_OK;

	byteLen = strlen(utf8_sentence);
	pWide = (wchar_t *)calloc(byteLen + 2, sizeof(wchar_t));
	if (NULL == pWide)
		return VLCPDF_ERR_OUT_OF_MEMORY;

	wideLen = Utf8ToWide(utf8_sentence, pWide, (int)byteLen + 1);
	if (wideLen < 0)
	{
		free(pWide);
		snprintf(ctx->szLastError, sizeof(ctx->szLastError), "search sentence: invalid UTF-8 string");
		return VLCPDF_ERR_INVALID_ARGUMENT;
	}

	if (MY_UNICODE_NFC_OK != myUnicodeNFC_Normalize(pWide, (size_t)wideLen, &pNorm, &normLen) || NULL == pNorm)
	{
		free(pWide);
		snprintf(ctx->szLastError, sizeof(ctx->szLastError), "search sentence: NFC normalization failed");
		return VLCPDF_ERR_OUT_OF_MEMORY;
	}

	free(pWide);
	ctx->params.pSentenceToSearch = pNorm;
	ctx->params.nSentenceToSearchLen = normLen;
	return VLCPDF_OK;
}

uint32_t VLCPDF_CALL vlcpdf_GetLastMatchCount(const vlcpdf_Context *ctx)
{
	if (NULL == ctx)
		return 0;
	return ctx->params.nLastMatchCount;
}

vlcpdf_Status VLCPDF_CALL vlcpdf_SetPageRange(vlcpdf_Context *ctx, int32_t first, int32_t last)
{
	if (NULL == ctx)
		return VLCPDF_ERR_INVALID_ARGUMENT;

	if (first > 0 && last > 0 && first > last)
	{
		snprintf(ctx->szLastError, sizeof(ctx->szLastError), "page range: first page greater than last page");
		return VLCPDF_ERR_INVALID_ARGUMENT;
	}

	ctx->params.fromPage = (first > 0) ? first : 0;
	ctx->params.toPage = (last > 0) ? last : 0;

	return VLCPDF_OK;
}

vlcpdf_Status VLCPDF_CALL vlcpdf_SetOptionInt(vlcpdf_Context *ctx, vlcpdf_Option option, int64_t value)
{
	if (NULL == ctx)
		return VLCPDF_ERR_INVALID_ARGUMENT;

	switch (option)
	{
	case VLCPDF_OPT_SORT_GLYPHS:
		ctx->params.nSortGlyphs = value ? SORT_GLYPHS_BY_ROW : SORT_GLYPHS_BY_APPEARANCE;
		return VLCPDF_OK;
	case VLCPDF_OPT_LAYOUT:
		if (value && ctx->params.nDehyphenateMode != VLCPDF_DEHYPHENATE_NONE)
		{
			snprintf(ctx->szLastError, sizeof(ctx->szLastError), "layout and dehyphenate options cannot be combined");
			return VLCPDF_ERR_INVALID_ARGUMENT;
		}
		ctx->params.bLayout = value ? 1 : 0;
		return VLCPDF_OK;
	case VLCPDF_OPT_DEHYPHENATE:
		if (value < VLCPDF_DEHYPHENATE_NONE || value > VLCPDF_DEHYPHENATE_ALL)
		{
			snprintf(ctx->szLastError, sizeof(ctx->szLastError), "invalid dehyphenate mode %lld", (long long)value);
			return VLCPDF_ERR_INVALID_ARGUMENT;
		}
		if (value != VLCPDF_DEHYPHENATE_NONE && ctx->params.bLayout)
		{
			snprintf(ctx->szLastError, sizeof(ctx->szLastError), "dehyphenate and layout options cannot be combined");
			return VLCPDF_ERR_INVALID_ARGUMENT;
		}
		ctx->params.nDehyphenateMode = (int)value;
		return VLCPDF_OK;
	case VLCPDF_OPT_SHOW_ERRORS:
		ctx->params.bShowErrors = value ? 1 : 0;
		return VLCPDF_OK;
	case VLCPDF_OPT_SHOW_WARNINGS:
		ctx->params.bShowWarnings = value ? 1 : 0;
		return VLCPDF_OK;
	case VLCPDF_OPT_MATCH_MODE:
		if (value < VLCPDF_MATCH_WORD || value > VLCPDF_MATCH_CONTAINS)
		{
			snprintf(ctx->szLastError, sizeof(ctx->szLastError), "invalid match mode %lld", (long long)value);
			return VLCPDF_ERR_INVALID_ARGUMENT;
		}
		ctx->params.nMatchMode = (int)value;
		return VLCPDF_OK;
	case VLCPDF_OPT_SENTENCE_EXACT_SPACES:
		ctx->params.bSentenceExactSpaces = value ? 1 : 0;
		return VLCPDF_OK;
	default:
		snprintf(ctx->szLastError, sizeof(ctx->szLastError), "unknown option %d", (int)option);
		return VLCPDF_ERR_INVALID_ARGUMENT;
	}
}

/* ------------------------------------------------------------------------ */
/* Processing                                                              */
/* ------------------------------------------------------------------------ */

// List with a single file (same logic as main.c: on Linux, name and directory are separate).
static FilesList *MakeSingleFileList(const char *path)
{
	FilesList *pList = (FilesList *)malloc(sizeof(FilesList));
	if (NULL == pList)
		return NULL;

	pList->next = NULL;

#if !defined(_WIN64) && !defined(_WIN32)
	{
		const char *pSlash = strrchr(path, '/');

		if (NULL == pSlash)
		{
			// Name without a folder: Parse constructs "folder/name", so you need "./name" (using "" would result in "/name").
			strcpy(pList->myPathName, ".");
			strcpy(pList->myFileName, path);
		}
		else
		{
			size_t dirLen = (size_t)(pSlash - path);
			memcpy(pList->myPathName, path, dirLen);
			pList->myPathName[dirLen] = '\0';
			strcpy(pList->myFileName, pSlash + 1);
		}
	}
#else
	strcpy(pList->myFileName, path);
#endif

	return pList;
}

static vlcpdf_Status RunParse(vlcpdf_Context *ctx, FilesList *pList, int bSingleFile)
{
	vlcpdf_Status st = VLCPDF_OK;

	ctx->params.nTotFilesProcessed = 0;
	ctx->params.nTotFilesWithErrors = 0;
	ctx->params.nTotFilesWithWarnings = 0;
	ctx->params.nTotFilesSkippedForPassword = 0;
	ctx->params.bCancelRequested = 0;
	ctx->szLastError[0] = '\0';

	if (!Parse(&(ctx->params), pList))
	{
		st = VLCPDF_ERR_FILE_ERRORS;
		snprintf(ctx->szLastError, sizeof(ctx->szLastError), "one or more files could not be processed");
	}

	// One file skipped because it was encrypted (password missing/incorrect/cancelled): specific status.
	if (VLCPDF_OK == st && 1 == bSingleFile && ctx->params.nTotFilesSkippedForPassword > 0)
	{
		st = VLCPDF_ERR_ENCRYPTED;
		snprintf(ctx->szLastError, sizeof(ctx->szLastError), "encrypted file skipped: password missing, wrong or request cancelled");
	}

	if (ctx->params.bCancelRequested)
	{
		st = VLCPDF_ERR_CANCELLED;
		snprintf(ctx->szLastError, sizeof(ctx->szLastError), "cancelled by a callback");
	}

	return st;
}

vlcpdf_Status VLCPDF_CALL vlcpdf_ProcessFile(vlcpdf_Context *ctx, const char *utf8_path)
{
	FilesList *pList;
	vlcpdf_Status st;

	if (NULL == ctx || NULL == utf8_path || '\0' == utf8_path[0] || strlen(utf8_path) >= MAX_LEN_STR)
		return VLCPDF_ERR_INVALID_ARGUMENT;

	strcpy(ctx->params.szFilePdf, utf8_path);
	ctx->params.szPath[0] = '\0';

	pList = MakeSingleFileList(utf8_path);
	if (NULL == pList)
		return VLCPDF_ERR_OUT_OF_MEMORY;

	st = RunParse(ctx, pList, 1);

	freeFilesList(pList);

	return st;
}

vlcpdf_Status VLCPDF_CALL vlcpdf_ProcessDirectory(vlcpdf_Context *ctx, const char *utf8_dir, int32_t recursive)
{
	FilesList *pList = NULL;
	vlcpdf_Status st;
	int bIsDir;

	if (NULL == ctx || NULL == utf8_dir || '\0' == utf8_dir[0] || strlen(utf8_dir) >= MAX_LEN_STR)
		return VLCPDF_ERR_INVALID_ARGUMENT;

	strcpy(ctx->params.szPath, utf8_dir);
	ctx->params.szFilePdf[0] = '\0';
	ctx->params.bNoSubDirs = recursive ? 0 : 1;

#if !defined(_WIN64) && !defined(_WIN32)
	{
		struct stat entryInfo;

		if (lstat(utf8_dir, &entryInfo) != 0)
		{
			snprintf(ctx->szLastError, sizeof(ctx->szLastError), "cannot access '%s'", utf8_dir);
			return VLCPDF_ERR_FILE_OPEN;
		}
		bIsDir = S_ISDIR(entryInfo.st_mode);
		if (!bIsDir && !S_ISREG(entryInfo.st_mode))
			return VLCPDF_ERR_INVALID_ARGUMENT;
	}
#else
	{
		DWORD attr = GetFileAttributesA(utf8_dir);

		if (INVALID_FILE_ATTRIBUTES == attr)
		{
			snprintf(ctx->szLastError, sizeof(ctx->szLastError), "cannot access '%s'", utf8_dir);
			return VLCPDF_ERR_FILE_OPEN;
		}
		bIsDir = (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
	}
#endif

	if (bIsDir)
	{
		pList = getFilesRecursive(&(ctx->params), ctx->params.szPath, (int)strlen(utf8_dir), ctx->params.bNoSubDirs, NULL);
		if (NULL == pList)
		{
			snprintf(ctx->szLastError, sizeof(ctx->szLastError), "cannot build the file list of '%s'", utf8_dir);
			return VLCPDF_ERR_FILE_OPEN;
		}
	}
	else
	{
		pList = MakeSingleFileList(utf8_dir);
		if (NULL == pList)
			return VLCPDF_ERR_OUT_OF_MEMORY;
	}

	st = RunParse(ctx, pList, !bIsDir);

	freeFilesList(pList);

	return st;
}

void VLCPDF_CALL vlcpdf_GetStats(const vlcpdf_Context *ctx,
								 int64_t *files_processed,
								 int64_t *files_with_errors,
								 int64_t *files_with_warnings)
{
	if (NULL != files_processed)
		*files_processed = (NULL != ctx) ? ctx->params.nTotFilesProcessed : 0;
	if (NULL != files_with_errors)
		*files_with_errors = (NULL != ctx) ? ctx->params.nTotFilesWithErrors : 0;
	if (NULL != files_with_warnings)
		*files_with_warnings = (NULL != ctx) ? ctx->params.nTotFilesWithWarnings : 0;
}

/* Copies into lastError the reason of the last failure recorded by the parser (pParams->szError), without the
 * "ERROR xxx: " prefix and the trailing newline; returns 0 if there is nothing meaningful to copy. */
static int CopyParserReason(vlcpdf_Context *ctx)
{
	const char *p = ctx->params.szError;
	char *colon;

	if ('\0' == p[0] || 0 != strncmp(p, "ERROR", 5))
		return 0;
	colon = strstr(p, ": ");
	if (NULL != colon)
		p = colon + 2;
	snprintf(ctx->szLastError, sizeof(ctx->szLastError), "%.500s", p);
	{
		size_t n = strlen(ctx->szLastError);
		while (n > 0 && ('\n' == ctx->szLastError[n - 1] || '\r' == ctx->szLastError[n - 1] || ' ' == ctx->szLastError[n - 1]))
			ctx->szLastError[--n] = '\0';
	}
	return '\0' != ctx->szLastError[0];
}

vlcpdf_Status VLCPDF_CALL vlcpdf_GetObject(vlcpdf_Context *ctx,
										   const char *utf8_path,
										   int32_t obj_num,
										   int32_t decode_stream,
										   vlcpdf_ObjectDataCallback cb,
										   void *user_data)
{
	if (NULL == ctx || NULL == utf8_path || '\0' == utf8_path[0] || strlen(utf8_path) >= MAX_LEN_STR || obj_num < 1 || NULL == cb)
		return VLCPDF_ERR_INVALID_ARGUMENT;

	ctx->params.bCancelRequested = 0;
	ctx->szLastError[0] = '\0';
	ctx->params.szError[0] = '\0';

	if (!ParseSingleObject(&(ctx->params), utf8_path, obj_num, decode_stream ? 1 : 0, cb, user_data))
	{
		if (ctx->params.bCancelRequested)
		{
			snprintf(ctx->szLastError, sizeof(ctx->szLastError), "cancelled by a callback");
			return VLCPDF_ERR_CANCELLED;
		}
		if (ctx->params.isEncrypted)
		{
			snprintf(ctx->szLastError, sizeof(ctx->szLastError), "encrypted file skipped: password missing, wrong or request cancelled");
			return VLCPDF_ERR_ENCRYPTED;
		}
		if (!CopyParserReason(ctx))
			snprintf(ctx->szLastError, sizeof(ctx->szLastError), "cannot extract object %d from '%s'", obj_num, utf8_path);
		return VLCPDF_ERR_FILE_ERRORS;
	}

	return VLCPDF_OK;
}

vlcpdf_Status VLCPDF_CALL vlcpdf_ExportQdf(vlcpdf_Context *ctx,
										   const char *utf8_path,
										   int32_t decode_streams,
										   vlcpdf_QdfDataCallback cb,
										   void *user_data)
{
	if (NULL == ctx || NULL == utf8_path || '\0' == utf8_path[0] || strlen(utf8_path) >= MAX_LEN_STR || NULL == cb)
		return VLCPDF_ERR_INVALID_ARGUMENT;

	ctx->params.bCancelRequested = 0;
	ctx->szLastError[0] = '\0';
	ctx->params.szError[0] = '\0';

	if (!ExportPdfToQdf(&(ctx->params), utf8_path, decode_streams ? 1 : 0, cb, user_data))
	{
		if (ctx->params.bCancelRequested)
		{
			snprintf(ctx->szLastError, sizeof(ctx->szLastError), "cancelled by a callback");
			return VLCPDF_ERR_CANCELLED;
		}
		if (ctx->params.isEncrypted)
		{
			if (!decode_streams)
				snprintf(ctx->szLastError, sizeof(ctx->szLastError), "--raw-stream cannot be used with an encrypted PDF (or the password is missing, wrong or the request was cancelled)");
			else
				snprintf(ctx->szLastError, sizeof(ctx->szLastError), "encrypted file skipped: password missing, wrong or request cancelled");
			return VLCPDF_ERR_ENCRYPTED;
		}
		if (!CopyParserReason(ctx))
			snprintf(ctx->szLastError, sizeof(ctx->szLastError), "cannot export QDF for '%s'", utf8_path);
		return VLCPDF_ERR_FILE_ERRORS;
	}

	return VLCPDF_OK;
}

vlcpdf_Status VLCPDF_CALL vlcpdf_GetPdfInfo(vlcpdf_Context *ctx,
											const char *utf8_path,
											char **out_utf8_info)
{
	if (NULL == ctx || NULL == utf8_path || '\0' == utf8_path[0] || strlen(utf8_path) >= MAX_LEN_STR || NULL == out_utf8_info)
		return VLCPDF_ERR_INVALID_ARGUMENT;

	*out_utf8_info = NULL;
	ctx->params.bCancelRequested = 0;
	ctx->szLastError[0] = '\0';

	if (!GetPdfInfoText(&(ctx->params), utf8_path, out_utf8_info) || NULL == *out_utf8_info)
	{
		if (ctx->params.bCancelRequested)
		{
			snprintf(ctx->szLastError, sizeof(ctx->szLastError), "cancelled by a callback");
			return VLCPDF_ERR_CANCELLED;
		}
		if (ctx->params.isEncrypted)
		{
			snprintf(ctx->szLastError, sizeof(ctx->szLastError), "encrypted file skipped: password missing, wrong or request cancelled");
			return VLCPDF_ERR_ENCRYPTED;
		}
		snprintf(ctx->szLastError, sizeof(ctx->szLastError), "cannot read PDF metadata/trailer from '%s'", utf8_path);
		return VLCPDF_ERR_FILE_ERRORS;
	}

	return VLCPDF_OK;
}

vlcpdf_Status VLCPDF_CALL vlcpdf_ExtractImages(vlcpdf_Context *ctx,
											   const char *utf8_path,
											   vlcpdf_ImageFormat format,
											   vlcpdf_ImageCallback cb,
											   void *user_data)
{
	FilesList *pList;
	vlcpdf_Status st;

	if (NULL == ctx || NULL == utf8_path || '\0' == utf8_path[0] || strlen(utf8_path) >= MAX_LEN_STR || NULL == cb)
		return VLCPDF_ERR_INVALID_ARGUMENT;

	if (format < VLCPDF_IMG_FMT_LIST || format > VLCPDF_IMG_FMT_PPM)
		return VLCPDF_ERR_INVALID_ARGUMENT;

	strcpy(ctx->params.szFilePdf, utf8_path);
	ctx->params.szPath[0] = '\0';

	pList = MakeSingleFileList(utf8_path);
	if (NULL == pList)
		return VLCPDF_ERR_OUT_OF_MEMORY;

	ctx->params.bExtractImagesMode = 1;
	ctx->params.nImageExtractFormat = (int)format;
	ctx->params.nCurrentPageImageIndex = 0;
	ctx->params.pfnImageCallback = cb;
	ctx->params.pImageCallbackUser = user_data;

	st = RunParse(ctx, pList, 1);

	ctx->params.bExtractImagesMode = 0;
	ctx->params.nImageExtractFormat = 0;
	ctx->params.pfnImageCallback = NULL;
	ctx->params.pImageCallbackUser = NULL;

	freeFilesList(pList);
	return st;
}

vlcpdf_Status VLCPDF_CALL vlcpdf_ExtractWords(vlcpdf_Context *ctx,
											  const char *utf8_path,
											  vlcpdf_WordOrder order,
											  vlcpdf_ExtractedWordCallback cb,
											  void *user_data)
{
	FilesList *pList;
	vlcpdf_Status st;

	if (NULL == ctx || NULL == utf8_path || '\0' == utf8_path[0] || strlen(utf8_path) >= MAX_LEN_STR || NULL == cb)
		return VLCPDF_ERR_INVALID_ARGUMENT;

	if (order < VLCPDF_WORD_ORDER_FREQ || order > VLCPDF_WORD_ORDER_ALPHA)
		return VLCPDF_ERR_INVALID_ARGUMENT;

	strcpy(ctx->params.szFilePdf, utf8_path);
	ctx->params.szPath[0] = '\0';

	pList = MakeSingleFileList(utf8_path);
	if (NULL == pList)
		return VLCPDF_ERR_OUT_OF_MEMORY;

	ctx->params.bExtractWordsMode = 1;
	ctx->params.nWordOrderMode = (int)order;
	ctx->params.pfnExtractedWordCallback = cb;
	ctx->params.pExtractedWordUser = user_data;
	ctx->params.nExtractedScriptsMask = 0;

	st = RunParse(ctx, pList, 1);

	ctx->params.bExtractWordsMode = 0;
	ctx->params.nWordOrderMode = 0;
	ctx->params.pfnExtractedWordCallback = NULL;
	ctx->params.pExtractedWordUser = NULL;

	freeFilesList(pList);
	return st;
}

vlcpdf_Status VLCPDF_CALL vlcpdf_ExtractPageWords(vlcpdf_Context *ctx,
												  const char *utf8_path,
												  vlcpdf_WordOrder order,
												  vlcpdf_PageWordsCallback cb,
												  void *user_data)
{
	FilesList *pList;
	vlcpdf_Status st;

	if (NULL == ctx || NULL == utf8_path || '\0' == utf8_path[0] || strlen(utf8_path) >= MAX_LEN_STR || NULL == cb)
		return VLCPDF_ERR_INVALID_ARGUMENT;
	if (order < VLCPDF_WORD_ORDER_FREQ || order > VLCPDF_WORD_ORDER_ALPHA)
		return VLCPDF_ERR_INVALID_ARGUMENT;

	strcpy(ctx->params.szFilePdf, utf8_path);
	ctx->params.szPath[0] = '\0';
	pList = MakeSingleFileList(utf8_path);
	if (NULL == pList)
		return VLCPDF_ERR_OUT_OF_MEMORY;

	ctx->params.bExtractPageWordsMode = 1;
	ctx->params.nWordOrderMode = (int)order;
	ctx->params.pfnPageWordsCallback = cb;
	ctx->params.pPageWordsUser = user_data;

	st = RunParse(ctx, pList, 1);

	ctx->params.bExtractPageWordsMode = 0;
	ctx->params.nWordOrderMode = 0;
	ctx->params.pfnPageWordsCallback = NULL;
	ctx->params.pPageWordsUser = NULL;
	freeFilesList(pList);
	return st;
}

int32_t VLCPDF_CALL vlcpdf_GetLastMatchBBox(const vlcpdf_Context *ctx, vlcpdf_Rect *out_rect)
{
	if (NULL == ctx || NULL == out_rect || !ctx->params.bHasLastMatchBBox)
		return 0;
	*out_rect = ctx->params.lastMatchBBox;
	return 1;
}

vlcpdf_Status VLCPDF_CALL vlcpdf_GetOutline(vlcpdf_Context *ctx, const char *utf8_path, vlcpdf_OutlineCallback cb, void *user_data)
{
	if (NULL == ctx || NULL == utf8_path || '\0' == utf8_path[0] || strlen(utf8_path) >= MAX_LEN_STR || NULL == cb)
		return VLCPDF_ERR_INVALID_ARGUMENT;
	ctx->params.bCancelRequested = 0;
	ctx->params.nTotFilesSkippedForPassword = 0;
	ctx->szLastError[0] = '\0';
	if (!vlc_GetOutlineImpl(&(ctx->params), utf8_path, cb, user_data))
	{
		if (ctx->params.bCancelRequested)
			return VLCPDF_ERR_CANCELLED;
		if (ctx->params.nTotFilesSkippedForPassword > 0)
			return VLCPDF_ERR_ENCRYPTED;
		return VLCPDF_ERR_FILE_ERRORS;
	}
	return ctx->params.bCancelRequested ? VLCPDF_ERR_CANCELLED : VLCPDF_OK;
}

vlcpdf_Status VLCPDF_CALL vlcpdf_ExtractAnnotations(vlcpdf_Context *ctx, const char *utf8_path, vlcpdf_AnnotationCallback cb, void *user_data)
{
	if (NULL == ctx || NULL == utf8_path || '\0' == utf8_path[0] || strlen(utf8_path) >= MAX_LEN_STR || NULL == cb)
		return VLCPDF_ERR_INVALID_ARGUMENT;
	ctx->params.bCancelRequested = 0;
	ctx->params.nTotFilesSkippedForPassword = 0;
	ctx->szLastError[0] = '\0';
	if (!vlc_ExtractAnnotationsImpl(&(ctx->params), utf8_path, cb, user_data))
	{
		if (ctx->params.bCancelRequested)
			return VLCPDF_ERR_CANCELLED;
		if (ctx->params.nTotFilesSkippedForPassword > 0)
			return VLCPDF_ERR_ENCRYPTED;
		return VLCPDF_ERR_FILE_ERRORS;
	}
	return ctx->params.bCancelRequested ? VLCPDF_ERR_CANCELLED : VLCPDF_OK;
}

vlcpdf_Status VLCPDF_CALL vlcpdf_ExtractAttachments(vlcpdf_Context *ctx, const char *utf8_path, int32_t include_data, vlcpdf_AttachmentCallback cb, void *user_data)
{
	if (NULL == ctx || NULL == utf8_path || '\0' == utf8_path[0] || strlen(utf8_path) >= MAX_LEN_STR || NULL == cb)
		return VLCPDF_ERR_INVALID_ARGUMENT;
	ctx->params.bCancelRequested = 0;
	ctx->params.nTotFilesSkippedForPassword = 0;
	ctx->szLastError[0] = '\0';
	if (!vlc_ExtractAttachmentsImpl(&(ctx->params), utf8_path, include_data, cb, user_data))
	{
		if (ctx->params.bCancelRequested)
			return VLCPDF_ERR_CANCELLED;
		if (ctx->params.nTotFilesSkippedForPassword > 0)
			return VLCPDF_ERR_ENCRYPTED;
		return VLCPDF_ERR_FILE_ERRORS;
	}
	return ctx->params.bCancelRequested ? VLCPDF_ERR_CANCELLED : VLCPDF_OK;
}

void VLCPDF_CALL vlcpdf_Free(void *ptr)
{
	free(ptr);
}
