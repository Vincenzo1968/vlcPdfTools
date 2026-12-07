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

/* Funzioni di utilita' condivise tra la libreria e il programma a riga di comando:
   lista dei file da elaborare, conversione di stringhe, spezzatura delle parole da cercare. */

#ifndef VLCPDF_UTILS_INCLUDED
#define VLCPDF_UTILS_INCLUDED

#include <stddef.h>
#include <wchar.h>

#include "vlcpdf_internal.h"
#include "scanner.h"

FilesList* addFileToFilesList(FilesList *first, FilesList *newFile);
void freeFilesList(FilesList *first);

#if defined(_WIN64) || defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
void GetErrorString(DWORD err, char *szError, int len);
#endif

FilesList* getFilesRecursive(Params *pParams, char *dirName, int lenOrig, int bNoSubDirs, FilesList* myFilesList);

long GetProcessors(void);

int mySplitWords(Params *pParams, wchar_t *pwszOption);

void checkEndianness(Params *pParams);

char *myWideToUtf8(const wchar_t *pwsz, size_t len, size_t *pOutLen);

#endif /* VLCPDF_UTILS_INCLUDED */
