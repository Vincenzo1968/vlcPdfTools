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

/* Parte del programma a riga di comando: aiuto, versione, opzioni, file di output, informazioni sull'hardware.
   Questi file NON fanno parte della libreria. */

#ifndef VLCPDF_CLI_INCLUDED
#define VLCPDF_CLI_INCLUDED

#include <stdio.h>
#include <stddef.h>
#include <wchar.h>
#include <limits.h>

#include "vlcpdftools.h" // UNICO header della libreria usato dal programma a riga di comando

#define CLI_UNUSED(x) (void)(x)
#define CLI_MAX_STR 1024  // lunghezza massima di un'opzione
#define CLI_MAX_PATH 4096 // buffer per percorsi e parole (UTF-8)

void PrintHelpCommandLine(void);
void PrintVersionInfo(void);

// Opzioni della riga di comando (nessuna dipendenza dai tipi interni della libreria).
typedef struct tagCliOptions
{
	int bOptVersionOrHelp;
	int bNoSubDirs;
	int bSortGlyphs;
	int bLayout;
	int bDehyphenate;
	int nDehyphenateMode;
	int bShowErrors;
	int bShowWarnings;
	int bPrefix;   // --prefix:   le parole cercate sono prefissi
	int bSuffix;   // --suffix:   le parole cercate sono suffissi
	int bContains; // --contains: le parole cercate sono sottostringhe
	int fromPage;
	int toPage;
	int showObject;		// --show-object=N (0 = disattivato, >= 1 = numero oggetto)
	int bRawStream;		// --raw-stream: non decodificare/decomprimere lo stream
	int bHexStream;		// --hex-stream: con --show-object, stampa lo stream come dump esadecimale
	int bQdf;			// --qdf: esporta l'intero PDF in formato QDF
	int bPdfInfo;		// --info: mostra informazioni su trailer, cifratura e metadati
	int bListImages;	// --list-images: elenca le immagini incorporati (come pdfimages -list)
	int bExtractImages; // --extract-images: estrae le immagini incorporate
	int nImgFormat;		// --img-format=all|png|j|ppm (default VLCPDF_IMG_FMT_ALL)
	char szPath[CLI_MAX_PATH];
	char szFilePdf[CLI_MAX_PATH];
	char szOutputFile[CLI_MAX_PATH];
	char szWords[CLI_MAX_PATH];			  // UTF-8, parole separate da spazi
	char szSentence[CLI_MAX_PATH];		  // UTF-8, frase intera (--sentence)
	int bExactSpaces;					  // --exact-spaces (con --sentence)
	char szExtractWordsPdf[CLI_MAX_PATH]; // --extractwordsfrom
	int nWordOrder;						  // --word-order=freq|alpha (0 = freq, 1 = alpha)
	int bByPage;						  // --by-page (with --extractwordsfrom)
	int minWordCount;					  // -c, --min-count=N / --min-max-count=MIN-MAX (0 = disabled)
	int maxWordCount;					  // --min-max-count=MIN-MAX (0 = disabled, >= minWordCount)
	int minWordLength;					  // -l, --min-length=N / --min-max-length=MIN-MAX (0 = disabled)
	int maxWordLength;					  // --min-max-length=MIN-MAX (0 = disabled, >= minWordLength)
	int bShowBBox;						  // --bbox (with --words / --sentence)
	int bShowOutline;					  // --outline
	int bShowAnnotations;				  // --annotations
	int bListAttachments;				  // --list-attachments
	int bExtractAttachments;			  // --extract-attachments
} CliOptions;

int myParseOption(CliOptions *pParams, char *pszOption);
int myParseCommandLine(CliOptions *pParams, int argc, char **argv);

// Crea (senza sovrascrivere) il file di output; *ppFile = NULL in caso di errore.
int MakeAndOpenOutputFile(const char *pszOutputFile, FILE **ppFile);

void PrintHardwareInfo(void);

// Exit codes:
//   0 (EXIT_SUCCESS)  all files processed without errors
//   1 (EXIT_FAILURE)  fatal error or invalid command line
//   2                 at least one file could not be processed (the others have been processed anyway)
#define VLCPDFTOOLS_EXIT_FILE_ERRORS 2

wchar_t *myMultibyteToWidechar(const char *psz, size_t mbslen);

// Uscita del programma a riga di comando: callback che stampano esattamente come prima del refactoring.
// 'pUser' deve essere un puntatore a CliOutput (fpOutput = file di -o, oppure NULL per stampare solo a video).
typedef struct tagCliOutput
{
	vlcpdf_Context *ctx;
	const CliOptions *pOpts;
	FILE *fpOutput; // file di -o (NULL = solo video)
	FILE *fpErrors; // log degli errori, aperto al primo messaggio
	// Solo per --show-object (azzerati dall'inizializzazione di main):
	int bHexStream;			  // --hex-stream
	int bRawStream;			  // --raw-stream
	const char *pszImgFilter; // filtro immagine trovato nel dizionario (lo stream non viene decodificato)
	size_t hexOffset;		  // offset corrente del dump esadecimale
	int bWriteError;		  // set when an output file cannot be written
	void *pWordTable;		  // buffered rows for formatted --extractwordsfrom output
} CliOutput;

void VLCPDF_CALL CliOnMessage(void *pUser, vlcpdf_MessageLevel level, const char *pszFile, const char *pszMessage);
void VLCPDF_CALL CliOnFileStart(void *pUser, const char *pszFile);
void VLCPDF_CALL CliOnPageStart(void *pUser, const char *pszFile, int32_t nPage);
int VLCPDF_CALL CliOnPageText(void *pUser, const char *pszFile, int32_t nPage, const char *pszText, size_t nLen);
int VLCPDF_CALL CliOnWordFound(void *pUser, const char *pszFile, int32_t nPage, const char *pszWord);

typedef struct tagCliImageOutput
{
	FILE *fpList;
	const char *pszPrefix;
	int bHeaderPrinted;
	int totalCount;
} CliImageOutput;

int VLCPDF_CALL CliOnImage(void *pUser, const char *pszFile, const vlcpdf_ImageInfo *info, const unsigned char *data, size_t byteLen);

#endif /* VLCPDF_CLI_INCLUDED */
