/*    Copyright (C) 2026 Vincenzo Lo Cicero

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
along with vlcpdftools. If not, see <http://www.gnu.org/licenses/>. */

/*
../configure --prefix=./mybuild

mke

make install

make clean
*/

#define _FILE_OFFSET_BITS 64

#if !defined(_WIN64) && !defined(_WIN32)
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#endif

#include <stdio.h>
#include <stdlib.h>
#include <malloc.h>
#include <errno.h>
#include <string.h>
#include <limits.h>
#include <ctype.h>
#include <locale.h>

#include <sys/types.h>
#include <sys/stat.h>
#include <dirent.h>
#include <unistd.h>
#if !defined(_WIN64) && !defined(_WIN32)
#include <termios.h>
#include <sys/sysinfo.h>
#include <sys/resource.h>
#include <sys/utsname.h>
#include <sched.h>
#endif

#include <wchar.h>

#if defined(_WIN64) || defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#endif

#include "vlcpdftools.h" // API pubblica: unico header della libreria
#include "vlc_time.h"
#include "vlcpdf_cli.h"

// #if !defined(_WIN64) && !defined(_WIN32)
// #include <sys/sysinfo.h>
// #endif

/* -------------------------------------------------------------------------------------------------- */

/* -------------------------------------------------------------------------------------------------- */

// Legge la password dal terminale evitando, su Linux e sistemi POSIX,
// di mostrarla sullo schermo durante la digitazione.
static int ReadPasswordFromTerminal(char *pszPassword, size_t capacity, size_t *pPasswordLength)
{
	if (pszPassword == NULL ||
		capacity < 2 ||
		pPasswordLength == NULL)
		return 0;

#if !defined(_WIN64) && !defined(_WIN32)
	{
		struct termios oldSettings;
		struct termios hiddenSettings;
		int bEchoDisabled = 0;

		if (isatty(STDIN_FILENO) &&
			tcgetattr(STDIN_FILENO, &oldSettings) == 0)
		{
			hiddenSettings = oldSettings;
			hiddenSettings.c_lflag &= (tcflag_t)~ECHO;

			if (tcsetattr(
					STDIN_FILENO,
					TCSAFLUSH,
					&hiddenSettings) == 0)
			{
				bEchoDisabled = 1;
			}
		}

		if (fgets(pszPassword, (int)capacity, stdin) == NULL)
		{
			if (bEchoDisabled)
				tcsetattr(STDIN_FILENO, TCSAFLUSH, &oldSettings);

			return 0;
		}

		if (bEchoDisabled)
		{
			tcsetattr(STDIN_FILENO, TCSAFLUSH, &oldSettings);
			/* stderr, narrow: a wprintf() on stdout would make it wide-oriented and break the later
			 * fwrite() of --show-object / --qdf on stdout. */
			fputc('\n', stderr);
			fflush(stderr);
		}
	}
#else
	// Su Windows usiamo per ora l'input standard.
	if (fgets(pszPassword, (int)capacity, stdin) == NULL)
		return 0;
#endif

	// Rimuove CR/LF senza usare funzioni stringa per i dati binari.
	*pPasswordLength = strcspn(pszPassword, "\r\n");
	pszPassword[*pPasswordLength] = '\0';

	return 1;
}

static int VLCPDF_CALL MyConsolePasswordCallback(void *pUser,
												 const char *pdf_filename,
												 const char *error_msg,
												 char *out_password,
												 size_t max_len,
												 size_t *out_len)
{
	CLI_UNUSED(pUser);

	// Se stdin non e' un terminale interattivo, non c'e' modo di
	// chiedere una password. Annulla subito, senza prompt.
	// Questo copre la modalita' BATCH (es. `vlcpdftools ... < /dev/null`,
	// esecuzione da pipe, cron, script di test).
#if !defined(_WIN64) && !defined(_WIN32)
	if (!isatty(STDIN_FILENO))
	{
		if (error_msg != NULL)
			fprintf(stderr, "%s\n", error_msg);
		return 0;
	}
#else
	if (!_isatty(_fileno(stdin)))
	{
		if (error_msg != NULL)
			fprintf(stderr, "%s\n", error_msg);
		return 0;
	}
#endif

	if (error_msg != NULL)
		fprintf(stderr, "%s\n", error_msg);

	fprintf(stderr, "Enter the user password for '%s' (empty line to cancel): ", pdf_filename);
	fflush(stderr);

	if (!ReadPasswordFromTerminal(out_password, max_len, out_len))
		return 0;

	if (*out_len == 0)
		return 0;

	return 1;
}

// IMPORTANTE,  ATTENZIONE!!!
// compilare su Windows con MINGW64, richiede di specificare '-liconv' alla fine, dopo '-lz'
// otherwise the linker will report an error.

// ./configure CFLAGS="-DVLCPDFTOOLS_SHOW_TIME=1"
// make
// sudo make install

// Ricerca di una stringa in un buffer non terminato da NUL.
static int CliBufContains(const unsigned char *data, size_t len, const char *needle)
{
	size_t n = strlen(needle);
	size_t i;

	if (n == 0 || len < n)
		return 0;
	for (i = 0; i + n <= len; i++)
	{
		if (data[i] == (unsigned char)needle[0] && memcmp(data + i, needle, n) == 0)
			return 1;
	}
	return 0;
}

// Dump esadecimale (16 byte per riga, offset a sinistra, colonna ASCII a destra).
static int CliHexDump(CliOutput *pOut, FILE *fp, const unsigned char *data, size_t len)
{
	size_t pos = 0;

	while (pos < len)
	{
		size_t n = len - pos < 16 ? len - pos : 16;
		size_t i;

		fprintf(fp, "%08lx ", (unsigned long)(pOut->hexOffset + pos));
		for (i = 0; i < 16; i++)
		{
			if (i == 8)
				fputc(' ', fp);
			if (i < n)
				fprintf(fp, " %02x", data[pos + i]);
			else
				fputs("   ", fp);
		}
		fputs("  |", fp);
		for (i = 0; i < n; i++)
			fputc((data[pos + i] >= 32 && data[pos + i] < 127) ? data[pos + i] : '.', fp);
		fputs("|\n", fp);
		pos += n;
	}
	pOut->hexOffset += len;
	return 1;
}

static int VLCPDF_CALL CliOnObjectData(void *user_data,
									   const char *file_path,
									   int32_t obj_num,
									   int32_t is_stream,
									   const unsigned char *data,
									   size_t byte_len)
{
	CliOutput *pOut = (CliOutput *)user_data;
	FILE *fp = (NULL != pOut && NULL != pOut->fpOutput) ? pOut->fpOutput : stdout;

	CLI_UNUSED(file_path);
	CLI_UNUSED(obj_num);

	if (NULL == data || 0 == byte_len)
		return 1;

	if (!is_stream)
	{
		// Testo del dizionario/oggetto: i vecchi PDF usano il solo '\r' come fine riga, che nel terminale
		// sovrascrive la riga. Il '\r' isolato diventa '\n' (solo qui, mai negli stream).
		size_t i;

		if (NULL != pOut)
		{
			static const char *const imgFilters[] = {"/DCTDecode", "/JPXDecode", "/CCITTFaxDecode", "/JBIG2Decode"};
			size_t f;

			for (f = 0; f < sizeof(imgFilters) / sizeof(imgFilters[0]); f++)
			{
				if (CliBufContains(data, byte_len, imgFilters[f]))
					pOut->pszImgFilter = imgFilters[f] + 1;
			}
		}

		for (i = 0; i < byte_len; i++)
		{
			unsigned char c = data[i];

			if ('\r' == c && !(i + 1 < byte_len && '\n' == data[i + 1]))
				c = '\n';
			if (fputc(c, fp) == EOF)
				return 0;
		}
		return 1;
	}

	if (NULL != pOut && NULL != pOut->pszImgFilter && !pOut->bRawStream)
	{
		fprintf(stderr, "Note: filter %s is not decoded by this program, showing the raw bytes%s\n",
				pOut->pszImgFilter, pOut->bHexStream ? "." : "; use --hex-stream for a hex dump.");
	}

	if (NULL != pOut && pOut->bHexStream)
		return CliHexDump(pOut, fp, data, byte_len);

	if (fwrite(data, 1, byte_len, fp) != byte_len)
		return 0;
	return 1;
}

typedef struct tagWordTableRow
{
	char *pszWord;
	uint32_t count;
	size_t displayWidth;
	int32_t pageNumber;
	char *pszPositions;
	size_t posDisplayWidth;
} WordTableRow;

typedef struct tagWordTable
{
	WordTableRow *pRows;
	size_t count;
	size_t capacity;
	size_t maxWordWidth;
	size_t maxCountWidth;
	size_t maxPageWidth;
	size_t maxPosWidth;
} WordTable;

static size_t CliCountDigits(uint32_t val)
{
	size_t digits = 1;
	while (val >= 10)
	{
		val /= 10;
		digits++;
	}
	return digits;
}

// Computes character count and terminal display width for a UTF-8 word (handles CJK wide glyphs and combining marks).
static void CliMeasureUtf8Word(const char *pszWord, size_t *pCharLen, size_t *pDisplayWidth)
{
	size_t byteLen = strlen(pszWord);
	wchar_t *pWide = (wchar_t *)calloc(byteLen + 1, sizeof(wchar_t));
	size_t charLen = 0;
	size_t dispWidth = 0;

	if (NULL != pWide)
	{
		size_t conv = mbstowcs(pWide, pszWord, byteLen + 1);
		if (conv != (size_t)-1)
		{
			charLen = conv;
#if !defined(_WIN64) && !defined(_WIN32)
			int w = wcswidth(pWide, conv);
			dispWidth = (w >= 0) ? (size_t)w : conv;
#else
			for (size_t i = 0; i < conv; i++)
			{
				wchar_t ch = pWide[i];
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
			charLen = byteLen;
			dispWidth = byteLen;
		}
		free(pWide);
	}
	else
	{
		charLen = byteLen;
		dispWidth = byteLen;
	}

	if (NULL != pCharLen)
		*pCharLen = charLen;
	if (NULL != pDisplayWidth)
		*pDisplayWidth = dispWidth;
}

static void CliFreeWordTable(WordTable *pTable)
{
	if (NULL == pTable)
		return;
	for (size_t i = 0; i < pTable->count; i++)
	{
		free(pTable->pRows[i].pszWord);
		free(pTable->pRows[i].pszPositions);
	}
	free(pTable->pRows);
	free(pTable);
}

static int CliAppendWordTableRow(WordTable *pTable, const char *word, uint32_t count,
								 size_t dispWidth, int32_t pageNumber, const char *positions)
{
	if (pTable->count == pTable->capacity)
	{
		size_t newCap = (pTable->capacity > 0) ? (pTable->capacity * 2) : 256;
		WordTableRow *pNew = (WordTableRow *)realloc(pTable->pRows, newCap * sizeof(WordTableRow));
		if (NULL == pNew)
			return 0;
		pTable->pRows = pNew;
		pTable->capacity = newCap;
	}

	WordTableRow *pRow = &pTable->pRows[pTable->count];
	memset(pRow, 0, sizeof(*pRow));

	pRow->pszWord = strdup(word);
	if (NULL == pRow->pszWord)
		return 0;

	if (NULL != positions)
	{
		pRow->pszPositions = strdup(positions);
		if (NULL == pRow->pszPositions)
		{
			free(pRow->pszWord);
			return 0;
		}
		pRow->posDisplayWidth = strlen(positions);
		if (pRow->posDisplayWidth > pTable->maxPosWidth)
			pTable->maxPosWidth = pRow->posDisplayWidth;
	}

	pRow->count = count;
	pRow->displayWidth = dispWidth;
	pRow->pageNumber = pageNumber;

	if (dispWidth > pTable->maxWordWidth)
		pTable->maxWordWidth = dispWidth;

	size_t cntWidth = CliCountDigits(count);
	if (cntWidth > pTable->maxCountWidth)
		pTable->maxCountWidth = cntWidth;

	if (pageNumber > 0)
	{
		size_t pgWidth = CliCountDigits((uint32_t)pageNumber);
		if (pgWidth > pTable->maxPageWidth)
			pTable->maxPageWidth = pgWidth;
	}

	pTable->count++;
	return 1;
}

static int VLCPDF_CALL CliOnExtractedWord(void *user_data,
										  const char *file_path,
										  const char *word,
										  uint32_t count)
{
	CliOutput *pOut = (CliOutput *)user_data;
	WordTable *pTable = (NULL != pOut) ? (WordTable *)pOut->pWordTable : NULL;
	int minCount = (NULL != pOut && NULL != pOut->pOpts) ? pOut->pOpts->minWordCount : 0;
	int maxCount = (NULL != pOut && NULL != pOut->pOpts) ? pOut->pOpts->maxWordCount : 0;
	int minLen = (NULL != pOut && NULL != pOut->pOpts) ? pOut->pOpts->minWordLength : 0;
	int maxLen = (NULL != pOut && NULL != pOut->pOpts) ? pOut->pOpts->maxWordLength : 0;
	size_t charLen = 0;
	size_t dispWidth = 0;

	CLI_UNUSED(file_path);

	if (minCount > 0 && count < (uint32_t)minCount)
		return 0;
	if (maxCount > 0 && count > (uint32_t)maxCount)
		return 0;

	CliMeasureUtf8Word(word, &charLen, &dispWidth);

	if (minLen > 0 && charLen < (size_t)minLen)
		return 0;
	if (maxLen > 0 && charLen > (size_t)maxLen)
		return 0;

	if (NULL == pTable)
		return 1;

	return CliAppendWordTableRow(pTable, word, count, dispWidth, 0, NULL) ? 0 : 1;
}

static int VLCPDF_CALL CliOnPageWordPos(void *user_data, const char *file_path, int32_t page_number,
										const char *word, uint32_t count, const uint32_t *positions, size_t pos_count)
{
	CliOutput *pOut = (CliOutput *)user_data;
	WordTable *pTable = (NULL != pOut) ? (WordTable *)pOut->pWordTable : NULL;
	int minCount = (NULL != pOut && NULL != pOut->pOpts) ? pOut->pOpts->minWordCount : 0;
	int maxCount = (NULL != pOut && NULL != pOut->pOpts) ? pOut->pOpts->maxWordCount : 0;
	int minLen = (NULL != pOut && NULL != pOut->pOpts) ? pOut->pOpts->minWordLength : 0;
	int maxLen = (NULL != pOut && NULL != pOut->pOpts) ? pOut->pOpts->maxWordLength : 0;
	size_t charLen = 0;
	size_t dispWidth = 0;
	char *pszPos = NULL;

	CLI_UNUSED(file_path);

	if (minCount > 0 && count < (uint32_t)minCount)
		return 0;
	if (maxCount > 0 && count > (uint32_t)maxCount)
		return 0;

	CliMeasureUtf8Word(word, &charLen, &dispWidth);

	if (minLen > 0 && charLen < (size_t)minLen)
		return 0;
	if (maxLen > 0 && charLen > (size_t)maxLen)
		return 0;

	if (NULL == pTable)
		return 1;

	if (pos_count > 0 && NULL != positions)
	{
		size_t bufCap = pos_count * 12 + 1;
		pszPos = (char *)malloc(bufCap);
		if (NULL == pszPos)
			return 1;
		size_t off = 0;
		for (size_t i = 0; i < pos_count; i++)
		{
			int written = snprintf(pszPos + off, bufCap - off, "%s%u", (i > 0) ? "," : "", (unsigned)positions[i]);
			if (written > 0)
				off += (size_t)written;
		}
	}

	int ok = CliAppendWordTableRow(pTable, word, count, dispWidth, page_number, (NULL != pszPos) ? pszPos : "");
	free(pszPos);
	return ok ? 0 : 1;
}

static void CliPrintRepeatChar(FILE *fp, wchar_t ch, size_t count)
{
	for (size_t i = 0; i < count; i++)
	{
		if (NULL != fp)
			fputwc(ch, fp);
		else
			putwchar(ch);
	}
}

static void CliPrintWordTable(CliOutput *pOut, const char *pszPdfPath, int bByPage)
{
	WordTable *pTable = (NULL != pOut) ? (WordTable *)pOut->pWordTable : NULL;
	FILE *fp = (NULL != pOut) ? pOut->fpOutput : NULL;
	char resolvedPath[PATH_MAX];
	const char *displayPath = pszPdfPath;

	if (NULL == pTable)
		return;

#if !defined(_WIN64) && !defined(_WIN32)
	if (NULL != realpath(pszPdfPath, resolvedPath))
		displayPath = resolvedPath;
#else
	if (NULL != _fullpath(resolvedPath, pszPdfPath, PATH_MAX))
		displayPath = resolvedPath;
#endif

	size_t wordColWidth = (pTable->maxWordWidth > 15) ? pTable->maxWordWidth : 15;
	size_t countColWidth = (pTable->maxCountWidth > 6) ? pTable->maxCountWidth : 6;
	size_t pageColWidth = (pTable->maxPageWidth > 6) ? pTable->maxPageWidth : 6;
	size_t posColWidth = (pTable->maxPosWidth > 9) ? pTable->maxPosWidth : 9;

	size_t tableWidth = 0;
	if (bByPage)
		tableWidth = pageColWidth + 3 + wordColWidth + 3 + countColWidth + 3 + posColWidth + 2;
	else
		tableWidth = wordColWidth + 3 + countColWidth + 2;

	size_t titleDispLen = 0;
	CliMeasureUtf8Word(displayPath, NULL, &titleDispLen);
	titleDispLen += 22; // "EXTRACTED WORDS FROM: "

	size_t bannerWidth = (titleDispLen > tableWidth) ? titleDispLen : tableWidth;

	CliPrintRepeatChar(fp, L'=', bannerWidth);
	if (NULL != fp)
		fwprintf(fp, L"\nEXTRACTED WORDS FROM: %s\n", displayPath);
	else
		wprintf(L"\nEXTRACTED WORDS FROM: %s\n", displayPath);
	CliPrintRepeatChar(fp, L'=', bannerWidth);
	if (NULL != fp)
		fwprintf(fp, L"\n");
	else
		wprintf(L"\n");

	if (bByPage)
	{
		if (NULL != fp)
			fwprintf(fp, L"%*ls | %-*ls | %*ls | %-*ls |\n",
					 (int)pageColWidth, L"PAGE",
					 (int)wordColWidth, L"WORD",
					 (int)countColWidth, L"COUNT",
					 (int)posColWidth, L"POSITIONS");
		else
			wprintf(L"%*ls | %-*ls | %*ls | %-*ls |\n",
					(int)pageColWidth, L"PAGE",
					(int)wordColWidth, L"WORD",
					(int)countColWidth, L"COUNT",
					(int)posColWidth, L"POSITIONS");
	}
	else
	{
		if (NULL != fp)
			fwprintf(fp, L"%-*ls | %*ls |\n",
					 (int)wordColWidth, L"WORD",
					 (int)countColWidth, L"COUNT");
		else
			wprintf(L"%-*ls | %*ls |\n",
					(int)wordColWidth, L"WORD",
					(int)countColWidth, L"COUNT");
	}

	CliPrintRepeatChar(fp, L'-', tableWidth);
	if (NULL != fp)
		fwprintf(fp, L"\n");
	else
		wprintf(L"\n");

	for (size_t i = 0; i < pTable->count; i++)
	{
		const WordTableRow *r = &pTable->pRows[i];
		size_t pad = (wordColWidth > r->displayWidth) ? (wordColWidth - r->displayWidth) : 0;

		if (bByPage)
		{
			if (NULL != fp)
			{
				fwprintf(fp, L"%*d | %s", (int)pageColWidth, (int)r->pageNumber, r->pszWord);
				CliPrintRepeatChar(fp, L' ', pad);
				fwprintf(fp, L" | %*u | %-*s |\n",
						 (int)countColWidth, (unsigned)r->count,
						 (int)posColWidth, (NULL != r->pszPositions) ? r->pszPositions : "");
			}
			else
			{
				wprintf(L"%*d | %s", (int)pageColWidth, (int)r->pageNumber, r->pszWord);
				CliPrintRepeatChar(NULL, L' ', pad);
				wprintf(L" | %*u | %-*s |\n",
						(int)countColWidth, (unsigned)r->count,
						(int)posColWidth, (NULL != r->pszPositions) ? r->pszPositions : "");
			}
		}
		else
		{
			if (NULL != fp)
			{
				fwprintf(fp, L"%s", r->pszWord);
				CliPrintRepeatChar(fp, L' ', pad);
				fwprintf(fp, L" | %*u |\n", (int)countColWidth, (unsigned)r->count);
			}
			else
			{
				wprintf(L"%s", r->pszWord);
				CliPrintRepeatChar(NULL, L' ', pad);
				wprintf(L" | %*u |\n", (int)countColWidth, (unsigned)r->count);
			}
		}
	}

	CliPrintRepeatChar(fp, L'=', tableWidth);
	if (NULL != fp)
		fwprintf(fp, L"\n");
	else
		wprintf(L"\n");
}

static int VLCPDF_CALL CliOnOutlineItem(void *user_data, const char *file_path, int32_t level, int32_t page_number, const char *title)
{
	CliOutput *pOut = (CliOutput *)user_data;
	FILE *dest = (NULL != pOut && NULL != pOut->fpOutput) ? pOut->fpOutput : stdout;
	int32_t k;
	CLI_UNUSED(file_path);
	for (k = 0; k < level; k++)
		fwprintf(dest, L"  ");
	if (page_number > 0)
		fwprintf(dest, L"%s (page %d)\n", title, (int)page_number);
	else
		fwprintf(dest, L"%s\n", title);
	return 0;
}

static int VLCPDF_CALL CliOnAnnotation(void *user_data, const char *file_path, const vlcpdf_AnnotationInfo *info)
{
	CliOutput *pOut = (CliOutput *)user_data;
	FILE *dest = (NULL != pOut && NULL != pOut->fpOutput) ? pOut->fpOutput : stdout;
	CLI_UNUSED(file_path);
	fwprintf(dest, L"[Page %d] %s", (int)info->page_number, info->subtype);
	if ('\0' != info->author[0])
		fwprintf(dest, L" (Author: %s)", info->author);
	if ('\0' != info->uri[0])
	{
		if (NULL != pOut && NULL != pOut->fpOutput)
			fwprintf(pOut->fpOutput, L": %s", info->uri);
		else
			wprintf(L": %s", info->uri);
	}
	if ('\0' != info->contents[0])
		fwprintf(dest, L": %s", info->contents);
	fwprintf(dest, L" [x=%.2f, y=%.2f, w=%.2f, h=%.2f]\n", info->rect.x, info->rect.y, info->rect.width, info->rect.height);
	return 0;
}

static int VLCPDF_CALL CliOnAttachment(void *user_data, const char *file_path, const vlcpdf_AttachmentInfo *info,
									   const unsigned char *data, size_t byte_len)
{
	CliOutput *pOut = (CliOutput *)user_data;
	const char *outDir = (NULL != pOut && NULL != pOut->pOpts && '\0' != pOut->pOpts->szOutputFile[0]) ? pOut->pOpts->szOutputFile : ".";
	CLI_UNUSED(file_path);
	if (NULL != pOut && NULL != pOut->pOpts && pOut->pOpts->bListAttachments)
	{
		wprintf(L"%s\n", info->filename);
	}
	else
	{
		char fullPath[CLI_MAX_PATH * 2];
		const char *base = strrchr(info->filename, '/');
		const char *b2 = strrchr(info->filename, '\\');
		if (NULL != b2 && (NULL == base || b2 > base))
			base = b2;
		base = (NULL != base) ? base + 1 : info->filename;
		snprintf(fullPath, sizeof(fullPath), "%s/%s", outDir, base);
		FILE *f = fopen(fullPath, "wb");
		int bWritten = (NULL != f);
		if (NULL != f)
		{
			if (byte_len > 0 && NULL != data && fwrite(data, 1, byte_len, f) != byte_len)
				bWritten = 0;
			if (0 != fclose(f))
				bWritten = 0;
		}
		if (bWritten)
			wprintf(L"Extracted: %s (%zu bytes)\n", fullPath, byte_len);
		else
		{
			fprintf(stderr, "ERROR: cannot write '%s'\n", fullPath);
			if (NULL != pOut)
				pOut->bWriteError = 1;
		}
	}
	return 0;
}

static int VLCPDF_CALL CliOnQdfData(void *user_data,
									const char *file_path,
									const unsigned char *data,
									size_t byte_len)
{
	CliOutput *pOut = (CliOutput *)user_data;
	FILE *fp = (NULL != pOut && NULL != pOut->fpOutput) ? pOut->fpOutput : stdout;

	CLI_UNUSED(file_path);

	if (NULL != data && byte_len > 0)
	{
		if (fwrite(data, 1, byte_len, fp) != byte_len)
			return 0;
	}
	return 1;
}

int main(int argc, char **argv)
{
	int retValue = EXIT_SUCCESS;

#if defined(__GLIBC__)
	// Con le impostazioni predefinite glibc alza dinamicamente la soglia oltre la quale usa mmap() (fino a 32 MB) e
	// tiene nell'heap i grandi buffer liberati: il picco di RAM resta quello del buffer piu' grande mai allocato.
	// Fissando la soglia, i buffer grandi (stream decodificati, array dei font) tornano al sistema appena liberati.
	// Stesso output, stessi tempi; picchi di RAM molto piu' bassi sui PDF con stream grandi.
	mallopt(M_MMAP_THRESHOLD, 128 * 1024);
#endif

	CliOptions cliOptions;
	CliOutput cliOutput;
	memset(&cliOutput, 0, sizeof(cliOutput));

	vlcpdf_Context *ctx = NULL;
	vlcpdf_Status status;
	int bInitDone = 0;

#if defined(VLCPDFTOOLS_SHOW_TIME)
	myTimes mt_start;
	myTimes mt_end;
	int bTimeStartValid = 0;

	if (!getTimes(&mt_start))
	{
		wprintf(L"\nError getTimes(&mt_start) in main.c\n\n");
		retValue = EXIT_FAILURE;
		goto uscita;
	}
	bTimeStartValid = 1;
#endif

#if defined(_WIN64) || defined(_WIN32)
	// SetConsoleOutputCP(65001);
	//_setmode(_fileno(stdout), _O_U16TEXT);
	_setmode(_fileno(stdout), _O_U8TEXT);
#else
	// if ( !setlocale(LC_CTYPE, "it_IT.utf8") )
	if (!setlocale(LC_ALL, "C.UTF-8"))
	{
		wprintf(L"Unable to select utf8!\n");
		printf("Unable to select utf8!\n");
		retValue = EXIT_FAILURE;
		goto uscita;
	}
#endif

	if (!VLCPDF_CHECK_ABI())
	{
		fprintf(stderr, "ERROR: incompatible libvlcpdftools version (header %d.%d.%d, runtime %s).\n",
				VLCPDF_VERSION_MAJOR, VLCPDF_VERSION_MINOR, VLCPDF_VERSION_PATCH, vlcpdf_GetVersion());
		retValue = EXIT_FAILURE;
		goto uscita;
	}

	if (VLCPDF_OK != vlcpdf_Init())
	{
		fprintf(stderr, "ERROR: global OpenSSL initialization failed.\n");

		retValue = EXIT_FAILURE;
		goto uscita;
	}
	bInitDone = 1;

	if (!myParseCommandLine(&cliOptions, argc, argv))
	{
		retValue = EXIT_FAILURE;
		goto uscita;
	}

	if (cliOptions.bOptVersionOrHelp)
	{
		retValue = EXIT_SUCCESS;
		goto uscita;
	}

	if (cliOptions.szOutputFile[0] != '\0' && !cliOptions.bExtractImages && !cliOptions.bExtractAttachments)
	{
		if (cliOptions.showObject > 0 || cliOptions.bQdf)
		{
			FILE *fpCheck = fopen(cliOptions.szOutputFile, "rb");
			if (NULL != fpCheck)
			{
				fclose(fpCheck);
				fprintf(stderr, "ERROR: the specified output file already exists.\n");
				retValue = EXIT_FAILURE;
				goto uscita;
			}
			cliOutput.fpOutput = fopen(cliOptions.szOutputFile, "wb");
			if (NULL == cliOutput.fpOutput)
			{
				fprintf(stderr, "ERROR: unable to create output file '%s'.\n", cliOptions.szOutputFile);
				retValue = EXIT_FAILURE;
				goto uscita;
			}
		}
		else if (!MakeAndOpenOutputFile(cliOptions.szOutputFile, &(cliOutput.fpOutput)))
		{
			retValue = EXIT_FAILURE;
			goto uscita;
		}
	}

	ctx = vlcpdf_CreateContext();
	if (NULL == ctx)
	{
		fprintf(stderr, "ERROR: unable to create the library context.\n");
		retValue = EXIT_FAILURE;
		goto uscita;
	}
	cliOutput.ctx = ctx;
	cliOutput.pOpts = &cliOptions;

	// Opzioni
	if (VLCPDF_OK != ((cliOptions.szSentence[0] != '\0') ? vlcpdf_SetSearchSentence(ctx, cliOptions.szSentence) : vlcpdf_SetSearchWords(ctx, cliOptions.szWords)) ||
		VLCPDF_OK != vlcpdf_SetOptionInt(ctx, VLCPDF_OPT_SENTENCE_EXACT_SPACES, cliOptions.bExactSpaces) ||
		VLCPDF_OK != vlcpdf_SetPageRange(ctx, cliOptions.fromPage, cliOptions.toPage) ||
		VLCPDF_OK != vlcpdf_SetOptionInt(ctx, VLCPDF_OPT_SORT_GLYPHS, cliOptions.bSortGlyphs) ||
		VLCPDF_OK != vlcpdf_SetOptionInt(ctx, VLCPDF_OPT_LAYOUT, cliOptions.bLayout) ||
		VLCPDF_OK != vlcpdf_SetOptionInt(ctx, VLCPDF_OPT_DEHYPHENATE, cliOptions.nDehyphenateMode) ||
		VLCPDF_OK != vlcpdf_SetOptionInt(ctx, VLCPDF_OPT_SHOW_ERRORS, cliOptions.bShowErrors) ||
		VLCPDF_OK != vlcpdf_SetOptionInt(ctx, VLCPDF_OPT_SHOW_WARNINGS, cliOptions.bShowWarnings) ||
		VLCPDF_OK != vlcpdf_SetOptionInt(ctx, VLCPDF_OPT_MATCH_MODE,
										 cliOptions.bPrefix ? VLCPDF_MATCH_PREFIX : cliOptions.bSuffix ? VLCPDF_MATCH_SUFFIX
																				: cliOptions.bContains ? VLCPDF_MATCH_CONTAINS
																									   : VLCPDF_MATCH_WORD))
	{
		fprintf(stderr, "ERROR: %s\n", vlcpdf_GetLastError(ctx));
		retValue = EXIT_FAILURE;
		goto uscita;
	}

	// Callback: messaggi sempre; password; uscita: -e (estrazione del testo) -> testo delle pagine; -p (ricerca) -> parole trovate.
	vlcpdf_SetMessageCallback(ctx, CliOnMessage, &cliOutput);
	vlcpdf_SetPasswordCallback(ctx, MyConsolePasswordCallback, NULL);
	if (cliOptions.szExtractWordsPdf[0] == '\0')
		vlcpdf_SetFileStartCallback(ctx, CliOnFileStart, &cliOutput);
	if (cliOptions.szFilePdf[0] != '\0' && !cliOptions.bListImages && !cliOptions.bExtractImages)
	{
		vlcpdf_SetPageStartCallback(ctx, CliOnPageStart, &cliOutput);
		vlcpdf_SetPageTextCallback(ctx, CliOnPageText, &cliOutput);
	}
	else
	{
		vlcpdf_SetWordFoundCallback(ctx, CliOnWordFound, &cliOutput);
	}

	if (cliOptions.bPdfInfo)
	{
		char *pszInfo = NULL;
		fflush(stdout);
		status = vlcpdf_GetPdfInfo(ctx, cliOptions.szFilePdf, &pszInfo);
		if (VLCPDF_OK == status && NULL != pszInfo)
		{
			FILE *fp = (NULL != cliOutput.fpOutput) ? cliOutput.fpOutput : stdout;
			fwrite(pszInfo, 1, strlen(pszInfo), fp);
			fflush(fp);
			vlcpdf_Free(pszInfo);
		}
	}
	else if (cliOptions.bQdf)
	{
		fflush(stdout);
		status = vlcpdf_ExportQdf(ctx, cliOptions.szFilePdf, cliOptions.bRawStream ? 0 : 1, CliOnQdfData, &cliOutput);
		fflush(stdout);
	}
	else if (cliOptions.showObject > 0)
	{
		fflush(stdout);
		cliOutput.bHexStream = cliOptions.bHexStream;
		cliOutput.bRawStream = cliOptions.bRawStream;
		status = vlcpdf_GetObject(ctx, cliOptions.szFilePdf, cliOptions.showObject, cliOptions.bRawStream ? 0 : 1, CliOnObjectData, &cliOutput);
		fflush(stdout);
	}
	else if (cliOptions.bListImages || cliOptions.bExtractImages)
	{
		CliImageOutput imgOut;
		memset(&imgOut, 0, sizeof(imgOut));
		imgOut.fpList = cliOutput.fpOutput;
		imgOut.pszPrefix = cliOptions.szOutputFile;
		vlcpdf_ImageFormat fmt = VLCPDF_IMG_FMT_LIST;
		if (cliOptions.bExtractImages)
			fmt = (cliOptions.nImgFormat > 0) ? (vlcpdf_ImageFormat)cliOptions.nImgFormat : VLCPDF_IMG_FMT_ALL;
		fflush(stdout);
		status = vlcpdf_ExtractImages(ctx, cliOptions.szFilePdf, fmt, CliOnImage, &imgOut);
		fflush(stdout);
	}
	else if (cliOptions.bShowOutline)
	{
		wprintf(L"\n");
		status = vlcpdf_GetOutline(ctx, cliOptions.szFilePdf, CliOnOutlineItem, &cliOutput);
	}
	else if (cliOptions.bShowAnnotations)
	{
		wprintf(L"\n");
		status = vlcpdf_ExtractAnnotations(ctx, cliOptions.szFilePdf, CliOnAnnotation, &cliOutput);
	}
	else if (cliOptions.bListAttachments || cliOptions.bExtractAttachments)
	{
		wprintf(L"\n");
		status = vlcpdf_ExtractAttachments(ctx, cliOptions.szFilePdf, cliOptions.bExtractAttachments ? 1 : 0, CliOnAttachment, &cliOutput);
	}
	else if (cliOptions.szExtractWordsPdf[0] != '\0')
	{
		WordTable *pTable = (WordTable *)calloc(1, sizeof(WordTable));
		if (NULL == pTable)
		{
			fprintf(stderr, "ERROR: out of memory.\n");
			retValue = EXIT_FAILURE;
			goto uscita;
		}
		cliOutput.pWordTable = pTable;

		wprintf(L"\n");
		if (cliOptions.bByPage)
			status = vlcpdf_ExtractPageWords(ctx, cliOptions.szExtractWordsPdf, (vlcpdf_WordOrder)cliOptions.nWordOrder, CliOnPageWordPos, &cliOutput);
		else
			status = vlcpdf_ExtractWords(ctx, cliOptions.szExtractWordsPdf, (vlcpdf_WordOrder)cliOptions.nWordOrder, CliOnExtractedWord, &cliOutput);

		if (VLCPDF_OK == status || VLCPDF_ERR_FILE_ERRORS == status)
			CliPrintWordTable(&cliOutput, cliOptions.szExtractWordsPdf, cliOptions.bByPage);

		CliFreeWordTable(pTable);
		cliOutput.pWordTable = NULL;
	}
	else
	{
		wprintf(L"\n");

		if (cliOptions.szFilePdf[0] != '\0')
			status = vlcpdf_ProcessFile(ctx, cliOptions.szFilePdf);
		else
			status = vlcpdf_ProcessDirectory(ctx, cliOptions.szPath, !(cliOptions.bNoSubDirs));
	}

	if (cliOutput.bWriteError)
		retValue = VLCPDFTOOLS_EXIT_FILE_ERRORS;

	switch (status)
	{
	case VLCPDF_OK:
		break;
	case VLCPDF_ERR_ENCRYPTED:
		if (cliOptions.bQdf || cliOptions.showObject > 0 || cliOptions.bPdfInfo || cliOptions.bShowOutline ||
			cliOptions.bShowAnnotations || cliOptions.bListAttachments || cliOptions.bExtractAttachments)
		{
			retValue = VLCPDFTOOLS_EXIT_FILE_ERRORS;
			const char *szLast = vlcpdf_GetLastError(ctx);
			fprintf(stderr, "ERROR: %s\n", (NULL != szLast && '\0' != szLast[0]) ? szLast : "the PDF is encrypted and could not be decrypted");
		}
		break;
	case VLCPDF_ERR_FILE_ERRORS:
		retValue = VLCPDFTOOLS_EXIT_FILE_ERRORS;
		if (cliOptions.bQdf || cliOptions.showObject > 0 || cliOptions.bPdfInfo)
		{
			const char *szLast = vlcpdf_GetLastError(ctx);
			fprintf(stderr, "ERROR: %s (details in AAA_vlcpdftools_parsing_errors.txt)\n",
					(NULL != szLast && '\0' != szLast[0]) ? szLast : "operation failed");
		}
		break;
	default:
		fprintf(stderr, "ERROR: %s\n", vlcpdf_GetLastError(ctx));
		retValue = EXIT_FAILURE;
		break;
	}

uscita:

	CliFreeWordTable((WordTable *)cliOutput.pWordTable);
	cliOutput.pWordTable = NULL;

	vlcpdf_DestroyContext(ctx);

	if (NULL != cliOutput.fpErrors)
		fclose(cliOutput.fpErrors);

	if (NULL != cliOutput.fpOutput)
	{
		fclose(cliOutput.fpOutput);
		cliOutput.fpOutput = NULL;
	}
	if (retValue != EXIT_SUCCESS && (cliOptions.bQdf || cliOptions.showObject > 0) && cliOptions.szOutputFile[0] != '\0')
	{
		remove(cliOptions.szOutputFile);
	}

	// Rilascio del provider globale OpenSSL: a questo punto tutte le elaborazioni crittografiche sono terminate.
	if (bInitDone)
		vlcpdf_Shutdown();

#if defined(VLCPDFTOOLS_SHOW_TIME)
	if (!(cliOptions.bOptVersionOrHelp) && bTimeStartValid)
	{
		double elapsedReal;
		double elapsedUser;
		double elapsedSystem;
		double cpuUsagePercent;

		if (!getTimes(&mt_end))
		{
			wprintf(L"\nError getTimes(&mt_end) in main.c\n\n");
			retValue = EXIT_FAILURE;
		}
		else
		{
			elapsedReal = mt_end.realTime - mt_start.realTime;
			elapsedUser = mt_end.userTime - mt_start.userTime;
			elapsedSystem = mt_end.systemTime - mt_start.systemTime;

			wprintf(L"\n\n-----------------------------------------------------------------------\n");
			wprintf(L"Execution times (seconds):\n");
			wprintf(L"  Real Time  : %5.5f\n  User Time  : %5.5f\n  System Time: %5.5f\n",
					elapsedReal, elapsedUser, elapsedSystem);

			if (elapsedReal > 0.0)
			{
				cpuUsagePercent = ((elapsedUser + elapsedSystem) / elapsedReal) * 100.0;
				wprintf(L"  Average CPU: %.1f%% (100%% equals one logical CPU)\n\n",
						cpuUsagePercent);
			}
			else
			{
				wprintf(L"  Average CPU: not computable (zero real time)\n\n");
			}

			PrintHardwareInfo();
		}
	}
#else
	wprintf(L"\n\n");
#endif

	return retValue;
}
