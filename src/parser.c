/*    Copyright (C) 2026 Vincenzo Lo Cicero

Author: Vincenzo Lo Cicero.
e-mail: vincenzolocicero68@gmail.com

This file is part of vlcpdftools.

vlcpdftools is free software: you can redistribute it and/or modif
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any side version.

vlcpdftools is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty
MERCHANTABILITY or FITNESS FOR PARTICULAR PURPOSE. See the
GNU General Public License for details.

You should have received a copy of the GNU General Public License
along with vlcpdftools. If not, see <http://www.gnu.org/licenses/>. */

#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>
#include <sys/stat.h>

#if defined(__linux__)
#include <termios.h>
#include <unistd.h>
#endif

#include "vlcpdf_utils.h"
#include "parser.h"
#include "mycrypt.h"
#include "mydecode.h"
#include "myGenHashTable.h"
#include "myInitPredefCMapHT.h"

#include "myUnicodeNFC.h"

#include "cmap/cmap_Adobe-Japan1-7.h"
#include "cmap/cmap_Adobe-CNS1-7.h"
#include "cmap/cmap_Adobe-GB1-6.h"
#include "cmap/cmap_Adobe-Korea1-2.h"
#include "cmap/cmap_Adobe-KR-9.h"
#include "cmap/cmap_Adobe-Manga1-0.h"
#include "cmap/cmap_Adobe-Japan2-0.h"

#include "cmap/cmap_kangxi.h"

typedef struct tagPartialMatchCtx
{
	Params *pParams;
	int nPage;
	const wchar_t *pwszPattern;
	size_t patLen;
	int nMode;
	TernarySearchTree_t *pReported;
} PartialMatchCtx;

static void ReportPasswordWarning(Params *pParams, const wchar_t *pszReason);
static int IsRTLCodepoint(wchar_t c);
static void ReverseRTLRuns(wchar_t *s, size_t len);
static void BidiReset(BidiState *b);
static void BidiEndLine(BidiState *b);
static void BidiVote(BidiState *b, wchar_t prev, wchar_t cur, double prevCol, double curCol);
static void ReverseRange(wchar_t *s, size_t a, size_t b);
static void ReverseLtrRuns(wchar_t *s, size_t len);
static void ReverseRTLPhrases(wchar_t *s, size_t len);
static void ReverseRTLRunsInText(const BidiState *b, wchar_t *text);
static int compare_cid_map(const void *a, const void *b);
static int compare_rad(const void *a, const void *b);
static wchar_t KangxiToIdeograph(wchar_t c);
static int CIDCollectionHasUnicodeMap(const Params *pParams);
static void FreeCryptoInputBuffers(Params *pParams);
static int DecodeActualTextUTF16BE(const unsigned char *pRawBytes, size_t rawBytesLen, wchar_t **ppUnicode, size_t *pUnicodeLen);
static void NormalizeIndicVisualOrder(Params *pParams);
static void ComposeTamilKannadaMatras(Params *pParams);
static void NormalizeBengaliSpuriousSpace(Params *pParams);
static int IsSingleFilePasswordRequest(Params *pParams);
static int AuthenticateCurrentPdf(Params *pParams);
static void FlushAsianRunToTst(Params *pParams, wchar_t *pwszAsianRun, int *pIdxAsianRun);
static void InsertSingleCharToTst(Params *pParams, wchar_t c);
static int GetIndirectArrayRefs(Params *pParams, int objNum, int **ppRefs, int *pnRefs);
static int ParseContentsEntry(Params *pParams, int objNum, int nDepth, int *pnFailedObj);
static int OnPartialMatchWord(const wchar_t *pwszWord, void *pUser);
static int HasAsianChar(const wchar_t *pwsz);
static void ReportFoundWords(Params *pParams, int nPage);
static void FreeFontCacheEntry(FontCacheEntry *e);
static int PdfEncryptHexDigitValue(unsigned char c);
static int IsPdfEncryptHexWhitespace(unsigned char c);
static int CopyEncryptTokenToBytes(const Token *pToken, unsigned char **ppBytes, size_t *pBytesLen);
static int StoreEncryptTopLevelValue(Params *pParams, const char *pszKey);

void SetOnUserPasswordCallback(Params *pParams, OnUserPasswordCallback callback, void *pUser)
{
    if (pParams != NULL)
    {
        pParams->pOnUserPassword = callback;
        pParams->pOnUserPasswordUser = pUser;
    }
}

// Record a warning without placing it as a parsing error.
static void ReportPasswordWarning(Params *pParams, const wchar_t *pszReason)
{
    char *pUtf8Reason = myWideToUtf8(pszReason, wcslen(pszReason), NULL);

    pParams->nTotFilesSkippedForPassword++;

    if ( NULL != pUtf8Reason )
    {
        myReportWarning(pParams, "WARNING: %s", pUtf8Reason);
        free(pUtf8Reason);
    }
}

static int IsRTLCodepoint(wchar_t c)
{
    return (c >= 0x0590 && c <= 0x05FF) ||   // Hebrew 
           (c >= 0x0600 && c <= 0x06FF) ||   // Arabic 
           (c >= 0x0700 && c <= 0x074F) ||   // Syria 
           (c >= 0x0750 && c <= 0x077F) ||   // Arabic Supplement 
           (c >= 0x08A0 && c <= 0x08FF) ||   // Foreign Arab A 
           (c >= 0xFB1D && c <= 0xFDFF) ||   // Present. Forms-A 
           (c >= 0xFE70 && c <= 0xFEFF);     // Present. Forms-B 
}

// In-place reverse each contiguous run of RTL characters in s[0..len-1]. 
static void ReverseRTLRuns(wchar_t *s, size_t len)
{
    size_t i = 0;
    while (i < len)
    {
        if (!IsRTLCodepoint(s[i])) { i++; continue; }

        size_t j = i;
        while (j < len && IsRTLCodepoint(s[j])) j++;

        for (size_t a = i, b = j - 1; a < b; a++, b--)
        {
            wchar_t t = s[a];
            s[a] = s[b];
            s[b] = t;
        }
        i = j;
    }
}

// ------------ Visual/logical Vote per line (Decision by col/ord) ------------ 
// The state (BidiState, in scanner.h) is held in pParams->myBidi: there are no global variables, so multiple
// independent operations can coexist within the same process.
//   pLineVisual: for a given line, 1 = visual order, 0 = logical, -1 = unknown.
static void BidiReset(BidiState *b)
{
    free(b->pLineVisual);
    b->pLineVisual = NULL;
    b->nLines = b->nCap = 0;
    b->nVis = b->nLog = 0;
}

// Closes the current line and records the verdict. 
static void BidiEndLine(BidiState *b)
{
    if (b->nLines == b->nCap)
    {
        size_t nc = b->nCap ? b->nCap * 2 : 64;
        int *p = (int*)realloc(b->pLineVisual, nc * sizeof(int));
        if (p == NULL) { b->nVis = b->nLog = 0; return; }
        b->pLineVisual = p;
        b->nCap = nc;
    }
    b->pLineVisual[b->nLines++] =
        (b->nVis > b->nLog) ? 1 : (b->nLog > b->nVis ? 0 : -1);
    b->nVis = b->nLog = 0;
}

// Vote: two consecutive RTL glifi in the stream. with growing -> visual order. 
static void BidiVote(BidiState *b, wchar_t prev, wchar_t cur, double prevCol, double curCol)
{
    if (!IsRTLCodepoint(prev) || !IsRTLCodepoint(cur)) return;
    if      (curCol > prevCol + 0.5) b->nVis++;
    else if (curCol + 0.5 < prevCol) b->nLog++;
}

static void ReverseRange(wchar_t *s, size_t a, size_t b)   // extremes included 
{
    while (a < b) { wchar_t t = s[a]; s[a] = s[b]; s[b] = t; a++; b--; }
}

// After the reversal of a whole line, it puts straight numbers and Latin. 
static void ReverseLtrRuns(wchar_t *s, size_t len)
{
    size_t i = 0;
    while (i < len)
    {
        wchar_t c = s[i];
        if (!((c >= L'0' && c <= L'9') || (c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z')))
        { i++; continue; }
        size_t j = i;
        while (j < len && ((s[j] >= L'0' && s[j] <= L'9') ||
                           (s[j] >= L'A' && s[j] <= L'Z') ||
                           (s[j] >= L'a' && s[j] <= L'z'))) j++;
        ReverseRange(s, i, j - 1);
        i = j;
    }
}

// Mixed row in visual order: reverse each "frase" RTL, indoor spaces included,
// so the order of words changes. 
static void ReverseRTLPhrases(wchar_t *s, size_t len)
{
    size_t i = 0;
    while (i < len)
    {
        if (!IsRTLCodepoint(s[i])) { i++; continue; }
        size_t j = i, last = i;
        while (j < len)
        {
            if (IsRTLCodepoint(s[j])) { last = j; j++; }
            else if (s[j] == L' ') j++;
            else break;
        }
        ReverseRange(s, i, last);
        i = last + 1;
    }
}

static void ReverseRTLRunsInText(const BidiState *b, wchar_t *text)
{
    if (text == NULL) return;

    // The verdicts only apply if the number of rows coincides. 
    size_t nl = 1;
    for (wchar_t *p = text; *p; p++) if (*p == L'\n') nl++;
    int useVotes = (b->pLineVisual != NULL && nl == b->nLines);

    size_t lineIdx = 0;
    wchar_t *lineStart = text;
    while (*lineStart)
    {
        wchar_t *lineEnd = lineStart;
        while (*lineEnd && *lineEnd != L'\n' && *lineEnd != L'\r')
            lineEnd++;

        size_t len = (size_t)(lineEnd - lineStart);

        size_t first = 0;
        while (first < len && (lineStart[first] == L' ' || lineStart[first] == L'\t'))
            first++;
        size_t last = 0;
        if (len > 0)
        {
            last = len - 1;
            while (last > first && (lineStart[last] == L' ' || lineStart[last] == L'\t'))
                last--;
        }

        size_t rtlCount = 0, ltrCount = 0;
        for (size_t k = 0; k < len; k++)
        {
            wchar_t ch = lineStart[k];
            if (IsRTLCodepoint(ch)) rtlCount++;
            else if ((ch >= L'A' && ch <= L'Z') || (ch >= L'a' && ch <= L'z')) ltrCount++;
        }

        int verdict = (useVotes && lineIdx < b->nLines) ? b->pLineVisual[lineIdx] : -1;

        if (rtlCount > 0)
        {
            if (verdict == 0)
            {
                // stream already in logical order: do not touch 
            }
            else if (verdict == 1)
            {
                if (rtlCount > ltrCount)
                {
                    ReverseRange(lineStart, first, last);
                    ReverseLtrRuns(lineStart + first, last - first + 1);
                }
                else
                    ReverseRTLPhrases(lineStart, len);
            }
            else if (rtlCount > ltrCount)
            {
                /* no vote: previous punctuation */
                wchar_t firstCh = (first < len) ? lineStart[first] : 0;
                wchar_t lastCh  = (last  < len) ? lineStart[last]  : 0;
                int firstIsPunct = (firstCh == L'.' || firstCh == L'!' || firstCh == L'?' ||
                                    firstCh == L',' || firstCh == L';' || firstCh == L':' ||
                                    firstCh == 0x060C || firstCh == 0x061B ||
                                    firstCh == 0x061F || firstCh == 0x05C3);
                int lastIsPunct  = (lastCh == L'.' || lastCh == L'!' || lastCh == L'?' ||
                                    lastCh == L',' || lastCh == L';' || lastCh == L':' ||
                                    lastCh == 0x060C || lastCh == 0x061B ||
                                    lastCh == 0x061F || lastCh == 0x05C3);
                if (firstIsPunct && !lastIsPunct)
                    ReverseRange(lineStart, 0, len - 1);
            }
            else
                ReverseRTLRuns(lineStart, len);
        }

        lineIdx++;
        if (*lineEnd == L'\0') break;
        if (*lineEnd == L'\r' && lineEnd[1] == L'\n') lineEnd += 2;
        else lineEnd++;
        lineStart = lineEnd;
    }
}

void getSurrogateLeadTrail(wchar_t codepoint, uint16_t *pLead, uint16_t *pTrail)
{
	*pLead = LEAD_OFFSET + (codepoint >> 10);
	*pTrail = LO_SURROGATE_START + (codepoint & 0x3FF);
}

uint32_t getSurrogateCodePoint(uint16_t lead, uint16_t trail)
{
	uint32_t codepoint = (lead << 10) + trail + SURROGATE_OFFSET;

	return codepoint;
}

static int compare_cid_map(const void *a, const void *b)
{
    const CidToUnicodeMap *mapA = (const CidToUnicodeMap *)a;
    const CidToUnicodeMap *mapB = (const CidToUnicodeMap *)b;
    return (mapA->cid - mapB->cid);
}

static int compare_rad(const void *a, const void *b)
{
    const RadToIdeograph *ra = (const RadToIdeograph *)a;
    const RadToIdeograph *rb = (const RadToIdeograph *)b;
    return (int)ra->from - (int)rb->from;
}

static wchar_t KangxiToIdeograph(wchar_t c)
{
    RadToIdeograph key;
    key.from = c;
    key.to   = 0;

    RadToIdeograph *found = (RadToIdeograph *)bsearch(
        &key, kangxi_map, KANGXI_MAP_SIZE, sizeof(RadToIdeograph), compare_rad);

    if (found != NULL)
        return found->to;
    return c;
}

// Returns 1 if the font belongs to a character collection (Adobe-Japan1, GB1, ...) for which ConvertCIDToUnicode
// knows the CID-to-Unicode mapping table. For other fonts (for example, the GlyphLessFont used by OCR engines,
// or cases with an empty CIDOrdering or 'Identity'), a /ToUnicode entry where CID == Unicode
// represents an actual mapping, rather than an "unmapped" CID.
static int CIDCollectionHasUnicodeMap(const Params *pParams)
{
    return ( strncmp(pParams->szCIDOrdering, "Japan1",  6) == 0 ||
             strncmp(pParams->szCIDOrdering, "CNS1",    4) == 0 ||
             strncmp(pParams->szCIDOrdering, "GB1",     3) == 0 ||
             strncmp(pParams->szCIDOrdering, "Korea1",  6) == 0 ||
             strncmp(pParams->szCIDOrdering, "KR",      2) == 0 ||
             strncmp(pParams->szCIDOrdering, "Manga1",  6) == 0 ||
             strncmp(pParams->szCIDOrdering, "Japan2",  6) == 0 );
}

wchar_t ConvertCIDToUnicode(Params *pParams, int cid)
{
    CidToUnicodeMap key;
    key.cid = cid;

    const CidToUnicodeMap *map = NULL;
    size_t n = 0;

    // 0xFFFD (65533) is the Unicode replacement character: if it comes here,
    // means we're trying to convert a "notdef" already replaced.
    // We return it silently without warning. 
    if (cid == 0xFFFD)
    {
        return 0xFFFD;
    }
    else if (cid == 0)
    {
        return L' ';
    }

    if ( strncmp(pParams->szCIDOrdering, "Japan1",  6) == 0 )  { map = japan1_full_map;  n = JAPAN1_FULL_MAP_SIZE; }
    else if ( strncmp(pParams->szCIDOrdering, "CNS1",  4) == 0 )  { map = cns1_full_map;    n = CNS1_FULL_MAP_SIZE; }
    else if ( strncmp(pParams->szCIDOrdering, "GB1",   3) == 0 )  { map = gb1_full_map;     n = GB1_FULL_MAP_SIZE; }
    else if ( strncmp(pParams->szCIDOrdering, "Korea1",7) == 0 )  { map = korea1_full_map;  n = KOREA1_FULL_MAP_SIZE; }
    else if ( strncmp(pParams->szCIDOrdering, "KR",    2) == 0 )  { map = kr_full_map;      n = KR_FULL_MAP_SIZE; }
    else if ( strncmp(pParams->szCIDOrdering, "Manga1",6) == 0 )  { map = manga1_full_map;  n = MANGA1_FULL_MAP_SIZE; }
    else if ( strncmp(pParams->szCIDOrdering, "Japan2",6) == 0 )  { map = japan2_full_map;  n = JAPAN2_FULL_MAP_SIZE; }
    else
    {
        return 0xFFFD;
    }

    CidToUnicodeMap *found = (CidToUnicodeMap *)bsearch(&key, map, n, sizeof(CidToUnicodeMap), compare_cid_map);
    if ( found != NULL )
    {
        wchar_t c = found->unicode;
        if ( c == 0xFFFF || c == 0xFFFE || c == 0x0000 )
            return L' ';
        if ( c >= 0xD800 && c <= 0xDFFF )
            return 0xFFFD;
        return c;
    }

    return 0xFFFD;
}


// It recognizes UTF-16 (H or V), Uni*UTF16*.
int IsUTF16Encoding(const char *szEncoding)
{
    if (NULL == szEncoding) return 0;
    return (NULL != strstr(szEncoding, "UTF16"));
}

/*
program : decl_list code_block;
decl_list : {decl};
decl : type var_list ';'
		| T_KW_ARRAY T_ID '[' T_INT_LITERAL ']' {'[' T_INT_LITERAL ']'} T_KW_OF type ';'
		;
type : T_KW_INT | T_KW_REAL | T_KW_BOOL | T_KW_STRING;
var_list : T_ID ['=' expr] {',' T_ID['=' expr]};
code_block : T_BEGIN stmt_list T_END;
stmt_list : {stmt};
stmt : T_KW_PRINT expr ';'
		| T_KW_READ expr ';'
		| T_KW_WHILE '(' expr ')' stmt
		| T_KW_DO stmt T_KW_WHILE '(' expr ')'
		| T_KW_IF '(' expr ')' stmt [T_KW_ELSE stmt]
		| T_BEGIN stmt_list T_END
		| T_ID {'[' expr ']'} '=' expr ';'
		;
expr  : expr1 {('&' | '|') expr1};
expr1 : expr2 {relop expr2};
expr2 : expr3 {addop expr3};
expr3 : expr4 {mulop expr4};
expr4 : T_INT_LITERAL
		| T_REAL_LITERAL
		| T_STRING_LITERAL
		| T_KW_TRUE
		| T_KW_FALSE
		| '(' expr ')'
		| '-' expr
		| '!' expr
		| T_ID {'[' expr ']'}
		;
*/

/*
obj        : T_INT_LITERAL T_INT_LITERAL T_KW_OBJ objbody T_KW_ENDOBJ;
objbody    : objitem {objitem};
objitem    : T_KW_TRUE
           | T_KW_FALSE
           | T_KW_NULL
           | T_KW_STREAM
           | T_KW_ENDSTREAM
           | T_INT_LITERAL
           | T_REAL_LITERAL
           | T_STRING_LITERAL
           | T_STRING_HEXADECIMAL
           | T_NAME
           | array
           | dictionary
           ;
array      : T_QOPAREN {objitem} T_QCPAREN;
dictionary : T_DICT_BEGIN {T_NAME objitem [ T_INT_LITERAL T_KW_R ]} T_DICT_END;
dictionary : T_DICT_BEGIN {T_NAME objitem} T_DICT_END;
*/

// -----------------------------------------------------------------------------------------------------------

/*
pagetree          : T_INT_LITERAL T_INT_LITERAL T_KW_OBJ pagetreebody T_KW_ENDOBJ;
pagetreebody      : T_DICT_BEGIN pagetreeitems T_DICT_END;
pagetreeitems     : {T_NAME pagetreeobj};
pagetreeobj       : T_NAME
                  | T_INT_LITERAL [ T_INT_LITERAL T_KW_R ]
                  | T_STRING_LITERAL
                  | T_STRING_HEXADECIMAL
                  | T_QOPAREN pagetreearrayobjs T_QCPAREN
                  | T_DICT_BEGIN pagetreedictobjs T_DICT_END
                  ;
pagetreearrayobjs : {T_INT_LITERAL T_INT_LITERAL T_KW_R};
pagetreedictobjs  : {T_NAME pagetreeobj};
*/

// -----------------------------------------------------------------------------------------------------------

/*
contentxobj         : T_INT_LITERAL T_INT_LITERAL T_KW_OBJ contentxobjbody T_KW_ENDOBJ;
contentxobjbody     : T_DICT_BEGIN xobjstreamdictitems T_DICT_END T_KW_STREAM T_STRING T_KW_ENDSTREAM;
xobjstreamdictitems : T_NAME xobjcontentkeyvalue {T_NAME xobjcontentkeyvalue};
xobjcontentkeyvalue : T_INT_LITERAL [ T_INT_LITERAL T_KW_R ]
                    | T_NAME
                    | T_STRING_LITERAL
                    | T_STRING_HEXADECIMAL
                    | T_STRING
                    | xobjcontentkeyarray
                    | xobjcontentkeydict
                    ;
xobjcontentkeyarray : T_QOPAREN { T_INT_LITERAL | T_REAL_LITERAL} T_QCPAREN;
xobjcontentkeydict  : T_DICT_BEGIN T_NAME xobjcontentkeyvalue { T_NAME xobjcontentkeyvalue } T_DICT_END;
*/

// -----------------------------------------------------------------------------------------------------------


/*
encryptobj         : T_INT_LITERAL T_INT_LITERAL T_KW_OBJ encryptobjbody T_KW_ENDOBJ;
encryptobjbody     : T_DICT_BEGIN encryptobjdictitems T_DICT_END;
encryptobjdictitems : T_NAME encryptobjkeyvalue {T_NAME encryptobjkeyvalue};
encryptobjkeyvalue : T_INT_LITERAL [ T_INT_LITERAL T_KW_R ]
                          | T_NAME
                          | TSTRING_LITERAL
                          | T_STRING_HEXADECIMAL
						  | T_KW_TRUE
		                  | T_KW_FALSE
                          | encryptobjkeydict
                          ;
encryptobjkeydict  : T_DICT_BEGIN { T_NAME encryptobjkeyvalue } T_DICT_END;
*/


/*
contentfontobj         : T_INT_LITERAL T_INT_LITERAL T_KW_OBJ contentfontobjbody T_KW_ENDOBJ;
contentfontobjbody     : T_DICT_BEGIN fontobjstreamdictitems T_DICT_END;
fontobjstreamdictitems : T_NAME fontobjcontentkeyvalue {T_NAME fontobjcontentkeyvalue};
fontobjcontentkeyvalue : T_INT_LITERAL [ T_INT_LITERAL T_KW_R ]
                       | T_NAME
                       | fontobjcontentkeyarray
                       | fontobjcontentkeydict
                       ;
fontobjcontentkeyarray : T_QOPAREN { T_INT_LITERAL | T_REAL_LITERAL} T_QCPAREN;
fontobjcontentkeydict  : T_DICT_BEGIN { T_NAME fontobjcontentkeyvalue } T_DICT_END;
*/

/* encodingobj: T INT LITERAL T INT LITERAL T KW OBJ encodingobjbody T KW ENDOBJ;
encodingobjbody: T NAME | T DICT BEGIN encodingobjdictitems T DICT END;
encodingobjdictitems:
encodingobjdictitemskeyvalues: T NAME
| encodingobjarray
;
encodingobjarray: T QOPAREN {T INT LITERAL T NAME {T NAME} T QCPAREN; */

// -----------------------------------------------------------------------------------------------------------

/*
contentobj              : T_INT_LITERAL T_INT_LITERAL T_KW_OBJ contentobjbody T_KW_ENDOBJ;
contentobjbody          : T_DICT_BEGIN streamdictitems T_DICT_END T_KW_STREAM T_STRING T_KW_ENDSTREAM;
streamdictitems         : T_NAME contentkeyvalue {T_NAME contentkeyvalue};
contentkeyvalue         : T_INT_LITERAL [ T_INT_LITERAL T_KW_R ]
                        | T_NAME
                        | T_STRING_LITERAL
                        | T_STRING_HEXADECIMAL
                        | TSTRING
                        | contentkeyarray
                        | contentkeydict
                        ;
contentkeyarray         : T_QOPAREN ({TNAME} | {T_KW_NULL | contentkeydict}) T_QCPAREN;
contentkeydict          : T_DICT_BEGIN T_NAME contentkeyvalueinternal { T_NAME contentkeyvalueinternal } T_DICT_END;
contentkeyvalueinternal : T_INT_LITERAL [ T_INT_LITERAL T_KW_R ]
                        | T_NAME
                        | T_STRING_LITERAL
                        | T_STRING_HEXADECIMAL
                        | TSTRING
                        | T_KW_TRUE
                        | T_KW_FALSE
                        | T_REAL_LITERAL
                        | contentkeyarrayinternal
                        | contentkeydict
                        ;
*/

// -----------------------------------------------------------------------------------------------------------

int myOnScopeTraverse(const void* key, uint32_t keySize, void* data, uint32_t dataSize, uint32_t bContentAlreadyProcessed)
{
	int* pData = NULL;

	pData = (int*)data;

	if ( NULL != pData )
		wprintf(L"\tmyOnScopeTraverse: Key -> '%s' keysize = %d <-> Data -> ObjectRef = '%d 0 R' dataSize = %d\n", (char*)key, keySize, *pData, dataSize);
	else
		wprintf(L"\tmyOnScopeTraverse: Key -> '%s' keysize = %d\n", (char*)key, keySize);

	if ( !bContentAlreadyProcessed )
	{
		wprintf(L"\tmyOnScopeTraverse: Content to be processed\n");
	}
	else
	{
		wprintf(L"\tmyOnScopeTraverse: Content ALREADY PROCESSED\n");
	}

	return 1;
}

// -----------------------------------------------------------------------------------------------------------

void PrintTokenHex(const Token *pToken)
{
    int i;

    if (pToken == NULL)
    {
        wprintf(L"(Token NULL)");
        return;
    }

    if (pToken->vString == NULL)
    {
        wprintf(L"(vString NULL)");
        return;
    }

    if (pToken->vStringLen < 0)
    {
        wprintf(L"(invalid length)");
        return;
    }

    wprintf(L"len=%d hex=<", pToken->vStringLen);

    for (i = 0; i < pToken->vStringLen; i++)
    {
        wprintf(
            L"%02X",
            (unsigned int)(unsigned char)pToken->vString[i]);
    }

    wprintf(L">");
}

void PrintToken(Token *pToken, char cCarattereIniziale, char cCarattereFinale, int bPrintACapo)
{
	if ( cCarattereIniziale != '\0' )
		wprintf(L"%c", cCarattereIniziale);

	switch ( pToken->Type )
	{
		case T_NAME:
			wprintf(L"T_NAME = '%s'", pToken->vString);
			break;
		case T_STRING:
			wprintf(L"T_STRING = '%s'", pToken->vString);
			break;
		case T_STRING_LITERAL:
			wprintf(L"T_STRING_LITERAL = '%s'", pToken->vString);
			break;
		case T_STRING_HEXADECIMAL:
			wprintf(L"T_STRING_HEXADECIMAL = '%s'", pToken->vString);
			break;
		case T_INT_LITERAL:
			wprintf(L"T_INT_LITERAL = %d", pToken->vInt);
			break;
		case T_REAL_LITERAL:
			wprintf(L"T_REAL_LITERAL = %f", pToken->vDouble);
			break;
		case T_KW_NULL:
			wprintf(L"T_KW_NULL");
			break;
		case T_KW_TRUE:
			wprintf(L"T_KW_TRUE");
			break;
		case T_KW_FALSE:
			wprintf(L"T_KW_FALSE");
			break;
		case T_ERROR:
			wprintf(L"T_ERROR");
			break;
		case T_UNKNOWN:
			wprintf(L"T_UNKNOWN");
			break;
		case T_EOF:
			wprintf(L"T_EOF");
			break;
		case T_OPAREN:		// '('
			wprintf(L"T_OPAREN = '('");
			break;
		case T_CPAREN:		// ')'
			wprintf(L"T_CPAREN = ')'");
			break;
		case T_QOPAREN:		// '['
			wprintf(L"T_QOPAREN ");
			break;
		case T_QCPAREN:		// ']'
			wprintf(L"T_QCPAREN ");
			break;
		case T_DICT_BEGIN:   // "<<"
			wprintf(L"T_DICT_BEGIN = '<<'");
			break;
		case T_DICT_END:     // ">>"
			wprintf(L"T_DICT_END = '>>'");
			break;
		case T_KW_OBJ:
			wprintf(L"T_KW_OBJ");
			break;
		case T_KW_ENDOBJ:
			wprintf(L"T_KW_ENDOBJ");
			break;
		case T_KW_STREAM:
			wprintf(L"T_KW_STREAM");
			break;
		case T_KW_ENDSTREAM:
			wprintf(L"T_KW_ENDSTREAM");
			break;
		case T_KW_R:
			wprintf(L"T_KW_R");
			break;
		case T_CONTENT_LQUOTE:   // "<"
			wprintf(L"T_CONTENT_LQUOTE = '<'");
			break;
		case T_CONTENT_RQUOTE:   // ">"
			wprintf(L"T_CONTENT_RQUOTE = '>'");
			break;
		case T_CONTENT_OP_Do:
			wprintf(L"T_CONTENT_OP_Do = 'Do'");
			break;
		case T_CONTENT_OP_BT:
			wprintf(L"T_CONTENT_OP_BT = 'BT -> Begin Text'");
			break;
		case T_CONTENT_OP_ET:
			wprintf(L"T_CONTENT_OP_ET = 'ET -> End Text'");
			break;
		case T_CONTENT_OP_TD:
			wprintf(L"T_CONTENT_OP_TD = 'TD'");
			break;
		case T_CONTENT_OP_Td:
			wprintf(L"T_CONTENT_OP_Td = 'Td'");
			break;
		case T_CONTENT_OP_Tm:
			wprintf(L"T_CONTENT_OP_Tm = 'Tm'");
			break;
		case T_CONTENT_OP_TSTAR:
			wprintf(L"T_CONTENT_OP_TSTAR = 'T*'");
			break;
		case T_CONTENT_OP_TJ:
			wprintf(L"T_CONTENT_OP_TJ = 'TJ'");
			break;
		case T_CONTENT_OP_Tj:
			wprintf(L"T_CONTENT_OP_Tj = 'Tj'");
			break;
		case T_CONTENT_OP_SINGLEQUOTE:
			wprintf(L"T_CONTENT_OP_SINGLEQUOTE = '");
			break;
		case T_CONTENT_OP_DOUBLEQUOTE:
			wprintf(L"T_CONTENT_OP_DOUBLEQUOTE = '\"'");
			break;
		case T_CONTENT_OP_Tf:
			wprintf(L"T_CONTENT_OP_Tf = 'Tf'");
			break;
		case T_CONTENT_OP_Tc:
			wprintf(L"T_CONTENT_OP_Tc = 'Tc'");
			break;
		case T_CONTENT_OP_Tw:
			wprintf(L"T_CONTENT_OP_Tw = 'Tw'");
			break;
		case T_CONTENT_OP_Tz:
			wprintf(L"T_CONTENT_OP_Tz = 'Tz'");
			break;
		case T_CONTENT_OP_TL:
			wprintf(L"T_CONTENT_OP_TL = 'TL'");
			break;
		case T_CONTENT_OP_Ts:
			wprintf(L"T_CONTENT_OP_Ts = 'Ts'");
			break;
		case T_CONTENT_OP_Tr:
			wprintf(L"T_CONTENT_OP_Tr = 'Tr'");
			break;
		case T_CONTENT_OP_begincodespacerange:
			wprintf(L"T_CONTENT_OP_begincodespacerange = 'begincodespacerange'");
			break;
		case T_CONTENT_OP_endcodespacerange:
			wprintf(L"T_CONTENT_OP_endcodespacerange = 'endcodespacerange'");
			break;
		case T_CONTENT_OP_beginbfchar:
			wprintf(L"T_CONTENT_OP_beginbfchar = 'beginbfchar'");
			break;
		case T_CONTENT_OP_endbfchar:
			wprintf(L"T_CONTENT_OP_endbfchar = 'endbfchar'");
			break;
		case T_CONTENT_OP_beginbfrange:
			wprintf(L"T_CONTENT_OP_beginbfrange = 'beginbfrange'");
			break;
		case T_CONTENT_OP_endbfrange:
			wprintf(L"T_CONTENT_OP_endbfrange = 'endbfrange'");
			break;
		case T_CONTENT_OP_begincidchar:
			wprintf(L"T_CONTENT_OP_begincidchar = 'begincidchar'");
			break;
		case T_CONTENT_OP_endcidchar:
			wprintf(L"T_CONTENT_OP_endcidchar = 'endcidchar'");
			break;
		case T_CONTENT_OP_begincidrange:
			wprintf(L"T_CONTENT_OP_begincidrange = 'begincidrange'");
			break;
		case T_CONTENT_OP_endcidrange:
			wprintf(L"T_CONTENT_OP_endcidrange = 'endcidrange'");
			break;
		case T_CONTENT_OP_beginnotdefrange:
			wprintf(L"T_CONTENT_OP_beginnotdefrange = 'beginnotdefrange'");
			break;
		case T_CONTENT_OP_endnotdefrange:
			wprintf(L"T_CONTENT_OP_endnotdefrange = 'endnotdefrange'");
			break;
		case T_LEFT_CURLY_BRACKET:
			wprintf(L"T_LEFT_CURLY_BRACKET = '{'");
			break;
		case T_RIGHT_CURLY_BRACKET:
			wprintf(L"T_RIGHT_CURLY_BRACKET = '}'");
			break;
		case T_VOID_STRING:
			wprintf(L"T_VOID_STRING");
			break;
		case T_CONTENT_OP_cm:
			wprintf(L"T_CONTENT_OP_cm = 'cm'");
			break;
		case T_CONTENT_OP_q:
			wprintf(L"T_CONTENT_OP_q = 'q'");
			break;
		case T_CONTENT_OP_Q:
			wprintf(L"T_CONTENT_OP_Q = 'Q'");
			break;
		case T_CONTENT_OP_MP:
			wprintf(L"T_CONTENT_OP_MP = 'MP'");
			break;
		case T_CONTENT_OP_DP:
			wprintf(L"T_CONTENT_OP_DP = 'DP'");
			break;
		case T_CONTENT_OP_BMC:
			wprintf(L"T_CONTENT_OP_BMC = 'BMC'");
			break;
		case T_CONTENT_OP_BDC:
			wprintf(L"T_CONTENT_OP_BDC = 'BDC'");
			break;
		case T_CONTENT_OP_EMC:
			wprintf(L"T_CONTENT_OP_EMV = 'EMC'");
			break;
		case T_CONTENT_OP_w:
			wprintf(L"T_CONTENT_OP_w = 'w'");
			break;
		case T_CONTENT_OP_J:
			wprintf(L"T_CONTENT_OP_J = 'J'");
			break;
		case T_CONTENT_OP_j:
			wprintf(L"T_CONTENT_OP_j = 'j'");
			break;
		case T_CONTENT_OP_M:
			wprintf(L"T_CONTENT_OP_M = 'M'");
			break;
		case T_CONTENT_OP_d:
			wprintf(L"T_CONTENT_OP_d = 'd'");
			break;
		case T_CONTENT_OP_ri:
			wprintf(L"T_CONTENT_OP_ri = 'ri'");
			break;
		case T_CONTENT_OP_i:
			wprintf(L"T_CONTENT_OP_i = 'i'");
			break;
		case T_CONTENT_OP_gs:
			wprintf(L"T_CONTENT_OP_gs = 'gs'");
			break;
		case T_CONTENT_OP_BI:
			wprintf(L"T_CONTENT_OP_BI = 'BI'");
			break;
		case T_CONTENT_OP_ID:
			wprintf(L"T_CONTENT_OP_ID = 'ID'");
			break;
		case T_CONTENT_OP_EI:
			wprintf(L"T_CONTENT_OP_EI = 'EI'");
			break;
		case T_CONTENT_OP_BX:
			wprintf(L"T_CONTENT_OP_EI = 'BX'");
			break;
		case T_CONTENT_OP_EX:
			wprintf(L"T_CONTENT_OP_EX = 'EX'");
			break;
		case T_CONTENT_OP_m:
			wprintf(L"T_CONTENT_OP_m = 'm");
			break;
		case T_CONTENT_OP_l:
			wprintf(L"T_CONTENT_OP_l = 'l'");
			break;
		case T_CONTENT_OP_c:
			wprintf(L"T_CONTENT_OP_c = 'c'");
			break;
		case T_CONTENT_OP_v:
			wprintf(L"T_CONTENT_OP_v = 'v'");
			break;
		case T_CONTENT_OP_y:
			wprintf(L"T_CONTENT_OP_y = 'y'");
			break;
		case T_CONTENT_OP_h:
			wprintf(L"T_CONTENT_OP_h = 'h'");
			break;
		case T_CONTENT_OP_re:
			wprintf(L"T_CONTENT_OP_re = 're'");
			break;
		case T_CONTENT_OP_S:
			wprintf(L"T_CONTENT_OP_S = 'S'");
			break;
		case T_CONTENT_OP_s:
			wprintf(L"T_CONTENT_OP_s = 's'");
			break;
		case T_CONTENT_OP_f:
			wprintf(L"T_CONTENT_OP_f = 'f'");
			break;
		case T_CONTENT_OP_F:
			wprintf(L"T_CONTENT_OP_F = 'F'");
			break;
		case T_CONTENT_OP_fSTAR:
			wprintf(L"T_CONTENT_OP_fSTAR = 'f*'");
			break;
		case T_CONTENT_OP_B:
			wprintf(L"T_CONTENT_OP_B = 'B'");
			break;
		case T_CONTENT_OP_BSTAR:
			wprintf(L"T_CONTENT_OP_BSTAR = 'B*'");
			break;
		case T_CONTENT_OP_b:
			wprintf(L"T_CONTENT_OP_b = 'b'");
			break;
		case T_CONTENT_OP_bSTAR:
			wprintf(L"T_CONTENT_OP_bSTAR = 'b*'");
			break;
		case T_CONTENT_OP_n:
			wprintf(L"T_CONTENT_OP_n = 'n'");
			break;
		case T_CONTENT_OP_W:
			wprintf(L"T_CONTENT_OP_W = 'W'");
			break;
		case T_CONTENT_OP_WSTAR:
			wprintf(L"T_CONTENT_OP_WSTAR = 'W*'");
			break;
		case T_CONTENT_OP_d0:
			wprintf(L"T_CONTENT_OP_d0 = 'd0'");
			break;
		case T_CONTENT_OP_d1:
			wprintf(L"T_CONTENT_OP_d1 = 'd1'");
			break;
		case T_CONTENT_OP_CS:
			wprintf(L"T_CONTENT_OP_CS = 'CS'");
			break;
		case T_CONTENT_OP_cs:
			wprintf(L"T_CONTENT_OP_cs = 'cs'");
			break;
		case T_CONTENT_OP_SC:
			wprintf(L"T_CONTENT_OP_sc = 'sc'");
			break;
		case T_CONTENT_OP_SCN:
			wprintf(L"T_CONTENT_OP_SCN = 'SCN'");
			break;
		case T_CONTENT_OP_sc:
			wprintf(L"T_CONTENT_OP_sc = 'sc'");
			break;
		case T_CONTENT_OP_scn:
			wprintf(L"T_CONTENT_OP_scn = 'scn'");
			break;
		case T_CONTENT_OP_G:
			wprintf(L"T_CONTENT_OP_G = 'G'");
			break;
		case T_CONTENT_OP_g:
			wprintf(L"T_CONTENT_OP_g = 'g'");
			break;
		case T_CONTENT_OP_RG:
			wprintf(L"T_CONTENT_OP_RG = 'RG'");
			break;
		case T_CONTENT_OP_rg:
			wprintf(L"T_CONTENT_OP_rg = 'rg'");
			break;
		case T_CONTENT_OP_K:
			wprintf(L"T_CONTENT_OP_K = 'K'");
			break;
		case T_CONTENT_OP_k:
			wprintf(L"T_CONTENT_OP_k = 'k'");
			break;
		case T_CONTENT_OP_sh:
			wprintf(L"T_CONTENT_OP_sh = 'sh'");
			break;
		default:
			wprintf(L"TOKEN no. -> %d", pToken->Type);
			break;
	}

	if ( cCarattereFinale != '\0' )
		wprintf(L"%c", cCarattereFinale);

	if ( bPrintACapo )
		wprintf(L"\n");
}

// --------------------------------------------------------------------------------------------------------------------------------

int myGenOnTraverseForFreeData(const void* pKey, uint32_t keysize, void* pData, uint32_t dataSize)
{
	MyPredefinedCMapDef *pmyData = (MyPredefinedCMapDef*)pData;

	UNUSED(pKey);
	UNUSED(keysize);
	UNUSED(dataSize);

	if ( NULL != pmyData->pszDecodedStream )
	{
		free(pmyData->pszDecodedStream);
		pmyData->pszDecodedStream = NULL;
	}

	return 1;
}

int myPrintLastBlock(Params *pParams)
{
	int retValue = 1;

	int bytereads = 0;
	unsigned char szTemp[BLOCK_SIZE];

	if ( fseek(pParams->fp, 0, SEEK_END) )
	{
		snprintf(pParams->szError, 8192, "Error ReadTrailer: fseek 1\n");
		myShowErrorMessage(pParams, pParams->szError, 1);
		return 0;
	}

	pParams->dimFile = ftell(pParams->fp);
	if ( pParams->dimFile <= 0 )
	{
		return 0;
	}

	wprintf(L"ReadTrailer: dimFile = %d\n", pParams->dimFile);

	if ( pParams->dimFile >= BLOCK_SIZE )
	{
		if ( fseek(pParams->fp, -BLOCK_SIZE, SEEK_CUR) )
		{
			snprintf(pParams->szError, 8192, "Error ReadTrailer: fseek 1\n");
			myShowErrorMessage(pParams, pParams->szError, 1);
			return 0;
		}
	}
	else
	{
		if ( fseek(pParams->fp, 0, SEEK_SET) )
		{
			snprintf(pParams->szError, 8192, "Error ReadTrailer: fseek 2\n");
			myShowErrorMessage(pParams, pParams->szError, 1);
			return 0;
		}
	}

	bytereads = fread(szTemp, 1, BLOCK_SIZE, pParams->fp);

	wprintf(L"\n\nReadTrailer: bytes read for szTemp -> %d\n", bytereads);
	wprintf(L"LAST BLOCK OF FILE -> <");
	for ( int i = 0; i < bytereads; i++ )
	{
		if ( (szTemp[i] >= 32 || szTemp[i] == '\n') && (szTemp[i] != 127 && szTemp[i] != 129 && szTemp[i] != 141 && szTemp[i] != 143 && szTemp[i] != 144 && szTemp[i] != 157) )
		{
			wprintf(L"%c", szTemp[i]);
		}
		else
		{
			wprintf(L"@<%u>@", szTemp[i]);
		}
	}
	wprintf(L">\n\n");

	return retValue;
}

int getObjsOffsets(Params *pParams, char *pszFileName)
{
	int retValue = 1;
	FILE *fp = NULL;
	size_t bytesRead = 0;
	uint32_t curPos = 0;
	unsigned char myBlock[BLOCK_SIZE];
	unsigned char myPrevBlock[BLOCK_SIZE];

	unsigned char c;
	unsigned char lexeme[128];

	unsigned char NumberLexeme[128];
	int idxNumberLexeme = 0;
	int lenNumberLexeme = 0;

	char key[256];
	uint32_t keyLength = 0;
	GenHashTable_t myHT;
	PdfIndirectObject myHT_Data;
	PdfIndirectObject *pmyHT_Data;
	uint32_t myHT_DataSize = 0;
	int retKeyFind = 0;

	int bUpdateStreamOffset = 1;

	uint32_t k = 0;

	uint32_t Number = 0;
	uint32_t Generation = 0;
	uint32_t Offset = 0;
	uint32_t ObjOffset = 0;

	uint32_t countObjs = 0;
	uint32_t maxObjNum = 0;
	uint32_t maxObjGenNum = 0;

	myHT_Data.Type = OBJ_TYPE_RESERVED;
	myHT_Data.Number = 0;
	myHT_Data.Generation = 0;
	myHT_Data.Offset = 0;
	myHT_Data.StreamOffset = 0;
	myHT_Data.StreamLength = 0;
	myHT_Data.numObjParent = -1;
	myHT_Data.genObjParent = 0;

	NumberLexeme[0] = '\0';

	int bStreamState = 0;
	int bSubtypeState = 0;
	int bCurrentSubtypeIsImage = 0;
	int cDelim;
	char keyImageObj[256];
	uint32_t keyImageObjLength;

	//  PDF Literal string management.

	//  literalStringDepth: depth of nested parentheses.

	//  bLiteralStringEscape: indicates that the previous character was a backslash.

	//  bSkipLexical:
	//      prevents the machine from interpreting
	//      the characters contained in the literal strings.
	int literalStringDepth = 0;
	int bLiteralStringEscape = 0;
	int bSkipLexical = 0;

	PreParseStates state = S_PP0;

	fp = fopen(pszFileName, "rb");
	if ( fp == NULL )
	{
		snprintf(pParams->szError, 8192, "ERROR getObjsOffsets: fopen failed for file '%s'.\n", pszFileName);
		myShowErrorMessage(pParams, pParams->szError, 1);
		retValue = 0;
		goto uscita;
	}

	if ( !genhtInit(&myHT, GENHT_SIZE, GenStringHashFunc, GenStringCompareFunc) )
	{
		snprintf(pParams->szError, 8192, "ERROR getObjsOffsets: genhtInit failed for file '%s'.\n", pszFileName);
		myShowErrorMessage(pParams, pParams->szError, 1);
		retValue = 0;
		goto uscita;
	}

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_getObjsOffsets_FN)
	wprintf(L"\n");
	#endif

	for ( int i = 0; i < BLOCK_SIZE; i++ )
		myBlock[i] = myPrevBlock[i] = '\0';

	while ( (bytesRead = fread(myBlock, 1, BLOCK_SIZE, fp)) )
	{
		curPos = 0;

		while ( curPos < bytesRead )
		{
			c = myBlock[curPos];

			// PDF Literal string management.
			// Management is carried out only outside the
			// stream, not to interpret binary data.

			bSkipLexical = 0;

			if ( !bStreamState )
			{
				if ( literalStringDepth > 0 )
				{
					bSkipLexical = 1;

					if ( bLiteralStringEscape )
					{
						bLiteralStringEscape = 0;
					}
					else if ( '\\' == c )
					{
						bLiteralStringEscape = 1;
					}
					else if ( '(' == c )
					{
						literalStringDepth++;
					}
					else if ( ')' == c )
					{
						literalStringDepth--;
					}
				}
				else if ( '(' == c )
				{
					literalStringDepth = 1;
					bLiteralStringEscape = 0;

					bSkipLexical = 1;

					// A literal string interrupts
					// any partial recognition.
					state = S_PP0;
					k = 0;
				}
			}

			if ( !bSkipLexical )
			{
				if ( k >= 128 )
				{
					k = 0;
					state = S_PP0;
				}

				switch ( state )
				{
					case S_PP0:
						k = 0;

						if ( !bStreamState && ('%' == c) )
						{
							curPos++;
							Offset++;
							if ( curPos >= bytesRead )
							{
								bytesRead = fread(myBlock, 1, BLOCK_SIZE, fp);
								if ( bytesRead <= 0 )
									goto calcoli;
								curPos = 0;
							}
							c = myBlock[curPos];
							while ( '\n' != c && '\r' != c )
							{
								curPos++;
								Offset++;
								if ( curPos >= bytesRead )
								{
									bytesRead = fread(myBlock, 1, BLOCK_SIZE, fp);
									if ( bytesRead <= 0 )
										goto calcoli;
									curPos = 0;
								}
								c = myBlock[curPos];
							}
							if ( '\r' == c )
							{
								curPos++;
								Offset++;
								if ( curPos >= bytesRead )
								{
									bytesRead = fread(myBlock, 1, BLOCK_SIZE, fp);
									if ( bytesRead <= 0 )
										goto calcoli;
									curPos = 0;
								}
								c = myBlock[curPos];

								if ( c >= '1' && c <= '9' )
								{
									idxNumberLexeme = 0;
									lexeme[k++] = c;
									NumberLexeme[idxNumberLexeme++] = c;

									ObjOffset = Offset;
									state = S_PP1;
								}
							}
						}
						else if ( !bStreamState && (c >= '1' && c <= '9') )
						{
							idxNumberLexeme = 0;
							lexeme[k++] = c;
							NumberLexeme[idxNumberLexeme++] = c;

							ObjOffset = Offset;
							state = S_PP1;
						}
						else if ( !bStreamState && '/' == c )
						{
							if ( !bSubtypeState )
							{
								//wprintf(L"OK, are in S PP0; FOUND '/'; I go to S PP19\n state);
								state = S_PP19;
							}
							else
							{
								//wprintf(L"OK, are in S PP0; FOUND '/'; I go to S PP27\n state);
								state = S_PP27;
							}
						}
						else if ( !bStreamState && 's' == c )
						{
							state = S_PP7;
						}
						else if ( bStreamState && 'e' == c )
						{
							state = S_PP13;
						}
						break;

					case S_PP1:
						if ( c >= '0' && c <= '9' )
						{
							lexeme[k++] = c;
							NumberLexeme[idxNumberLexeme++] = c;
						}
						else if ( IsDelimiterChar(c) )
						{
							lexeme[k] = '\0';
							k = 0;

							NumberLexeme[idxNumberLexeme] = '\0';
							lenNumberLexeme = idxNumberLexeme;
							idxNumberLexeme = 0;

							//Number = atoi(char*)lexeme);
							Number = 0;
							for ( int i = 0; i < lenNumberLexeme; i++ )
							{
								Number = Number * 10 + (lexeme[i] - '0');
							}
							state = S_PP2;
						}
						else
						{
							state = S_PP0;
						}
						break;

					case S_PP2:
						if ( c >= '0' && c <= '9' )
						{
							lexeme[k++] = c;
						}
						else
						{
							int delim = IsDelimiterChar(c);
							if ( delim == DELIM_SPACECHAR )
							{
								if ( k > 0 )
								{
									lexeme[k] = '\0';
									k = 0;
									//Generation = atoi(char*)lexeme);
									Generation = 0;
									for ( uint32_t i = 0; i < k; i++ )
									{
										Generation = Generation * 10 + (lexeme[i] - '0');
									}
									state = S_PP3;
								}
								// else: extra whitespace -> remains in S PP2
							}
							else
							{
								state = S_PP0;
							}
						}
						break;

					case S_PP3:
						if ( 'o' == c )
						{
							state = S_PP4;
						}
						else if ( IsDelimiterChar(c) != DELIM_SPACECHAR )
						{
							state = S_PP0;
						}
						// else: whitespace -> remains in S PP3
						break;

					case S_PP4:
						if ( 'b' == c )
						{
							state = S_PP5;
						}
						else if ( IsDelimiterChar(c) != DELIM_SPACECHAR )
						{
							state = S_PP0;
						}
						// else: whitespace -> remains in S PP4
						break;

					case S_PP5:
						if ( 'j' == c )
						{
							state = S_PP6;
						}
						else if ( IsDelimiterChar(c) != DELIM_SPACECHAR )
						{
							state = S_PP0;
						}
						// else: whitespace -> remains in S PP5
						break;

					case S_PP6:
						if ( IsDelimiterChar(c) )
						{
							int y;

							myHT_Data.Number = Number;
							myHT_Data.Generation = Generation;

							countObjs++;

							if ( maxObjNum < Number )
								maxObjNum = Number;
							if ( maxObjGenNum < Generation )
								maxObjGenNum = Generation;

							keyLength = 0;
							key[keyLength++] = 'b';
							key[keyLength++] = 'k';
							for ( y = 0; y < lenNumberLexeme; y++ )
								key[keyLength++] = NumberLexeme[y];
							key[keyLength++] = 'e';
							key[keyLength++] = 'k';
							key[keyLength++] = '\0';

							pmyHT_Data = &myHT_Data;
							myHT_DataSize = 0;
							retKeyFind = genhtFind(&myHT, key, keyLength,
								(void**)&pmyHT_Data, &myHT_DataSize);
							if ( retKeyFind >= 0 )
							{
								if ( myHT_Data.Generation < Generation )
								{
									myHT_Data.Generation = Generation;

									myHT_Data.Type = OBJ_TYPE_UNKNOWN;
									myHT_Data.StreamOffset = 0;
									myHT_Data.StreamLength = 0;
									myHT_Data.numObjParent = -1;
									myHT_Data.genObjParent = 0;

									if ( genhtUpdateData(&myHT, key, keyLength,
										&myHT_Data, sizeof(myHT_Data)) < 0 )
									{
										snprintf(pParams->szError, 8192,
											"ERROR getObjsOffsets: OBJECT(Number: %d, Generation: %d) genhtUpdateData failed for key '%s'.\n",
											myHT_Data.Number, myHT_Data.Generation, key);
										myShowErrorMessage(pParams, pParams->szError, 1);
										retValue = 0;
										goto uscita;
									}

									bUpdateStreamOffset = 1;

									#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_getObjsOffsets_FN)
									wprintf(L"OBJECT(Number: %lu, Generation: %lu) FOUND AT OFFSET %lu; UPDATE IT INTO HASHTABLE(key -> '%s')\n",
										myHT_Data.Number, myHT_Data.Generation, myHT_Data.Offset, key);
									#endif
								}
								else
								{
									bUpdateStreamOffset = 0;
								}
							}
							else
							{
								myHT_Data.Offset = ObjOffset;

								myHT_Data.Type = OBJ_TYPE_UNKNOWN;
								myHT_Data.StreamOffset = 0;
								myHT_Data.StreamLength = 0;
								myHT_Data.numObjParent = -1;
								myHT_Data.genObjParent = 0;

								if ( genhtInsert(&myHT, key, keyLength,
									&myHT_Data, sizeof(myHT_Data)) < 0 )
								{
									snprintf(pParams->szError, 8192,
										"ERROR getObjsOffsets: OBJECT(Number: %d, Generation: %d) genhtInsert failed for key '%s'.\n\n",
										myHT_Data.Number, myHT_Data.Generation, key);
									myShowErrorMessage(pParams, pParams->szError, 1);
									retValue = 0;
									goto uscita;
								}

								bUpdateStreamOffset = 1;

								#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_getObjsOffsets_FN)
								wprintf(L"OBJECT(Number: %lu, Generation: %lu) FOUND AT OFFSET %lu; INSERT IT INTO HASHTABLE(key -> '%s')\n",
									myHT_Data.Number, myHT_Data.Generation, myHT_Data.Offset, key);
								#endif
							}
						}
						state = S_PP0;
						break;

					case S_PP7:
						if ( 't' == c )
						{
							state = S_PP8;
						}
						else
						{
							state = S_PP0;
						}
						break;

					case S_PP8:
						if ( 'r' == c )
						{
							state = S_PP9;
						}
						else
						{
							state = S_PP0;
						}
						break;

					case S_PP9:
						if ( 'e' == c )
						{
							state = S_PP10;
						}
						else
						{
							state = S_PP0;
						}
						break;

					case S_PP10:
						if ( 'a' == c )
						{
							state = S_PP11;
						}
						else
						{
							state = S_PP0;
						}
						break;

					case S_PP11:
						if ( 'm' == c )
						{
							state = S_PP12;
						}
						else
						{
							state = S_PP0;
						}
						break;

					case S_PP12:
						if ( IsDelimiterChar(c) )
						{
							if ( !bStreamState ) // stream stream
							{
								myHT_Data.StreamOffset = Offset + 1;
								bStreamState = 1;

								if ( '\r' == c )
								{
									curPos++;
									Offset++;
									if ( curPos >= bytesRead )
									{
										bytesRead = fread(myBlock, 1, BLOCK_SIZE, fp);
										if ( bytesRead <= 0 )
											goto uscita;
										curPos = 0;
									}
									c = myBlock[curPos];

									if ( '\n' == c )
									{
										myHT_Data.StreamOffset++;
									}
								}
							}
							else // endstream
							{
								int nTemp;

								if ( bCurrentSubtypeIsImage )
								{
									#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_getObjsOffsets_FN) || defined(MYDEBUG_PRINT_ON_getObjsOffsets3_FN)
									wprintf(L"\nENDSTREAM -> OBJECT[number %lu, generation %lu] IS IMAGE.\n",
										myHT_Data.Number, myHT_Data.Generation);
									#endif

									snprintf(keyImageObj, 256, "k%u", myHT_Data.Number);
									keyImageObjLength = strnlen(keyImageObj, 256);
									genhtInsert(&(pParams->myHT_ImageObjs),
										keyImageObj, keyImageObjLength + sizeof(char), NULL, 0);

									bCurrentSubtypeIsImage = 0;
								}

								myHT_Data.StreamLength = (Offset - myHT_Data.StreamOffset) - 9;
								bStreamState = 0;

								nTemp = curPos - (9 + 2);
								if ( nTemp >= 0 )
								{
									char c1, c2;

									c1 = myBlock[nTemp];
									c2 = myBlock[nTemp + 1];
									if ( '\r' == c1 )
										myHT_Data.StreamLength -= 2;
									else if ( '\n' == c2 )
										myHT_Data.StreamLength--;
								}
								else if ( -1 == nTemp )
								{
									char c1, c2;

									c1 = myPrevBlock[BLOCK_SIZE - 1];
									c2 = myBlock[0];
									if ( '\r' == c1 )
										myHT_Data.StreamLength -= 2;
									else if ( '\n' == c2 )
										myHT_Data.StreamLength--;
								}
								else
								{
									char c1, c2;

									c1 = myPrevBlock[BLOCK_SIZE + nTemp];
									c2 = myPrevBlock[BLOCK_SIZE + nTemp + 1];

									if ( '\r' == c1 )
										myHT_Data.StreamLength -= 2;
									else if ( '\n' == c2 )
										myHT_Data.StreamLength--;
								}

								if ( bUpdateStreamOffset )
								{
									if ( genhtUpdateData(&myHT, key, keyLength,
										&myHT_Data, sizeof(myHT_Data)) < 0 )
									{
										snprintf(pParams->szError, 8192,
											"ERROR getObjsOffsets: OBJECT(Number: %d, Generation: %d) genhtUpdateData failed for key '%s'.\n",
											myHT_Data.Number, myHT_Data.Generation, key);
										myShowErrorMessage(pParams, pParams->szError, 1);
										retValue = 0;
										goto uscita;
									}

									#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_getObjsOffsets_FN) || defined(MYDEBUG_PRINT_ON_getObjsOffsets2_FN)
									wprintf(L"\tENDSTREAM -> STREAM OF OBJECT[number %lu, generation %lu] FOUND AT OFFSET %lu; (stream length = %lu)\n",
										myHT_Data.Number, myHT_Data.Generation,
										myHT_Data.StreamOffset, myHT_Data.StreamLength);
									wprintf(L"\t\tKEY1[%s](length = %lu)\n", key, keyLength);
									#endif
								}
							}
						}
						state = S_PP0;
						break;

					case S_PP13:
						if ( 'n' == c )
						{
							state = S_PP14;
						}
						else if ( 'e' == c )
						{
							// The current character can be the beginning
							// of a new "endstream" or "endobj" keyword.
							// Example: ... eendstream
							//          ^ ^
							//           | +-- new keyword
							//           +------ last byte of the stream
							state = S_PP13;
						}
						else
						{
							state = S_PP0;
						}
						break;

					case S_PP14:
						if ( 'd' == c )
						{
							state = S_PP15;
						}
						else
						{
							state = S_PP0;
						}
						break;

					case S_PP15:
						if ( 's' == c )
						{
							state = S_PP7;
						}
						else if ( 'o' == c )
						{
							state = S_PP16;
						}
						else
						{
							state = S_PP0;
						}
						break;

					case S_PP16:
						if ( 'b' == c )
						{
							state = S_PP17;
						}
						else
						{
							state = S_PP0;
						}
						break;

					case S_PP17:
						if ( 'j' == c )
						{
							state = S_PP18;
						}
						else
						{
							state = S_PP0;
						}
						break;

					case S_PP18:
						if ( IsDelimiterChar(c) )
						{
							if ( bCurrentSubtypeIsImage )
							{
								#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_getObjsOffsets_FN) || defined(MYDEBUG_PRINT_ON_getObjsOffsets3_FN)
								wprintf(L"\nENDOBJ -> OBJECT[number %lu, generation %lu] IS IMAGE.\n",
									myHT_Data.Number, myHT_Data.Generation);
								#endif

								snprintf(keyImageObj, 256, "k%u", myHT_Data.Number);
								keyImageObjLength = strnlen(keyImageObj, 256);
								genhtInsert(&(pParams->myHT_ImageObjs),
									keyImageObj + sizeof(char), keyImageObjLength, NULL, 0);

								bCurrentSubtypeIsImage = 0;
							}

							if ( bStreamState )
							{
								int nTemp;

								myHT_Data.StreamLength = (Offset - myHT_Data.StreamOffset) - 6;
								bStreamState = 0;

								nTemp = curPos - (6 + 2);
								if ( nTemp >= 0 )
								{
									char c1, c2;
									c1 = myBlock[nTemp];
									c2 = myBlock[nTemp + 1];
									if ( '\r' == c1 )
										myHT_Data.StreamLength -= 2;
									else if ( '\n' == c2 )
										myHT_Data.StreamLength--;
								}
								else if ( -1 == nTemp )
								{
									char c1, c2;
									c1 = myBlock[BLOCK_SIZE - 1];
									c2 = myBlock[0];
									if ( '\r' == c1 )
										myHT_Data.StreamLength -= 2;
									else if ( '\n' == c2 )
										myHT_Data.StreamLength--;
								}
								else
								{
									char c1, c2;
									c1 = myBlock[BLOCK_SIZE + nTemp];
									nTemp++;
									c2 = myBlock[BLOCK_SIZE + nTemp];
									if ( '\r' == c1 )
										myHT_Data.StreamLength -= 2;
									else if ( '\n' == c2 )
										myHT_Data.StreamLength--;
								}

								if ( bUpdateStreamOffset )
								{
									if ( genhtUpdateData(&myHT, key, keyLength,
										&myHT_Data, sizeof(myHT_Data)) < 0 )
									{
										snprintf(pParams->szError, 8192,
											"ERROR getObjsOffsets OBJECT(Number: %d, Generation: %d): genhtUpdateData failed for key '%s'.\n",
											myHT_Data.Number, myHT_Data.Generation, key);
										myShowErrorMessage(pParams, pParams->szError, 1);
										retValue = 0;
										goto uscita;
									}

									snprintf(pParams->szError, 8192,
										"\nWARNING OBJECT(Number: %d, Generation: %d): STREAM NOT CLOSED BY 'endstream', but 'endobj' keyword.\n",
										myHT_Data.Number, myHT_Data.Generation);
									myShowErrorMessage(pParams, pParams->szError, 1);

									#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_getObjsOffsets_FN) || defined(MYDEBUG_PRINT_ON_getObjsOffsets2_FN)
									wprintf(L"\nWARNING OBJECT(Number: %lu, Generation: %lu): STREAM NOT CLOSED BY 'endstream', but 'endobj' keyword.\n",
										myHT_Data.Number, myHT_Data.Generation);
									wprintf(L"\tENDOBJ -> STREAM OF OBJECT[number %lu, generation %lu] FOUND AT OFFSET %lu; (stream length = %lu)\n",
										myHT_Data.Number, myHT_Data.Generation,
										myHT_Data.StreamOffset, myHT_Data.StreamLength);
									wprintf(L"\t\tKEY1[%s](length = %lu)\n", key, keyLength);
									#endif
								}
							}
						}
						state = S_PP0;
						break;

					case S_PP19:
						if ( 'S' == c )
						{
							state = S_PP20;
						}
						else
							state = S_PP0;
						break;

					case S_PP20:
						if ( 'u' == c )
							state = S_PP21;
						else
							state = S_PP0;
						break;

					case S_PP21:
						if ( 'b' == c )
							state = S_PP22;
						else
							state = S_PP0;
						break;

					case S_PP22:
						if ( 't' == c )
							state = S_PP23;
						else
							state = S_PP0;
						break;

					case S_PP23:
						if ( 'y' == c )
							state = S_PP24;
						else
							state = S_PP0;
						break;

					case S_PP24:
						if ( 'p' == c )
							state = S_PP25;
						else
							state = S_PP0;
						break;

					case S_PP25:
						if ( 'e' == c )
							state = S_PP26;
						else
							state = S_PP0;
						break;

					case S_PP26:
						cDelim = IsDelimiterChar(c);
						if ( cDelim == DELIM_SPACECHAR )
						{
							bSubtypeState = 1;
							state = S_PP0;
						}
						else if ( '/' == c )
						{
							state = S_PP27;
						}
						else
						{
							state = S_PP0;
						}
						break;

					case S_PP27:
						if ( 'I' == c )
							state = S_PP28;
						else
						{
							bSubtypeState = 0;
							state = S_PP0;
						}
						break;

					case S_PP28:
						if ( 'm' == c )
							state = S_PP29;
						else
						{
							bSubtypeState = 0;
							state = S_PP0;
						}
						break;

					case S_PP29:
						if ( 'a' == c )
							state = S_PP30;
						else
						{
							bSubtypeState = 0;
							state = S_PP0;
						}
						break;

					case S_PP30:
						if ( 'g' == c )
							state = S_PP31;
						else
						{
							bSubtypeState = 0;
							state = S_PP0;
						}
						break;

					case S_PP31:
						if ( 'e' == c )
							state = S_PP32;
						else
						{
							bSubtypeState = 0;
							state = S_PP0;
						}
						break;

					case S_PP32:
						if ( IsDelimiterChar(c) )
						{
							bCurrentSubtypeIsImage = 1;
						}
						bSubtypeState = 0;
						state = S_PP0;
						break;

					default:
						break;
				}
			} // END if (!bSkipLexical)

			curPos++;
			Offset++;
		}

		memcpy(myPrevBlock, myBlock, bytesRead);
	}

calcoli:

	if ( maxObjNum > countObjs )
		pParams->nObjsTableSizeFromPrescanFile = maxObjNum + 1;
	else
		pParams->nObjsTableSizeFromPrescanFile = countObjs + 1;

	pParams->myObjsTable = (PdfObjsTableItem **)malloc(
		sizeof(PdfObjsTableItem *) * pParams->nObjsTableSizeFromPrescanFile);
	if ( !(pParams->myObjsTable) )
	{
		snprintf(pParams->szError, 8192,
			"ERROR genhtUpdateData: out of memory for the objects table.\n\n");
		myShowErrorMessage(pParams, pParams->szError, 1);
		retValue = 0;
		goto uscita;
	}

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_getObjsOffsets_FN)
	wprintf(L"\n\n***** START OBJECTS TABLE *****\n");
	#endif

	for ( k = 0; k < pParams->nObjsTableSizeFromPrescanFile; k++ )
	{
		pParams->myObjsTable[k] = (PdfObjsTableItem *)malloc(sizeof(PdfObjsTableItem));
		if ( !(pParams->myObjsTable[k]) )
		{
			snprintf(pParams->szError, 8192,
				"ERROR genhtUpdateData: out of memory while allocating object number %d in the objects table.\n\n",
				k);
			myShowErrorMessage(pParams, pParams->szError, 1);
			retValue = 0;
			goto uscita;
		}

		sprintf(key, "bk%uek", k);
		pmyHT_Data = &myHT_Data;
		myHT_DataSize = 0;
		retKeyFind = genhtFind(&myHT, key, strnlen(key, 256),
			(void**)&pmyHT_Data, &myHT_DataSize);
		if ( retKeyFind >= 0 )
		{
			pParams->myObjsTable[k]->Obj.Type = OBJ_TYPE_UNKNOWN;
			pParams->myObjsTable[k]->Obj.Number = myHT_Data.Number;
			pParams->myObjsTable[k]->Obj.Generation = myHT_Data.Generation;
			pParams->myObjsTable[k]->Obj.Offset = myHT_Data.Offset;
			pParams->myObjsTable[k]->Obj.StreamOffset = myHT_Data.StreamOffset;
			pParams->myObjsTable[k]->Obj.StreamLength = myHT_Data.StreamLength;
			pParams->myObjsTable[k]->Obj.pszDecodedStream = NULL;
			pParams->myObjsTable[k]->Obj.numObjParent = -1;
			pParams->myObjsTable[k]->Obj.genObjParent = 0;
			pParams->myObjsTable[k]->Obj.pTreeNode = NULL;

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_getObjsOffsets_FN)
			wprintf(L"\tINSERT(1) INTO OBJSTABLE[%d]: objNum = %lu, objGen = %lu, objOffset = %lu, objStreamOffset = %lu, objStreamLength = %lu\n",
				k,
				pParams->myObjsTable[k]->Obj.Number,
				pParams->myObjsTable[k]->Obj.Generation,
				pParams->myObjsTable[k]->Obj.Offset,
				pParams->myObjsTable[k]->Obj.StreamOffset,
				pParams->myObjsTable[k]->Obj.StreamLength);
			#endif
		}
		else
		{
			pParams->myObjsTable[k]->Obj.Type = OBJ_TYPE_UNKNOWN;
			pParams->myObjsTable[k]->Obj.Number = 0;
			pParams->myObjsTable[k]->Obj.Generation = 0;
			pParams->myObjsTable[k]->Obj.Offset = 0;
			pParams->myObjsTable[k]->Obj.StreamOffset = 0;
			pParams->myObjsTable[k]->Obj.StreamLength = 0;
			pParams->myObjsTable[k]->Obj.pszDecodedStream = NULL;
			pParams->myObjsTable[k]->Obj.numObjParent = -1;
			pParams->myObjsTable[k]->Obj.genObjParent = 0;
			pParams->myObjsTable[k]->Obj.pTreeNode = NULL;

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_getObjsOffsets_FN)
			wprintf(L"\tINSERT(2) INTO OBJSTABLE[%d]: objNum = %lu, objGen = %lu, objOffset = %lu, objStreamOffset = %lu, objStreamLength = %lu\n",
				k,
				pParams->myObjsTable[k]->Obj.Number,
				pParams->myObjsTable[k]->Obj.Generation,
				pParams->myObjsTable[k]->Obj.Offset,
				pParams->myObjsTable[k]->Obj.StreamOffset,
				pParams->myObjsTable[k]->Obj.StreamLength);
			#endif
		}

		myobjreflist_Init(&(pParams->myObjsTable[k]->myXObjRefList));
		myobjreflist_Init(&(pParams->myObjsTable[k]->myFontsRefList));
		myobjreflist_Init(&(pParams->myObjsTable[k]->myGsRefList));
		myintqueuelist_Init(&(pParams->myObjsTable[k]->queueContentsObjRefs));
		pParams->myObjsTable[k]->pGlyphsWidths = NULL;
		pParams->myObjsTable[k]->pszDirectFontResourceString = NULL;
		pParams->myObjsTable[k]->lenDirectFontResourceString = 0;
		pParams->myObjsTable[k]->pszDirectGsResourceString = NULL;
		pParams->myObjsTable[k]->lenDirectGsResourceString = 0;
	}

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_getObjsOffsets_FN)
	wprintf(L"\n***** END OBJECTS TABLE *****\n");
	wprintf(L"\n\tFOUND %lu OBJECTS.\n\t\tMAXIMUM OBJ NUMBER IS: %lu.\n\t\tMAXIMUM OBJ GENERATION NUMBER IS: %lu\n",
		countObjs, maxObjNum, maxObjGenNum);
	wprintf(L"\n\n");
	#endif

uscita:

	if ( NULL != fp )
	{
		fclose(fp);
		fp = NULL;
	}

	genhtFree(&myHT);

	return retValue;
}

// Free copies of the binary strings of the Encrypt dictionary.
static void FreeCryptoInputBuffers(Params *pParams)
{
    if (pParams == NULL)
        return;

    free(pParams->pCryptoOwnedO);
    free(pParams->pCryptoOwnedU);
    free(pParams->pCryptoOwnedOE);
    free(pParams->pCryptoOwnedUE);
    free(pParams->pCryptoOwnedPerms);

    pParams->pCryptoOwnedO = NULL;
    pParams->pCryptoOwnedU = NULL;
    pParams->pCryptoOwnedOE = NULL;
    pParams->pCryptoOwnedUE = NULL;
    pParams->pCryptoOwnedPerms = NULL;

    if (pParams->pCryptoParams != NULL)
    {
        pParams->pCryptoParams->pO = NULL;
        pParams->pCryptoParams->lenO = 0;

        pParams->pCryptoParams->pU = NULL;
        pParams->pCryptoParams->lenU = 0;

        pParams->pCryptoParams->pOE = NULL;
        pParams->pCryptoParams->lenOE = 0;

        pParams->pCryptoParams->pUE = NULL;
        pParams->pCryptoParams->lenUE = 0;

        pParams->pCryptoParams->pPerms = NULL;
        pParams->pCryptoParams->lenPerms = 0;

        pParams->pCryptoParams->pID0 = NULL;
        pParams->pCryptoParams->lenID0 = 0;
    }
}

int Parse(Params *pParams, FilesList* myFilesList)
{
	int retValue = 1;
	FilesList* n;
	uint32_t x;
	int len;

	#if defined(_WIN64) || defined(_WIN32)
	int lung = 0;
	#endif

	int retReadTrailer;
	
	pParams->pReadNextChar = ReadNextChar;

	pParams->nCurrentParsingLengthObj = 0;
	pParams->nCurrentParsingObj = 0;

	pParams->fpErrors = NULL;

	pParams->myBlock = NULL;
	pParams->nMyBlockSize = 0;
	pParams->fp = NULL;

	pParams->myBlockToUnicode = NULL;

	pParams->lexeme = NULL;

	pParams->myBlockLengthObj = NULL;
	pParams->fpLengthObjRef = NULL;

	pParams->myToken.Type = T_NAME;
	pParams->myToken.vString = NULL;

	pParams->myTokenLengthObj.Type = T_NAME;
	pParams->myTokenLengthObj.vString = NULL;

	pParams->isEncrypted = 0;

	pParams->nXRefStreamObjNum = 0;
	pParams->offsetXRefObjStream = 0;

	pParams->myObjsTable = NULL;
	pParams->nObjsTableSizeFromPrescanFile = 0;
	pParams->pPagesTree = NULL;
	pParams->pPagesArray = NULL;
	
	pParams->nFontCacheCount = 0;
	pParams->nFontCacheClock = 0;
	pParams->pMyBlockSrc = NULL;
	pParams->nMyBlockSrcSize = 0;

	pParams->bUpdateNumBytesReadFromCurrentStream = 1;

	pParams->bStreamState = 0;
	pParams->bStringIsDecoded = 0;
	pParams->bStreamType = STREAM_TYPE_GENERIC;

	pParams->pEncodingString = NULL;
	pParams->pUtf8String = NULL;

	pParams->pwszCurrentWord = NULL;
	pParams->pwszPreviousWord = NULL;

	pParams->nDictionaryType = DICTIONARY_TYPE_GENERIC;

	pParams->bReadingStringsFromDecodedStream = 0;

	pParams->paCustomizedFont_CharSet = NULL;

	pParams->nCurrentFontCodeSpacesNum = 0;
	pParams->pCodeSpaceRangeArray = NULL;

	pParams->myPdfTrailer.pIndexArray = NULL;
	pParams->myPdfTrailer.indexArraySize = 0;

	pParams->nCurrentFontSubtype = FONT_SUBTYPE_Unknown;

	pParams->bMakeDirectFontResourceString = 0;
	pParams->bMakeDirectGsResourceString = 0;
	pParams->pszDirectFontResourceString = NULL;
	pParams->lenDirectFontResourceString = 0;
	pParams->pszDirectGsResourceString = NULL;
	pParams->lenDirectGsResourceString = 0;
	pParams->nSizeDirectResourceString = 4096 * 21;

	pParams->bParsingFontObj = 0;
	pParams->bParsingGsObj = 0;

	pParams->bParsingEncryptObj = 0;

	pParams->currentObjStm.pszDecodedStream = NULL;
	pParams->currentObjStm.nDecodedStreamSize = 0;
	pParams->currentObjStm.N = 0;
	pParams->currentObjStm.First = 0;
	pParams->currentObjStm.Extend = 0;

	pParams->pCurrentEncodingArray = &(pParams->aSTD_CharSet[0]);

	InitializeUnicodeArray(pParams);
	InitializeCharSetArrays(pParams);
	InitializeCharSetHashTable(pParams);

	vlrbtInit(&(pParams->myRedBlackTree), VlRbtCompareFuncOrd, VlRbtOnTraverseFunc);

	pParams->pText = NULL;
	pParams->pTextFromActualText = NULL;

	// Place the cryptographic structure if it is not already available.
	if (pParams->pCryptoParams == NULL)
	{
		pParams->pCryptoParams = (PdfCryptoParams *)calloc(1, sizeof(*pParams->pCryptoParams));

		if (pParams->pCryptoParams == NULL)
		{
			snprintf(pParams->szError, 8192, "ERROR Parse: unable to allocate PdfCryptoParams.\n");
			myShowErrorMessage(pParams, pParams->szError, 1);
			return 0;
		}
	}

	// Start the pointer to the output length.
	pParams->pCryptoParams->lenStream = &pParams->pCryptoParams->lenStreamValue;

	pParams->myPdfTrailer.pID0Bytes = NULL;
	pParams->myPdfTrailer.lenID0 = 0;
	pParams->myPdfTrailer.pID1Bytes = NULL;
	pParams->myPdfTrailer.lenID1 = 0;

	pParams->bCMapHTInitialized = 0;
	memset(&(pParams->myCMapHT), 0, sizeof(pParams->myCMapHT));

	myobjreflist_Init(&(pParams->myXObjRefList));
	myobjreflist_Init(&(pParams->myFontsRefList));
	myobjreflist_Init(&(pParams->myGsRefList));

	pParams->lexeme = (char *)malloc( sizeof(char) * MAX_STRING_LENTGTH_IN_CONTENT_STREAM + sizeof(char) );
	if ( !(pParams->lexeme) )
	{
		snprintf(pParams->szError, 8192, "ERROR Parse 1: Out of memory.\n\n");
		myShowErrorMessage(pParams, pParams->szError, 1);
		retValue = 0;
		goto uscita;
	}
	for ( x = 0; x < MAX_STRING_LENTGTH_IN_CONTENT_STREAM; x++ )
		pParams->lexeme[x] = '\0';


	pParams->lexemeTemp = (char *)malloc( sizeof(char) * MAX_STRING_LENTGTH_IN_CONTENT_STREAM + sizeof(char) );
	if ( !(pParams->lexemeTemp) )
	{
		snprintf(pParams->szError, 8192, "ERROR Parse 1 bis: Out of memory.\n\n");
		myShowErrorMessage(pParams, pParams->szError, 1);
		retValue = 0;
		goto uscita;
	}
	for ( x = 0; x < MAX_STRING_LENTGTH_IN_CONTENT_STREAM; x++ )
		pParams->lexemeTemp[x] = '\0';


	pParams->pEncodingString = (wchar_t*)malloc( sizeof(wchar_t) * MAX_STRING_LENTGTH_IN_CONTENT_STREAM + sizeof(wchar_t) );
	if ( !(pParams->pEncodingString) )
	{
		snprintf(pParams->szError, 8192, "ERROR Parse 2: Out of memory.\n\n");
		myShowErrorMessage(pParams, pParams->szError, 1);
		retValue = 0;
		goto uscita;
	}
	pParams->pUtf8String = (wchar_t*)malloc( sizeof(wchar_t) * MAX_STRING_LENTGTH_IN_CONTENT_STREAM + sizeof(wchar_t) );
	if ( !(pParams->pUtf8String) )
	{
		snprintf(pParams->szError, 8192, "ERROR Parse 2 bis: Out of memory.\n\n");
		myShowErrorMessage(pParams, pParams->szError, 1);
		retValue = 0;
		goto uscita;
	}
	for ( x = 0; x < MAX_STRING_LENTGTH_IN_CONTENT_STREAM; x++ )
	{
		pParams->pEncodingString[x] = L'\0';
		pParams->pUtf8String[x] = L'\0';
	}

	pParams->myBlock = (unsigned char *)malloc(sizeof(unsigned char) * BLOCK_SIZE);
	pParams->nMyBlockSize = ( NULL != pParams->myBlock ) ? BLOCK_SIZE : 0;
	if ( !(pParams->myBlock) )
	{
		snprintf(pParams->szError, 8192, "ERROR Parse 3: Out of memory.\n\n");
		myShowErrorMessage(pParams, pParams->szError, 1);
		retValue = 0;
		goto uscita;
	}

	pParams->myBlockLengthObj = (unsigned char *)malloc(sizeof(unsigned char) * BLOCK_SIZE);
	if ( !(pParams->myBlockLengthObj) )
	{
		snprintf(pParams->szError, 8192, "ERROR Parse 4: Out of memory.\n\n");
		myShowErrorMessage(pParams, pParams->szError, 1);
		retValue = 0;
		goto uscita;
	}

	n = myFilesList;
	while( n != NULL )
	{
		if ( pParams->bCancelRequested )
			break;

		pParams->nLastParsedFontObjNum = -1;
		
		pParams->isEncrypted = 0;
		pParams->bSkipCurrentPdf = 0;

		pParams->bPdfHasText = 0;

		pParams->bParsingFontObj = 0;
		pParams->bParsingGsObj = 0;

		pParams->bParsingEncryptObj = 0;

		pParams->xCoordNext = 0.0;

		pParams->pReadNextChar = ReadNextChar;

		if ( !genhtInit(&pParams->myHT_ImageObjs, GENHT_SIZE, GenStringHashFunc, GenStringCompareFunc) )
		{
			snprintf(pParams->szError, 8192, "ERROR Parse 4 bis: genhtInit failed for pParams->myHT_ImageObjs. File '%s'.\n", pParams->szFileName);
			myShowErrorMessage(pParams, pParams->szError, 1);
			retValue = 0;
			goto successivo;
		}

		tstInit(&(pParams->myTST));

		pParams->nCountPagesFromPdf = 0;
		if ( NULL != pParams->pPagesArray )
		{
			free(pParams->pPagesArray);
			pParams->pPagesArray = NULL;
		}

		// Free the binary copies of the /Encrypt dictionary of the previous PDF.
		FreeCryptoInputBuffers(pParams);

		// Free the cryptographic output of the previous PDF.
		PdfCryptoParams_FreeOutput(pParams->pCryptoParams);

		// Reinitialize cryptographic parameters for the new PDF.
		memset(pParams->pCryptoParams, 0, sizeof(*pParams->pCryptoParams));

		// Restore the pointer to the output length.
		pParams->pCryptoParams->lenStream = &pParams->pCryptoParams->lenStreamValue;

		if (pParams->myPdfTrailer.pID0Bytes != NULL)
		{
			free(pParams->myPdfTrailer.pID0Bytes);
			pParams->myPdfTrailer.pID0Bytes = NULL;
		}
		pParams->myPdfTrailer.lenID0 = 0;

		if (pParams->myPdfTrailer.pID1Bytes != NULL)
		{
			free(pParams->myPdfTrailer.pID1Bytes);
			pParams->myPdfTrailer.pID1Bytes = NULL;
		}
		pParams->myPdfTrailer.lenID1 = 0;

		#if !defined(_WIN64) && !defined(_WIN32)
		len = strnlen(n->myPathName, PATH_MAX);
		strncpy(pParams->szFileName, n->myPathName, len + 1);
		strncat(pParams->szFileName, "/", len + 1);
		len = strnlen(n->myFileName, PATH_MAX);
		strncat(pParams->szFileName, n->myFileName, len + 1);
		#else
		len = strnlen(n->myFileName, PATH_MAX);
		strncpy(pParams->szFileName, n->myFileName, len + 1);
		#endif

		// Current file error/warning meters (for --show errors / --show warnings)
		pParams->nFileErrorCount = 0;
		pParams->nFileWarningCount = 0;

		if ( pParams->fp != NULL )
		{
			fclose(pParams->fp);
			pParams->fp = NULL;
		}

		pParams->fp = fopen(pParams->szFileName, "rb");
		if ( pParams->fp == NULL )
		{
			snprintf(pParams->szError, 8192, "ERROR Parse 5: opening file '%s'.\n\n", pParams->szFileName);
			myShowErrorMessage(pParams, pParams->szError, 1);
			retValue = 0;
			goto successivo;
		}

		if ( NULL != pParams->pfnFileStart )
			pParams->pfnFileStart(pParams->pFileStartUser, pParams->szFileName);

		pParams->nOctalFilterState = 0;


		// ****************************************** PRE PARSING FILE ***************************************************************
		getObjsOffsets(pParams, pParams->szFileName);
		// ***************************************************************************************************************************

		if ( !ReadHeader(pParams) )
		{
			snprintf(pParams->szError, 8192, "ERROR Parse 5 tris reading the header of file '%s'.\n\n", pParams->szFileName);
			myShowErrorMessage(pParams, pParams->szError, 1);
			retValue = 0;
			goto successivo;
		}

		pParams->myPdfTrailer.Size = 0;
		pParams->myPdfTrailer.Prev = 0;
		pParams->myPdfTrailer.Root.Number = 0;
		pParams->myPdfTrailer.Root.Generation = 0;
		pParams->myPdfTrailer.Info.Number = 0;
		pParams->myPdfTrailer.Info.Generation = 0;

		if ( NULL != pParams->myPdfTrailer.pIndexArray )
		{
			for ( int i = 0; i < pParams->myPdfTrailer.indexArraySize; i++ )
			{
				if ( NULL != pParams->myPdfTrailer.pIndexArray[i] )
				{
					free(pParams->myPdfTrailer.pIndexArray[i]);
					pParams->myPdfTrailer.pIndexArray[i] = NULL;
				}
			}
			free(pParams->myPdfTrailer.pIndexArray);
			pParams->myPdfTrailer.pIndexArray = NULL;
		}
		pParams->myPdfTrailer.indexArraySize = 0;

		pParams->trailerW1 = -1;
		pParams->trailerW2 = -1;
		pParams->trailerW3 = -1;

		pParams->isEncrypted = 0;

		mynumstacklist_Init( &(pParams->myNumStack) );

		retReadTrailer = ReadTrailer(pParams);

		if ( !retReadTrailer )
		{
			if ( pParams->isEncrypted )
			{
				snprintf(pParams->szError, 8192, "Encrypted file '%s'.\n", pParams->szFileName);
				myShowErrorMessage(pParams, pParams->szError, 1);
			}
			else
			{
				snprintf(pParams->szError, 8192, "ERROR Parse 6 reading the trailer of file '%s'.\n\n", pParams->szFileName);
				myShowErrorMessage(pParams, pParams->szError, 1);
			}

			mynumstacklist_Free( &(pParams->myNumStack) );

			retValue = 0;
			goto successivo;
		}
		else if ( 2 == retReadTrailer )
		{
			uint32_t requiredSize = pParams->myPdfTrailer.Size;
			if ( (uint32_t)pParams->nXRefStreamObjNum >= requiredSize ) requiredSize = pParams->nXRefStreamObjNum + 1;
			if ( !EnsureObjTableSize(pParams, requiredSize) ) { snprintf(pParams->szError, 8192, "ERROR Parse: unable to expand myObjsTable.\n"); myShowErrorMessage(pParams, pParams->szError, 1); retValue = 0; goto successivo; }
			MyIntQueueList_t myObjsQueue;
			int myObjNum;

			myintqueuelist_Init(&myObjsQueue);

			for ( uint32_t k = 0; k < pParams->nObjsTableSizeFromPrescanFile; k++ )
			{
				if ( pParams->myObjsTable[k]->Obj.Offset > 0 )
				{
					if ( !CheckObjectType(pParams, k) )
					{
						snprintf(pParams->szError, 8192, "ERROR Parse 6(CheckObjectType) reading the trailer of file '%s'.\n\n", pParams->szFileName);
						myShowErrorMessage(pParams, pParams->szError, 1);
						PrintThisObject(pParams, k, 0, 0, NULL);
						{ if ( NULL != pParams->fpErrors ) PrintThisObject(pParams, k, 0, 0, pParams->fpErrors); }
						retValue = 0;
						goto successivo;
					}
					pParams->myObjsTable[k]->Obj.Type = pParams->nCotObjType;

					if ( OBJ_TYPE_STREAM == pParams->nCotObjType )
					{
						myintqueuelist_Enqueue(&myObjsQueue, (int)k);
					}
				}

				myobjreflist_Init(&(pParams->myObjsTable[k]->myXObjRefList));
				myobjreflist_Init(&(pParams->myObjsTable[k]->myFontsRefList));
				myobjreflist_Init(&(pParams->myObjsTable[k]->myGsRefList));

				pParams->myObjsTable[k]->pGlyphsWidths = NULL;
				pParams->myObjsTable[k]->pszDirectFontResourceString = NULL;
				pParams->myObjsTable[k]->lenDirectFontResourceString = 0;
				pParams->myObjsTable[k]->pszDirectGsResourceString = NULL;
				pParams->myObjsTable[k]->lenDirectGsResourceString = 0;
			}

			while ( myintqueuelist_Dequeue(&myObjsQueue, &myObjNum) )
			{
				if ( !ParseStmObj(pParams, myObjNum) )
				{
					snprintf(pParams->szError, 8192, "ERROR Parse 6(ParseStmObj) reading the trailer of file '%s'.\n\n", pParams->szFileName);
					myShowErrorMessage(pParams, pParams->szError, 1);
					PrintThisObject(pParams, myObjNum, 0, 0, NULL);
					{ if ( NULL != pParams->fpErrors ) PrintThisObject(pParams, myObjNum, 0, 0, pParams->fpErrors); }
					myintqueuelist_Free(&myObjsQueue);

					if ( NULL != pParams->currentObjStm.pszDecodedStream )
					{
						free(pParams->currentObjStm.pszDecodedStream);
						pParams->currentObjStm.pszDecodedStream = NULL;
					}
					pParams->currentObjStm.nDecodedStreamSize = 0;

					retValue = 0;
					goto successivo;
				}

				if ( NULL != pParams->currentObjStm.pszDecodedStream )
				{
					free(pParams->currentObjStm.pszDecodedStream);
					pParams->currentObjStm.pszDecodedStream = NULL;
				}
				pParams->currentObjStm.nDecodedStreamSize = 0;
			}

			myintqueuelist_Free(&myObjsQueue);

			if ( !ParseTrailerXRefStreamObject(pParams) )
			{
				snprintf(pParams->szError, 8192, "ERROR Parse 6(ParseTrailerXRefStreamObject) reading the trailer of file '%s'.\n\n", pParams->szFileName);
				myShowErrorMessage(pParams, pParams->szError, 1);
				retValue = 0;
				goto successivo;
			}
		}

		mynumstacklist_Free( &(pParams->myNumStack) );

		// 1. INITIZATION CRITTOGRAPHY (if PDF is encrypted)
		if (pParams->myPdfTrailer.Encrypt.Number > 0)
		{
			pParams->bOnParseEncryptObject = 1;
			if (!ParseEncryptObject(pParams, pParams->myPdfTrailer.Encrypt.Number))
			{
				snprintf(pParams->szError, 8192, "ERROR ParseEncryptObject for object %d.\n", pParams->myPdfTrailer.Encrypt.Number);
				myShowErrorMessage(pParams, pParams->szError, 1);
			}
			pParams->bOnParseEncryptObject = 0;
		}

		// 2.  
		if (pParams->myPdfTrailer.Info.Number > 0)
		{
			if (pParams->isEncrypted)
			{
				// PDF encrypted: the key is not yet available (the password
				// will be asked in AuthenticateCurrentPdf, within ManageContent).
				// Metadata will be printed there after successful authentication.
			}
			else
			{
				ParseInfoObject(pParams, pParams->myPdfTrailer.Info.Number);
				pParams->bInfoObjectParsed = 1;
			}
		}

		pParams->blockLen = (pParams->pMyBlockSrc = NULL, fread(pParams->myBlock, 1, BLOCK_SIZE, pParams->fp));
		pParams->blockCurPos = 0;

		pParams->nCurrentFontSubtype = FONT_SUBTYPE_Type1;

		if (!ParseObject(pParams, pParams->myPdfTrailer.Root.Number))
		{
			// A PDF jumped because it requires a user password
			// is not a multifile search error.
			if (!pParams->bSkipCurrentPdf)
				retValue = 0;

			goto successivo;
		}

successivo:

		pParams->nTotFilesProcessed++;
		if ( pParams->nFileErrorCount > 0 )
			pParams->nTotFilesWithErrors++;
		if ( pParams->nFileWarningCount > 0 )
			pParams->nTotFilesWithWarnings++;

		// Video Summary (on stderr), only if required by command line.
		if ( pParams->bShowErrors && pParams->nFileErrorCount > 0 )
		{
			char szSummary[8192];
			snprintf(szSummary, sizeof(szSummary), "ERRORS (%d) while processing '%s'", pParams->nFileErrorCount, pParams->szFileName);
			myEmitMessage(pParams, VLCPDF_MSG_INFO, szSummary);
		}
		if ( pParams->bShowWarnings && pParams->nFileWarningCount > 0 )
		{
			char szSummary[8192];
			snprintf(szSummary, sizeof(szSummary), "WARNING (%d) while processing '%s'", pParams->nFileWarningCount, pParams->szFileName);
			myEmitMessage(pParams, VLCPDF_MSG_INFO, szSummary);
		}

		if ( pParams->myObjsTable != NULL )
		{
			for ( x = 0; x < pParams->nObjsTableSizeFromPrescanFile; x++ )
			{
				if ( pParams->myObjsTable[x] != NULL )
				{
					if ( NULL != pParams->myObjsTable[x]->Obj.pszDecodedStream )
					{
						free(pParams->myObjsTable[x]->Obj.pszDecodedStream);
						pParams->myObjsTable[x]->Obj.pszDecodedStream = NULL;
					}

					myobjreflist_Free(&(pParams->myObjsTable[x]->myXObjRefList));
					myobjreflist_Free(&(pParams->myObjsTable[x]->myFontsRefList));
					myobjreflist_Free(&(pParams->myObjsTable[x]->myGsRefList));
					myintqueuelist_Free(&(pParams->myObjsTable[x]->queueContentsObjRefs));

					if ( NULL != pParams->myObjsTable[x]->pGlyphsWidths )
					{
						if ( NULL != pParams->myObjsTable[x]->pGlyphsWidths->pWidths )
						{
							free(pParams->myObjsTable[x]->pGlyphsWidths->pWidths);
							pParams->myObjsTable[x]->pGlyphsWidths->pWidths = NULL;
						}

						pParams->myObjsTable[x]->pGlyphsWidths->WidthsArraySize = 0;
						pParams->myObjsTable[x]->pGlyphsWidths->FirstChar = 0;
						pParams->myObjsTable[x]->pGlyphsWidths->LastChar = 0;
						pParams->myObjsTable[x]->pGlyphsWidths->MissingWidth = 0;
						pParams->myObjsTable[x]->pGlyphsWidths->dFontSpaceWidth = -1.0;

						free(pParams->myObjsTable[x]->pGlyphsWidths);
						pParams->myObjsTable[x]->pGlyphsWidths = NULL;
					}

					if ( NULL != pParams->myObjsTable[x]->pszDirectFontResourceString )
					{
						free(pParams->myObjsTable[x]->pszDirectFontResourceString);
						pParams->myObjsTable[x]->pszDirectFontResourceString = NULL;
						pParams->myObjsTable[x]->lenDirectFontResourceString = 0;
					}
					if ( NULL != pParams->myObjsTable[x]->pszDirectGsResourceString )
					{
						free(pParams->myObjsTable[x]->pszDirectGsResourceString);
						pParams->myObjsTable[x]->pszDirectGsResourceString = NULL;
						pParams->myObjsTable[x]->lenDirectGsResourceString = 0;
					}

					free(pParams->myObjsTable[x]);
					pParams->myObjsTable[x] = NULL;
				}
			}

			free(pParams->myObjsTable);
			pParams->myObjsTable = NULL;
		}
		
		// Clear the cache for the next PDF
		// The current font arrays: if they are not in the cache (cache full or parsing failed), we free them here.
		FreeUncachedFontArrays(pParams);
		FreeFontCache(pParams);
		pParams->paCustomizedFont_CharSet = NULL;
		pParams->sequences = NULL;
		pParams->nNonNulLSequences = 0;

		// Current font state: buffers that have just been freed must no longer be referenced. 
		// Without this reset, when processing multiple files in a single execution (--path), the subsequent file
		// would read from `pCurrentEncodingArray` (a use-after-free scenario) during `ParseInfoObject` -> `GetNextToken`.
		pParams->pCurrentEncodingArray = &(pParams->aSTD_CharSet[0]);
		pParams->nCurrentFontSubtype = FONT_SUBTYPE_Unknown;
		pParams->nCurrentFontCodeSpacesNum = 0;
		pParams->pCodeSpaceRangeArray = NULL;

		if ( NULL != pParams->pPagesTree )
		{
			treeFree(pParams->pPagesTree);
			pParams->pPagesTree = NULL;
		}

		if ( NULL != pParams->pPagesArray )
		{
			free(pParams->pPagesArray);
			pParams->pPagesArray = NULL;
		}

		genhtFree(&(pParams->myHT_ImageObjs));

		if ( NULL != pParams->myTST.pRoot )
		{
			tstFreeRecursive(&(pParams->myTST), pParams->myTST.pRoot);
		}

		if ( NULL != pParams->pText )
		{
			free(pParams->pText);
			pParams->pText = NULL;
		}

		if ( NULL != pParams->pwszCurrentWord )
		{
			free(pParams->pwszCurrentWord);
			pParams->pwszCurrentWord = NULL;
		}

		if ( NULL != pParams->pCodeSpaceRangeArray )
		{
			free(pParams->pCodeSpaceRangeArray);
			pParams->pCodeSpaceRangeArray = NULL;
		}

		if ( NULL != pParams->pwszPreviousWord )
		{
			free(pParams->pwszPreviousWord);
			pParams->pwszPreviousWord = NULL;
		}

		if ( NULL != pParams->pszDirectFontResourceString )
		{
			free(pParams->pszDirectFontResourceString);
			pParams->pszDirectFontResourceString = NULL;
		}
		if ( NULL != pParams->pszDirectGsResourceString )
		{
			free(pParams->pszDirectGsResourceString);
			pParams->pszDirectGsResourceString = NULL;
		}

		if ( NULL != pParams->currentObjStm.pszDecodedStream )
		{
			free(pParams->currentObjStm.pszDecodedStream);
			pParams->currentObjStm.pszDecodedStream = NULL;
		}
		pParams->currentObjStm.nDecodedStreamSize = 0;
		pParams->currentObjStm.N = 0;
		pParams->currentObjStm.First = 0;
		pParams->currentObjStm.Extend = 0;

		n = n->next;
	}

uscita:

	if ( pParams->lexeme != NULL )
	{
		free(pParams->lexeme);
		pParams->lexeme = NULL;
	}

	if ( pParams->lexemeTemp != NULL )
	{
		free(pParams->lexemeTemp);
		pParams->lexemeTemp = NULL;
	}

	if ( pParams->pEncodingString != NULL )
	{
		free(pParams->pEncodingString);
		pParams->pEncodingString = NULL;
	}

	if ( pParams->pUtf8String != NULL )
	{
		free(pParams->pUtf8String);
		pParams->pUtf8String = NULL;
	}

	if ( pParams->myBlock != NULL )
	{
		free(pParams->myBlock);
		pParams->myBlock = NULL;
		pParams->nMyBlockSize = 0;
	}

	if ( pParams->myBlockLengthObj != NULL )
	{
		free(pParams->myBlockLengthObj);
		pParams->myBlockLengthObj = NULL;
	}

	if ( pParams->fp != NULL )
	{
		fclose(pParams->fp);
		pParams->fp = NULL;
	}

	if ( pParams->myObjsTable != NULL )
	{
		for ( x = 0; x < pParams->nObjsTableSizeFromPrescanFile; x++ )
		{
			if ( pParams->myObjsTable[x] != NULL )
			{
				if ( NULL != pParams->myObjsTable[x]->Obj.pszDecodedStream )
				{
					free(pParams->myObjsTable[x]->Obj.pszDecodedStream);
					pParams->myObjsTable[x]->Obj.pszDecodedStream = NULL;
				}

				myobjreflist_Free(&(pParams->myObjsTable[x]->myXObjRefList));
				myobjreflist_Free(&(pParams->myObjsTable[x]->myFontsRefList));
				myobjreflist_Free(&(pParams->myObjsTable[x]->myGsRefList));
				myintqueuelist_Free(&(pParams->myObjsTable[x]->queueContentsObjRefs));

				if ( NULL != pParams->myObjsTable[x]->pGlyphsWidths )
				{
					if ( NULL != pParams->myObjsTable[x]->pGlyphsWidths->pWidths )
					{
						free(pParams->myObjsTable[x]->pGlyphsWidths->pWidths);
						pParams->myObjsTable[x]->pGlyphsWidths->pWidths = NULL;
					}

					pParams->myObjsTable[x]->pGlyphsWidths->WidthsArraySize = 0;
					pParams->myObjsTable[x]->pGlyphsWidths->FirstChar = 0;
					pParams->myObjsTable[x]->pGlyphsWidths->LastChar = 0;
					pParams->myObjsTable[x]->pGlyphsWidths->MissingWidth = 0;
					pParams->myObjsTable[x]->pGlyphsWidths->dFontSpaceWidth = -1.0;

					free(pParams->myObjsTable[x]->pGlyphsWidths);
					pParams->myObjsTable[x]->pGlyphsWidths = NULL;
				}

				if ( NULL != pParams->myObjsTable[x]->pszDirectFontResourceString )
				{
					free(pParams->myObjsTable[x]->pszDirectFontResourceString);
					pParams->myObjsTable[x]->pszDirectFontResourceString = NULL;
					pParams->myObjsTable[x]->lenDirectFontResourceString = 0;
				}
				if ( NULL != pParams->myObjsTable[x]->pszDirectGsResourceString )
				{
					free(pParams->myObjsTable[x]->pszDirectGsResourceString);
					pParams->myObjsTable[x]->pszDirectGsResourceString = NULL;
					pParams->myObjsTable[x]->lenDirectGsResourceString = 0;
				}

				free(pParams->myObjsTable[x]);
				pParams->myObjsTable[x] = NULL;
			}
		}

		free(pParams->myObjsTable);
		pParams->myObjsTable = NULL;
	}

	if ( NULL != pParams->pPagesTree )
	{
		treeFree(pParams->pPagesTree);
		pParams->pPagesTree = NULL;
	}

	if ( NULL != pParams->pPagesArray )
	{
		free(pParams->pPagesArray);
		pParams->pPagesArray = NULL;
	}

	htFree(&(pParams->myCharSetHashTable));

	genhtFree(&(pParams->myHT_ImageObjs));

	if ( NULL != pParams->myTST.pRoot )
	{
		tstFreeRecursive(&(pParams->myTST), pParams->myTST.pRoot);
	}

	if ( NULL != pParams->pText )
	{
		free(pParams->pText);
		pParams->pText = NULL;
	}

	if ( NULL != pParams->pCodeSpaceRangeArray )
	{
		free(pParams->pCodeSpaceRangeArray);
		pParams->pCodeSpaceRangeArray = NULL;
	}

	if ( NULL != pParams->pwszCurrentWord )
	{
		free(pParams->pwszCurrentWord);
		pParams->pwszCurrentWord = NULL;
	}

	if ( NULL != pParams->pwszPreviousWord )
	{
		free(pParams->pwszPreviousWord);
		pParams->pwszPreviousWord = NULL;
	}

	if ( NULL != pParams->pszDirectFontResourceString )
	{
		free(pParams->pszDirectFontResourceString);
		pParams->pszDirectFontResourceString = NULL;
	}
	if ( NULL != pParams->pszDirectGsResourceString )
	{
		free(pParams->pszDirectGsResourceString);
		pParams->pszDirectGsResourceString = NULL;
	}

	// 1. Clear the cache (which now holds paCustomizedFont_CharSet and sequences)
	// The current font's arrays: if they are not in the cache (due to a full cache or a parsing failure), we free them here.	FreeUncachedFontArrays(pParams);
	FreeFontCache(pParams);
	pParams->paCustomizedFont_CharSet = NULL;
	pParams->sequences = NULL;
	pParams->nNonNulLSequences = 0;

	// 2. Let's reset the pointers in Params (the memory has already been freed by FreeFontCache)
	pParams->paCustomizedFont_CharSet = NULL;
	pParams->sequences = NULL;
	pParams->nNonNulLSequences = 0;

	// 3. Free pArrayUnicode (it is NOT managed by the cache)
	if ( NULL != pParams->pArrayUnicode )
	{
		free(pParams->pArrayUnicode);
		pParams->pArrayUnicode = NULL;
	}

	// Bidi state: normally already reset at the end of the page; here, we cover error paths.
	BidiReset(&(pParams->myBidi));

	// (the output file, if present, belongs to the caller: it is closed by the command-line program)

	if ( NULL != pParams->myPdfTrailer.pIndexArray )
	{
		for ( int i = 0; i < pParams->myPdfTrailer.indexArraySize; i++ )
		{
			if ( NULL != pParams->myPdfTrailer.pIndexArray[i] )
			{
				free(pParams->myPdfTrailer.pIndexArray[i]);
				pParams->myPdfTrailer.pIndexArray[i] = NULL;
			}
		}
		free(pParams->myPdfTrailer.pIndexArray);
		pParams->myPdfTrailer.pIndexArray = NULL;
	}

	if ( NULL != pParams->currentObjStm.pszDecodedStream )
	{
		free(pParams->currentObjStm.pszDecodedStream);
		pParams->currentObjStm.pszDecodedStream = NULL;
	}

	genhtTraverse(&(pParams->myCMapHT), myGenOnTraverseForFreeData);
	genhtFree( &(pParams->myCMapHT) );

	if (pParams->myPdfTrailer.pID0Bytes != NULL)
	{
		free(pParams->myPdfTrailer.pID0Bytes);
		pParams->myPdfTrailer.pID0Bytes = NULL;
	}
	pParams->myPdfTrailer.lenID0 = 0;

	if (pParams->myPdfTrailer.pID1Bytes != NULL)
	{
		free(pParams->myPdfTrailer.pID1Bytes);
		pParams->myPdfTrailer.pID1Bytes = NULL;
	}
	pParams->myPdfTrailer.lenID1 = 0;

	FreeCryptoInputBuffers(pParams);

	// Free the cryptographic output that you may have left.
	if (pParams->pCryptoParams != NULL)
	{
		PdfCryptoParams_FreeOutput(pParams->pCryptoParams);

		free(pParams->pCryptoParams);
		pParams->pCryptoParams = NULL;
	}

	return retValue;
}

// Symbolic name of the token type (for error messages)
static const char *GetTokenTypeName(int nType)
{
	switch ( nType )
	{
		case T_ERROR: return "T_ERROR";
		case T_UNKNOWN: return "T_UNKNOWN";
		case T_EOF: return "T_EOF";
		case T_STRING: return "T_STRING";
		case T_STRING_LITERAL: return "T_STRING_LITERAL";
		case T_STRING_HEXADECIMAL: return "T_STRING_HEXADECIMAL";
		case T_NAME: return "T_NAME";
		case T_INT_LITERAL: return "T_INT_LITERAL";
		case T_REAL_LITERAL: return "T_REAL_LITERAL";
		case T_OPAREN: return "T_OPAREN";
		case T_CPAREN: return "T_CPAREN";
		case T_QOPAREN: return "T_QOPAREN";
		case T_QCPAREN: return "T_QCPAREN";
		case T_DICT_BEGIN: return "T_DICT_BEGIN";
		case T_DICT_END: return "T_DICT_END";
		case T_KW_NULL: return "T_KW_NULL";
		case T_KW_OBJ: return "T_KW_OBJ";
		case T_KW_ENDOBJ: return "T_KW_ENDOBJ";
		case T_KW_STREAM: return "T_KW_STREAM";
		case T_KW_ENDSTREAM: return "T_KW_ENDSTREAM";
		case T_KW_FALSE: return "T_KW_FALSE";
		case T_KW_TRUE: return "T_KW_TRUE";
		case T_KW_R: return "T_KW_R";
		case T_LEFT_CURLY_BRACKET: return "T_LEFT_CURLY_BRACKET";
		case T_RIGHT_CURLY_BRACKET: return "T_RIGHT_CURLY_BRACKET";
		case T_VOID_STRING: return "T_VOID_STRING";
		case T_CONTENT_LQUOTE: return "T_CONTENT_LQUOTE";
		case T_CONTENT_RQUOTE: return "T_CONTENT_RQUOTE";
		case T_CONTENT_OP_BI: return "T_CONTENT_OP_BI";
		case T_CONTENT_OP_ID: return "T_CONTENT_OP_ID";
		case T_CONTENT_OP_EI: return "T_CONTENT_OP_EI";
		case T_CONTENT_OP_begincodespacerange: return "T_CONTENT_OP_begincodespacerange";
		case T_CONTENT_OP_endcodespacerange: return "T_CONTENT_OP_endcodespacerange";
		case T_CONTENT_OP_beginbfchar: return "T_CONTENT_OP_beginbfchar";
		case T_CONTENT_OP_endbfchar: return "T_CONTENT_OP_endbfchar";
		case T_CONTENT_OP_beginbfrange: return "T_CONTENT_OP_beginbfrange";
		case T_CONTENT_OP_endbfrange: return "T_CONTENT_OP_endbfrange";
		case T_CONTENT_OP_begincidchar: return "T_CONTENT_OP_begincidchar";
		case T_CONTENT_OP_endcidchar: return "T_CONTENT_OP_endcidchar";
		case T_CONTENT_OP_begincidrange: return "T_CONTENT_OP_begincidrange";
		case T_CONTENT_OP_endcidrange: return "T_CONTENT_OP_endcidrange";
		case T_CONTENT_OP_beginnotdefrange: return "T_CONTENT_OP_beginnotdefrange";
		case T_CONTENT_OP_endnotdefrange: return "T_CONTENT_OP_endnotdefrange";
		case T_CONTENT_OP_beginnotdefchar: return "T_CONTENT_OP_beginnotdefchar";
		case T_CONTENT_OP_endnotdefchar: return "T_CONTENT_OP_endnotdefchar";
		case T_CONTENT_OP_usecmap: return "T_CONTENT_OP_usecmap";
		case T_CONTENT_OP_BT: return "T_CONTENT_OP_BT";
		case T_CONTENT_OP_ET: return "T_CONTENT_OP_ET";
		case T_CONTENT_OP_TD: return "T_CONTENT_OP_TD";
		case T_CONTENT_OP_Td: return "T_CONTENT_OP_Td";
		case T_CONTENT_OP_Tm: return "T_CONTENT_OP_Tm";
		case T_CONTENT_OP_TSTAR: return "T_CONTENT_OP_TSTAR";
		case T_CONTENT_OP_Tj: return "T_CONTENT_OP_Tj";
		case T_CONTENT_OP_TJ: return "T_CONTENT_OP_TJ";
		case T_CONTENT_OP_SINGLEQUOTE: return "T_CONTENT_OP_SINGLEQUOTE";
		case T_CONTENT_OP_DOUBLEQUOTE: return "T_CONTENT_OP_DOUBLEQUOTE";
		case T_CONTENT_OP_Tc: return "T_CONTENT_OP_Tc";
		case T_CONTENT_OP_Tw: return "T_CONTENT_OP_Tw";
		case T_CONTENT_OP_Tz: return "T_CONTENT_OP_Tz";
		case T_CONTENT_OP_TL: return "T_CONTENT_OP_TL";
		case T_CONTENT_OP_Ts: return "T_CONTENT_OP_Ts";
		case T_CONTENT_OP_Tr: return "T_CONTENT_OP_Tr";
		case T_CONTENT_OP_Tf: return "T_CONTENT_OP_Tf";
		case T_CONTENT_OP_Do: return "T_CONTENT_OP_Do";
		case T_CONTENT_OP_cm: return "T_CONTENT_OP_cm";
		case T_CONTENT_OP_q: return "T_CONTENT_OP_q";
		case T_CONTENT_OP_Q: return "T_CONTENT_OP_Q";
		case T_CONTENT_OP_MP: return "T_CONTENT_OP_MP";
		case T_CONTENT_OP_DP: return "T_CONTENT_OP_DP";
		case T_CONTENT_OP_BMC: return "T_CONTENT_OP_BMC";
		case T_CONTENT_OP_BDC: return "T_CONTENT_OP_BDC";
		case T_CONTENT_OP_EMC: return "T_CONTENT_OP_EMC";
		case T_CONTENT_OP_BX: return "T_CONTENT_OP_BX";
		case T_CONTENT_OP_EX: return "T_CONTENT_OP_EX";
		case T_CONTENT_OP_w: return "T_CONTENT_OP_w";
		case T_CONTENT_OP_J: return "T_CONTENT_OP_J";
		case T_CONTENT_OP_j: return "T_CONTENT_OP_j";
		case T_CONTENT_OP_M: return "T_CONTENT_OP_M";
		case T_CONTENT_OP_d: return "T_CONTENT_OP_d";
		case T_CONTENT_OP_ri: return "T_CONTENT_OP_ri";
		case T_CONTENT_OP_i: return "T_CONTENT_OP_i";
		case T_CONTENT_OP_gs: return "T_CONTENT_OP_gs";
		case T_CONTENT_OP_m: return "T_CONTENT_OP_m";
		case T_CONTENT_OP_l: return "T_CONTENT_OP_l";
		case T_CONTENT_OP_c: return "T_CONTENT_OP_c";
		case T_CONTENT_OP_v: return "T_CONTENT_OP_v";
		case T_CONTENT_OP_y: return "T_CONTENT_OP_y";
		case T_CONTENT_OP_h: return "T_CONTENT_OP_h";
		case T_CONTENT_OP_re: return "T_CONTENT_OP_re";
		case T_CONTENT_OP_S: return "T_CONTENT_OP_S";
		case T_CONTENT_OP_s: return "T_CONTENT_OP_s";
		case T_CONTENT_OP_f: return "T_CONTENT_OP_f";
		case T_CONTENT_OP_F: return "T_CONTENT_OP_F";
		case T_CONTENT_OP_fSTAR: return "T_CONTENT_OP_fSTAR";
		case T_CONTENT_OP_B: return "T_CONTENT_OP_B";
		case T_CONTENT_OP_BSTAR: return "T_CONTENT_OP_BSTAR";
		case T_CONTENT_OP_b: return "T_CONTENT_OP_b";
		case T_CONTENT_OP_bSTAR: return "T_CONTENT_OP_bSTAR";
		case T_CONTENT_OP_n: return "T_CONTENT_OP_n";
		case T_CONTENT_OP_W: return "T_CONTENT_OP_W";
		case T_CONTENT_OP_WSTAR: return "T_CONTENT_OP_WSTAR";
		case T_CONTENT_OP_d0: return "T_CONTENT_OP_d0";
		case T_CONTENT_OP_d1: return "T_CONTENT_OP_d1";
		case T_CONTENT_OP_CS: return "T_CONTENT_OP_CS";
		case T_CONTENT_OP_cs: return "T_CONTENT_OP_cs";
		case T_CONTENT_OP_SC: return "T_CONTENT_OP_SC";
		case T_CONTENT_OP_SCN: return "T_CONTENT_OP_SCN";
		case T_CONTENT_OP_sc: return "T_CONTENT_OP_sc";
		case T_CONTENT_OP_scn: return "T_CONTENT_OP_scn";
		case T_CONTENT_OP_G: return "T_CONTENT_OP_G";
		case T_CONTENT_OP_g: return "T_CONTENT_OP_g";
		case T_CONTENT_OP_RG: return "T_CONTENT_OP_RG";
		case T_CONTENT_OP_rg: return "T_CONTENT_OP_rg";
		case T_CONTENT_OP_K: return "T_CONTENT_OP_K";
		case T_CONTENT_OP_k: return "T_CONTENT_OP_k";
		case T_CONTENT_OP_sh: return "T_CONTENT_OP_sh";
		default: return "?";
	}
}

int match(Params *pParams, TokenTypeEnum ExpectedToken, char *pszFunctionName)
{
	int retValue = 1;
	char szError[1024];

	if ( pParams->myToken.Type == ExpectedToken )
	{
		GetNextToken(pParams);
	}
	else
	{
		int objNum = -1;
		int objGen = -1;
		int bValidObj = 0;

		retValue = 0;
		
		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_MATCH)
		snprintf(szError, 1024, "\nDEBUG FUNCTION match: nCurrentParsingObj = %u, nObjsTableSizeFromPrescanFile = %u\n", pParams->nCurrentParsingObj, pParams->nObjsTableSizeFromPrescanFile);
		myShowErrorMessage(pParams, szError, 1);
		#endif

		if ( NULL != pParams &&
		     NULL != pParams->myObjsTable &&
		     pParams->nCurrentParsingObj < pParams->nObjsTableSizeFromPrescanFile &&
		     NULL != pParams->myObjsTable[pParams->nCurrentParsingObj] )
		{
			objNum = pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Number;
			objGen = pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Generation;

			// Dumping an object is only possible for objects that are in use or compressed within an object stream:
			// for other types (free, reserved, unknown), LoadFirstBlock would trigger a second, unnecessary error.
			if ( OBJ_TYPE_IN_USE == pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Type ||
			     OBJ_TYPE_STREAM == pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Type )
			{
				bValidObj = 1;
			}
		}

		if ( NULL != pszFunctionName )
		{
			snprintf(szError, 1024, "\nERROR(OBJ num = %d, gen = %d): FUNCTION match(called by function '%s' -> syntax error: Expected token no. %d -> (%s), found token no. %d -> (%s)\n", objNum, objGen, pszFunctionName, ExpectedToken, GetTokenTypeName(ExpectedToken), pParams->myToken.Type, GetTokenTypeName(pParams->myToken.Type));
			myShowErrorMessage(pParams, szError, 1);
		}
		else
		{
			snprintf(szError, 1024, "\nERROR(OBJ num = %d, gen = %d): FUNCTION match -> syntax error: Expected token no. %d -> (%s), found token no. %d -> (%s)\n", objNum, objGen, ExpectedToken, GetTokenTypeName(ExpectedToken), pParams->myToken.Type, GetTokenTypeName(pParams->myToken.Type));
			myShowErrorMessage(pParams, szError, 1);
		}

		if ( bValidObj )
		{
			{ if ( NULL != pParams->fpErrors ) PrintThisObject(pParams, pParams->nCurrentParsingObj, 0, 0, pParams->fpErrors); }
		}
	}

#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_MATCH)

	if ( 0 == retValue )
		wprintf(L"Expected token : ");

	wprintf(L"MATCH ");
	switch ( ExpectedToken )
	{
		case T_ERROR:
			wprintf(L"T_ERROR");
			break;
		case T_UNKNOWN:
			wprintf(L"T_UNKNOWN");
			break;
		case  T_EOF:
			wprintf(L"T_EOF");
			break;
		case T_STRING:
			wprintf(L"T_STRING");
			break;
		case T_STRING_LITERAL:
			wprintf(L"T_STRING_LITERAL");
			break;
		case T_STRING_HEXADECIMAL:
			wprintf(L"T_STRING_HEXADECIMAL");
			break;
		case T_NAME:
			wprintf(L"T_NAME");
			break;
		case T_INT_LITERAL:
			wprintf(L"T_INT_LITERAL");
			break;
		case T_REAL_LITERAL:
			wprintf(L"T_REAL_LITERAL");
			break;
		case T_OPAREN:		// '('
			wprintf(L"T_OPAREN");
			break;
		case T_CPAREN:		// ')'
			wprintf(L"T_CPAREN");
			break;
		case T_QOPAREN:		// '['
			wprintf(L"T_QOPAREN");
			break;
		case T_QCPAREN:		// ']'
			wprintf(L"T_QCPAREN");
			break;
		case T_DICT_BEGIN:   // "<<"
			wprintf(L"T_DICT_BEGIN");
			break;
		case T_DICT_END:     // ">>"
			wprintf(L"T_DICT_END");
			break;
		case T_KW_NULL:
			wprintf(L"T_KW_NULL");
			break;
		case T_KW_OBJ:
			wprintf(L"T_KW_OBJ");
			break;
		case T_KW_ENDOBJ:
			wprintf(L"T_KW_ENDOBJ");
			break;
		case T_KW_STREAM:
			wprintf(L"T_KW_STREAM");
			break;
		case T_KW_ENDSTREAM:
			wprintf(L"T_KW_ENDSTREAM");
			break;
		case T_KW_FALSE:
			wprintf(L"T_KW_FALSE");
			break;
		case T_KW_TRUE:
			wprintf(L"T_KW_TRUE");
			break;
		case T_KW_R:
			wprintf(L"T_KW_R");
			break;
		default:
			break;
	}

	if ( 0 == retValue )
		wprintf(L" <> Found token : ");

	PrintToken(&(pParams->myToken), '\n', '\n', 1);

#endif

	return retValue;
}

int matchLengthObj(Params *pParams, TokenTypeEnum ExpectedToken, char *pszFunctionName)
{
	int retValue = 1;

	if ( pParams->myTokenLengthObj.Type == ExpectedToken )
	{
		GetNextTokenLengthObj(pParams);
	}
	else
	{
		retValue = 0;

		if ( NULL != pszFunctionName )
		{
			snprintf(pParams->szError, 8192, "\nERROR(OBJ num = %d, gen = %d): FUNCTION matchLengthObj(called by function '%s' -> syntax error: Expected token no. %d, found token no. %d\n", pParams->myObjsTable[pParams->nCurrentParsingLengthObj]->Obj.Number, pParams->myObjsTable[pParams->nCurrentParsingLengthObj]->Obj.Generation, pszFunctionName, ExpectedToken, pParams->myToken.Type);
			myShowErrorMessage(pParams, pParams->szError, 1);
		}
		else
		{
			snprintf(pParams->szError, 8192, "\nERROR(OBJ num = %d, gen = %d): FUNCTION matchLengthObj -> syntax error: Expected token no. %d, found token no. %d\n", pParams->myObjsTable[pParams->nCurrentParsingLengthObj]->Obj.Number, pParams->myObjsTable[pParams->nCurrentParsingLengthObj]->Obj.Generation, ExpectedToken, pParams->myToken.Type);
			myShowErrorMessage(pParams, pParams->szError, 1);
		}
	}

#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_MATCH)

	if ( 0 == retValue )
		wprintf(L"Expected token : ");

	switch ( ExpectedToken )
	{
		case T_ERROR:
			wprintf(L"T_ERROR");
			break;
		case T_UNKNOWN:
			wprintf(L"T_UNKNOWN");
			break;
		case  T_EOF:
			wprintf(L"T_EOF");
			break;
		case T_STRING:
			wprintf(L"T_STRING");
			break;
		case T_STRING_LITERAL:
			wprintf(L"T_STRING_LITERAL");
			break;
		case T_STRING_HEXADECIMAL:
			wprintf(L"T_STRING_HEXADECIMAL");
			break;
		case T_NAME:
			wprintf(L"T_NAME");
			break;
		case T_INT_LITERAL:
			wprintf(L"T_INT_LITERAL");
			break;
		case T_REAL_LITERAL:
			wprintf(L"T_REAL_LITERAL");
			break;
		case T_OPAREN:		// '('
			wprintf(L"T_OPAREN");
			break;
		case T_CPAREN:		// ')'
			wprintf(L"T_CPAREN");
			break;
		case T_QOPAREN:		// '['
			wprintf(L"T_QOPAREN");
			break;
		case T_QCPAREN:		// ']'
			wprintf(L"T_QCPAREN");
			break;
		case T_DICT_BEGIN:   // "<<"
			wprintf(L"T_DICT_BEGIN");
			break;
		case T_DICT_END:     // ">>"
			wprintf(L"T_DICT_END");
			break;
		case T_KW_NULL:
			wprintf(L"T_KW_NULL");
			break;
		case T_KW_OBJ:
			wprintf(L"T_KW_OBJ");
			break;
		case T_KW_ENDOBJ:
			wprintf(L"T_KW_ENDOBJ");
			break;
		case T_KW_STREAM:
			wprintf(L"T_KW_STREAM");
			break;
		case T_KW_ENDSTREAM:
			wprintf(L"T_KW_ENDSTREAM");
			break;
		case T_KW_FALSE:
			wprintf(L"T_KW_FALSE");
			break;
		case T_KW_TRUE:
			wprintf(L"T_KW_TRUE");
			break;
		case T_KW_R:
			wprintf(L"T_KW_R");
			break;
		default:
			break;
	}

	if ( 0 == retValue )
		wprintf(L" <> Found token : ");

	PrintToken(&(pParams->myToken), '\0', ' ', 1);

#endif

	return retValue;
}

int myOnTraverse(const void* key, uint32_t keySize, void* data, uint32_t dataSize, uint32_t bContentAlreadyProcessed)
{
	UNUSED(keySize);
	UNUSED(dataSize);

	int *pIntData = (int*)data;

	if ( NULL != data )
		wprintf(L"\t\tKey -> '%s' -> %d 0 R\n", (char*)key, *pIntData);
	else
		wprintf(L"\t\tKey -> '%s' -> NULL DATA\n", (char*)key);

	if ( bContentAlreadyProcessed )
		wprintf(L"\t\tCONTENT ALREADY PROCESSED\n\n");
	else
		wprintf(L"\t\tCONTENT WAITING TO BE PROCESSED\n\n");

	return 1;
}

int PushXObjDecodedContent(Params *pParams, int nPageNumber, int nXObjNumber)
{
	int retValue = 1;

	unsigned long int k;

	size_t DecodedStreamSize = 0;

	#if !defined(MYDEBUG_PRINT_ALL) && !defined(MYDEBUG_PRINT_ON_ManageContent_PrintContent) && !defined(MYDEBUG_PRINT_ON_ManageContent_PrintContent_HEXCODECHAR)
	UNUSED(k);
	#endif

	#if !defined(MYDEBUG_PRINT_ALL) && !defined(MYDEBUG_PRINT_ON_ManageContent_FN)
	UNUSED(nPageNumber);
	UNUSED(nXObjNumber);
	#endif

	if ( pParams->CurrentContent.bExternalFile )
	{
		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ManageContent_FN)
		wprintf(L"PushXObjDecodedContent: the stream refers to an external file\n");
		#endif

		retValue = 0;

		goto uscita;
	}

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ManageContent_FN)
	wprintf(L"***** START PushXObjDecodedContent PAGE SCOPE TRAVERSE *****\n\n");
	scopeTraverse(&(pParams->pPagesArray[nPageNumber].myScopeHT_XObjRef), myOnTraverse, 0);
	wprintf(L"***** END   PushXObjDecodedContent PAGE SCOPE TRAVERSE *****\n");
	#endif

	if ( pParams->CurrentContent.LengthFromPdf > 0 )
	{
		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ManageContent_FN)
		wprintf(L"\nPRINTING STREAM(Page %d) no. %d *********************:\n", nPageNumber, nXObjNumber);
		#endif

		// PUSH
		pParams->nStreamsStackTop++;

		pParams->pMyBlockSrc = NULL;
		pParams->myStreamsStack[pParams->nStreamsStackTop].pszDecodedStream = NULL;

		pParams->myStreamsStack[pParams->nStreamsStackTop].bStreamState = 1;
		pParams->myStreamsStack[pParams->nStreamsStackTop].bStringIsDecoded = 1;
		pParams->myStreamsStack[pParams->nStreamsStackTop].blockCurPos = 0;

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ManageContent_FN)
		wprintf(L"PushXObjDecodedContent -> AFTER STACK PUSH: pParams->nStreamsStackTop = %d\n", pParams->nStreamsStackTop);
		wprintf(L"STREAM -> Length = %lu", pParams->CurrentContent.LengthFromPdf);
		wprintf(L"\n");
		#endif

		pParams->pMyBlockSrc = NULL;
		pParams->myStreamsStack[pParams->nStreamsStackTop].pszDecodedStream = getDecodedStream(pParams, &DecodedStreamSize, NULL);
		if ( NULL ==  pParams->myStreamsStack[pParams->nStreamsStackTop].pszDecodedStream )
		{
			retValue = 0;
			goto uscita;
		}

		pParams->myStreamsStack[pParams->nStreamsStackTop].DecodedStreamSize = DecodedStreamSize;
		pParams->myStreamsStack[pParams->nStreamsStackTop].blockLen = pParams->myStreamsStack[pParams->nStreamsStackTop].DecodedStreamSize;

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ManageContent_PrintContent)
		wprintf(L"\nPushXObjDecodedContent(XOBJ %d) -> START OF OUTGOING DECODED STREAM:\n", nXObjNumber);
		for ( k = 0; k < DecodedStreamSize; k++ )
		{
			if ( pParams->myStreamsStack[pParams->nStreamsStackTop].pszDecodedStream[k] == '\0' )
				wprintf(L"\\0");
			else
				wprintf(L"%c", pParams->myStreamsStack[pParams->nStreamsStackTop].pszDecodedStream[k]);
		}
		wprintf(L"PushXObjDecodedContent(XOBJ %d) -> END OF OUTGOING DECODED STREAM.\n\n", nXObjNumber);
		#endif

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ManageContent_PrintContent_HEXCODECHAR)
		wprintf(L"\nPushXObjDecodedContent(XOBJ %d) -> START OF OUTGOING DECODED STREAM(HEXCODECHAR):\n", nXObjNumber);
		for ( k = 0; k < DecodedStreamSize; k++ )
		{
			if ( pParams->myStreamsStack[pParams->nStreamsStackTop].pszDecodedStream[k] == '\0' )
				wprintf(L"<00>");
			else
				wprintf(L"<%X>", pParams->myStreamsStack[pParams->nStreamsStackTop].pszDecodedStream[k]);
		}
		wprintf(L"PushXObjDecodedContent(XOBJ %d) -> END OF OUTGOING DECODED STREAM(HEXCODECHAR).\n\n", nXObjNumber);
		#endif

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ManageContent_FN)
		wprintf(L"END OF STREAM(Page %d) no. %d:     *********************.\n", nPageNumber, nXObjNumber);
		#endif
	}

uscita:

	return retValue;
}

int InsertWordIntoTst(Params *pParams)
{
	int k;

	pParams->pwszCurrentWord[pParams->idxCurrentWordChar] = L'\0';

	if ( pParams->idxCurrentWordChar > 0 )
	{
		if ( !(pParams->bStateSillab) )
		{
			pParams->myTST.pRoot = tstInsertRecursive(pParams->myTST.pRoot, pParams->pwszCurrentWord, NULL, 0, NULL);

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_TST)
			wprintf(L"(%ls)\n", pParams->pwszCurrentWord);
			#endif

			pParams->idxCurrentWordChar = pParams->idxPreviousWordChar = 0;
			while ( L'\0' != pParams->pwszCurrentWord[pParams->idxCurrentWordChar] )
			{
				pParams->pwszPreviousWord[pParams->idxPreviousWordChar++] = pParams->pwszCurrentWord[pParams->idxCurrentWordChar++];
			}
			pParams->pwszPreviousWord[pParams->idxPreviousWordChar] = L'\0';

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SPLITTING_WORDS)
			// ************************************************************************************************************
			wprintf(L"\nINSERTING (%ls) INTO THE TERNARY SEARCH TREE.\n", pParams->pwszCurrentWord);
			wprintf(L"\tPREVIOUS WORD = (%ls)\n\n", pParams->pwszPreviousWord);
			// ************************************************************************************************************
			#endif

			pParams->idxCurrentWordChar = 0;
		}
		else
		{
			k = 0;
			while ( k < pParams->idxCurrentWordChar )
			{
				pParams->pwszPreviousWord[pParams->idxPreviousWordChar + k] = pParams->pwszCurrentWord[k];
				k++;
			}
			pParams->pwszPreviousWord[pParams->idxPreviousWordChar + k] = L'\0';

			pParams->myTST.pRoot = tstInsertRecursive(pParams->myTST.pRoot, pParams->pwszPreviousWord, NULL, 0, NULL);

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_TST)
			wprintf(L"(%ls)\n", pParams->pwszPreviousWord);
			#endif


			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SPLITTING_WORDS)
			// ************************************************************************************************************
			wprintf(L"\nINSERTING (%ls) INTO THE TERNARY SEARCH TREE.\n", pParams->pwszCurrentWord);
			wprintf(L"\tPREVIOUS WORD = (%ls)\n\n", pParams->pwszPreviousWord);
			// ************************************************************************************************************
			#endif


			pParams->idxCurrentWordChar = 0;
			pParams->idxPreviousWordChar = 0;

			pParams->bStateSillab = 0;
		}
	}

	return 1;
}

void MultiplyTransMatrix(TransMatrix *pA, TransMatrix *pB, TransMatrix *pRes)
{
	// [Aa Ab 0] [Ba Bb 0] [aNew bNew 0]
	// [Ac Ad 0]
	// [Ae Af 1]

	// aNew = (Aa * Ba) + (Ab * Bc) + (0 * Be)
	// bNew = (Aa * Bb) + (Ab * Bd) + (0 * Bf)
	// 0 = (Aa * 0 ) + (Ab * 0 ) + (0 * 1 )
	// cNew = (Ac * Ba) + (Ad * Bc) + (0 * Be)
	// dNew = (Ac * Bb) + (Ad * Bd) + (0 * Bf)
	// 0 = (Ac * 0 ) + (Ad * 0 ) + (0 * 1 )
	// eNew = (Ae * Ba) + (Af * Bc) + (1 * Be)
	// fNew = (Ae * Bb) + (Af * Bd) + (1 * Bf)
	// 1 = (Ae * 0 ) + (Af * 0 ) + (1 * 1 )

	pRes->a = (pA->a * pB->a) + (pA->b * pB->c);
	pRes->b = (pA->a * pB->b) + (pA->b * pB->d);

	pRes->c = (pA->c * pB->a) + (pA->d * pB->c);
	pRes->d = (pA->c * pB->b) + (pA->d * pB->d);

	pRes->e = (pA->e * pB->a) + (pA->f * pB->c) + pB->e;
	pRes->f = (pA->e * pB->b) + (pA->f * pB->d) + pB->f;
}

int VlRbtCompareFuncCol(const void* pKey1, uint32_t keysize1, const void* pKey2, uint32_t keysize2)
{
	UNUSED(keysize1);
	UNUSED(keysize2);

	vlrbtKey_t *pMyKey1 = (vlrbtKey_t*)pKey1;
	vlrbtKey_t *pMyKey2 = (vlrbtKey_t*)pKey2;

	if ( pMyKey1->col < pMyKey2->col )
	{
		return -1;
	}
	else if ( pMyKey1->col > pMyKey2->col )
	{
		return 1;
	}
	else // pMyKey1->col ==pMyKey2->col; LET'S COMPARE THE LINES.
	{
		if ( pMyKey1->row > pMyKey2->row )
		{
			//return 1;
			return -1;   // Because the lines go from the bottom to the top
		}
		else if ( pMyKey1->row < pMyKey2->row )
		{
			//return -1;
			return 1;    // Because the lines go from the bottom to the top
		}
		else // pMyKey1->row == pMyKey2->row; Let's compare the reading order.
		{
			if ( pMyKey1->ord > pMyKey2->ord )
			{
				return 1;
			}
			else if ( pMyKey1->ord < pMyKey2->ord )
			{
				return -1;
			}
			else
			{
				return 0;
			}
		}
	}
}

int VlRbtCompareFuncRow(const void* pKey1, uint32_t keysize1, const void* pKey2, uint32_t keysize2)
{
	UNUSED(keysize1);
	UNUSED(keysize2);

	vlrbtKey_t *pMyKey1 = (vlrbtKey_t*)pKey1;
	vlrbtKey_t *pMyKey2 = (vlrbtKey_t*)pKey2;

	if ( pMyKey1->row > pMyKey2->row )
	{
		return -1;   // Because the lines go from the bottom to the top
	}
	else if ( pMyKey1->row < pMyKey2->row )
	{
		return 1;    // Because the lines go from the bottom to the top
	}
	else // pMyKey1->row == pMyKey2->row; LET'S COMPARE THE COLUMNS.
	{
		if ( pMyKey1->col < pMyKey2->col )
		{
			return -1;
		}
		else if ( pMyKey1->col > pMyKey2->col )
		{
			return 1;
		}
		else // pMyKey1->col=pMyKey2->col; Compare The reading order.
		{
			if ( pMyKey1->ord > pMyKey2->ord )
			{
				return 1;
			}
			else if ( pMyKey1->ord < pMyKey2->ord )
			{
				return -1;
			}
			else
			{
				return 0;
			}
		}
	}
}

int VlRbtCompareFuncOrd(const void* pKey1, uint32_t keysize1, const void* pKey2, uint32_t keysize2)
{
	UNUSED(keysize1);
	UNUSED(keysize2);

	vlrbtKey_t *pMyKey1 = (vlrbtKey_t*)pKey1;
	vlrbtKey_t *pMyKey2 = (vlrbtKey_t*)pKey2;

	if ( pMyKey1->ord > pMyKey2->ord )
	{
		return 1;
	}
	else if ( pMyKey1->ord < pMyKey2->ord )
	{
		return -1;
	}
	else // pMyKey1->ord == pMyKey2->ord; LET'S COMPARE THE COLUMNS.
	{
		if ( pMyKey1->col < pMyKey2->col )
		{
			return -1;
		}
		else if ( pMyKey1->col > pMyKey2->col )
		{
			return 1;
		}
		else // pMyKey1->col ==pMyKey2->col; LET'S COMPARE THE ROWS.
		{
			if ( pMyKey1->row > pMyKey2->row )
			{
				return -1; // Because the lines go from the bottom to the top
			}
			else if ( pMyKey1->row < pMyKey2->row )
			{
				return 1; // Because the lines go from the bottom to the top
			}
			else
			{
				return 0;
			}
		}
	}
}


int VlRbtOnTraverseFunc(void* pCurrNode)
{
	double xDiff;

	double dFontSpaceWidth;
	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SINGLE_CHAR_COORD3)
	double dFontSpaceWidthScaled;
	double dFontSpaceWidthPrevScaled;
	#endif
	double dFontSpaceWidthCurr;
	double dFontSpaceWidthPrev;

	double TcCurr;
	double TcPrev;

	uint32_t FontObjRefCurr;
	uint32_t FontObjRefPrev;

	wchar_t prevChar;
	double prevRow;
	double prevXCoordNext;

	vlrbtTreeNode *pPredecessor;
	
	double sogliaSpazio;

	vlrbtTreeNode *pMyCurrNode = (vlrbtTreeNode*)pCurrNode;

	vlrbtKey_t *pMyKey = (vlrbtKey_t*)pMyCurrNode->pKey;
	vlrbtData_t *pMyData = (vlrbtData_t*)pMyCurrNode->pData;

	vlrbtKey_t *pMyKeyPredecessor = NULL;
	vlrbtData_t *pMyDataPredecessor = NULL;

	vlrbtTreePredecessor(pCurrNode, &pPredecessor);

	if ( NULL != pPredecessor )
	{
		pMyKeyPredecessor = (vlrbtKey_t*)pPredecessor->pKey;
		pMyDataPredecessor = (vlrbtData_t*)pPredecessor->pData;

		prevChar = pMyDataPredecessor->c;
		prevRow = pMyKeyPredecessor->row;
		prevXCoordNext = pMyDataPredecessor->xCoordNext;
		dFontSpaceWidthPrev = pMyDataPredecessor->currFontSpaceWidthScaled;
		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SINGLE_CHAR_COORD3)
		dFontSpaceWidthPrevScaled = pMyDataPredecessor->currFontSpaceWidthScaled;
		#endif
		TcPrev = pMyDataPredecessor->Tc;
		FontObjRefPrev = pMyDataPredecessor->currFontObjRef;
		
		// --- INITIAL DEDUPLICATION OF SOVRAPPOSTS ---
		// If two glifies are drawn practically at the same point
		// and it is the STESS character, it is a visual artifact (faux bold, shadow).
		// If the characters are different, it is not a duplicate!
		{
			double colDiff = pMyKey->col - pMyKeyPredecessor->col;
			if ( colDiff < 0.0 )
				colDiff = -colDiff;

			if ( pMyKey->row == pMyKeyPredecessor->row &&
			     colDiff < 0.01 &&
			     pMyData->c == prevChar &&
			     !pMyData->bFromActualText )
			{
				return 1;
			}
		}
	}
	else
	{
		prevChar = L'\0';
		prevRow = 0;
		prevXCoordNext = 0;
		dFontSpaceWidthPrev = pMyData->currFontSpaceWidthScaled;
		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SINGLE_CHAR_COORD3)
		dFontSpaceWidthPrevScaled = pMyData->currFontSpaceWidthScaled;
		#endif
		TcPrev = 0.0;
		FontObjRefPrev = 0;
	}

	TcCurr = pMyData->Tc;
	FontObjRefCurr = pMyData->currFontObjRef;

	dFontSpaceWidthCurr = pMyData->currFontSpaceWidthScaled;

	if ( dFontSpaceWidthCurr != dFontSpaceWidthPrev )
	{
		dFontSpaceWidth = (dFontSpaceWidthCurr + dFontSpaceWidthPrev) * 0.5;
		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SINGLE_CHAR_COORD3)
		dFontSpaceWidthScaled = (pMyData->currFontSpaceWidthScaled + dFontSpaceWidthPrevScaled) * 0.5;
		#endif
	}
	else
	{
		dFontSpaceWidth = dFontSpaceWidthCurr;
		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SINGLE_CHAR_COORD3)
		dFontSpaceWidthScaled = pMyData->currFontSpaceWidthScaled;
		#endif
	}

	if ( dFontSpaceWidth <= 0.0 )
	{
		dFontSpaceWidth = pMyData->Tfs * 0.25;
	}

	int bPrevCJK = IS_CJK(prevChar);
	int bCurrCJK = IS_CJK(pMyData->c);

	if ( pMyData->nCurrentCIDFontSubtype != 0 && (bCurrCJK || bPrevCJK) )
	{
		sogliaSpazio = pMyData->Tfs * 0.5;   // actual CID/CJK font: higher threshold
	}
	else
	{
		// For Western text (or Latin within a CID font), use font space width
		// or a proportional estimate if dFontSpaceWidth is not available
		// For Western text: we use the 50% d in the width of the scaled space.
		// The kerning (e.g. 'rt') produces a typically <= 0.25x space,
		// while a true word-break produces a gap >= 0.75x space.
		if ( dFontSpaceWidth > 0.0 )
			sogliaSpazio = dFontSpaceWidth * 0.5;
		else
			sogliaSpazio = pMyData->Tfs * 0.15;

		// Security Margin: a typographical kerning can produce a gap
		// up to ~1.5x the width of space without being a real word-break.
		// "real" spaces are L '' characters in the text and are managed
		// from the branch "prevChar == L '" (which skips this control); here
		// we only filter invisible gaps from kerning TJ, which are
		// typically ~1x the width of space (but >1.5x).
		//thresholdSpace *= 1.5;
	}

	double rowDiff = pMyKey->row - prevRow;
	if ( rowDiff < 0 )
		rowDiff = -rowDiff;

	if ( rowDiff < 0.5 )   // tolerance: same visual line
	{
		if ( pMyKeyPredecessor != NULL && SORT_GLYPHS_BY_ROW != pMyData->pParams->nSortGlyphs )
			BidiVote(&(pMyData->pParams->myBidi), prevChar, pMyData->c, pMyKeyPredecessor->col, pMyKey->col);

		// distinguish LTR from RTL comparing positions 
		int bRTL = 0;
		if ( pMyKeyPredecessor != NULL && (pMyKey->col + 0.5) < pMyKeyPredecessor->col )
		{
			bRTL = 1;
		}

		if ( bRTL )
		{
			// RTL: the current character lies at LEFT of the previous one.
			// The "gap" is (col prev - col curr) - width curr.
			xDiff = (pMyKeyPredecessor->col - pMyKey->col) - pMyData->widthScaled;
		}
		else
		{
			// LTR (or unknown): original behavior.
			xDiff = pMyKey->col - prevXCoordNext;

			if ( FontObjRefCurr == FontObjRefPrev )
			{
				if ( TcPrev != TcCurr )
				{
					xDiff += (TcPrev - TcCurr);
				}
			}
		}
	}
	else
	{
		if ( prevRow > 0.0 )
		{
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SINGLE_CHAR_COORD3)
			wprintf(L"NEW LINE: pMyKey->row = %f; pMyData->prevRow = %f (diff = %f)\n", pMyKey->row, prevRow, rowDiff);
			#endif

			pMyData->pParams->pText[pMyData->pParams->TextLength] = L'\n';
			if (pMyData->pParams->pTextFromActualText != NULL)
				pMyData->pParams->pTextFromActualText[pMyData->pParams->TextLength] = 0;
			pMyData->pParams->TextLength++;

			BidiEndLine(&(pMyData->pParams->myBidi));
		}

		xDiff = 0.0;
	}
	
	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SINGLE_CHAR_COORD3)
	wprintf(L"[%lc](row = %f; col = %f; ord = %d); width = [%f Scaled %f]; nextXCoord = %f\n", pMyData->c, pMyKey->row, pMyKey->col, pMyKey->ord, pMyData->width, pMyData->widthScaled, pMyKey->col + pMyData->widthScaled);
	wprintf(L"\tdFontSpaceWidth = [%f; Scaled = %f]; currFontSpaceWidth = %f; prevFontSpaceWidth = %f; FontSize = %f\n", dFontSpaceWidth, dFontSpaceWidthScaled, dFontSpaceWidthCurr, dFontSpaceWidthPrev, pMyData->Tfs);
	wprintf(L"\tAverage Width =[%f Scaled %f]; MaxWidth = [%f Scaled %f]; 'm' Width = [%f Scaled %f]; 'M' Width = [%f Scaled %f]\n", pMyData->avgWidth, pMyData->avgWidthScaled, pMyData->maxWidth, pMyData->maxWidthScaled, pMyData->currFontLmWidth, pMyData->currFontLmWidthScaled, pMyData->currFontUmWidth, pMyData->currFontUmWidthScaled);
	wprintf(L"\txDiff = %f; pMyKey->col = %f; prevXCoordNext = %f\n", xDiff, pMyKey->col, prevXCoordNext);
	#endif

	// True if we start buffer or after a '\n'
	int bAtLineStart = ( pMyData->pParams->TextLength == 0 || pMyData->pParams->pText[pMyData->pParams->TextLength - 1] == L'\n' );
	// Avoid automatic space only FIRST of a Bengal Combine Sign
	// from /ActualText. Do not suppress the space between two blocks
	// /ActualText distinguishes when coordinates indicate a true boundary of word.
	int bActualTextBengaliCombiningMark = 0;
	if (pMyData->bFromActualText)
	{
		wchar_t cActualText = pMyData->c;
		bActualTextBengaliCombiningMark =
			(cActualText == 0x09BC) ||
			(cActualText >= 0x09BE && cActualText <= 0x09CD) ||
			(cActualText == 0x09D7) ||
			(cActualText >= 0x09E2 && cActualText <= 0x09E3);
	}

	// A Bengal combined sign should not start a new word.
	// For other characters the normal estimate of the spaces from the coordinates remains active.
	if ( pMyData->c != L' ' && prevChar != L' ' && prevChar != L'\0' && !bAtLineStart && !bActualTextBengaliCombiningMark )
	{
		if ( bPrevCJK != bCurrCJK )
		{
			// Transition CJK <-> non-CJK: guaranteed space (Japanese typography)
			pMyData->pParams->pText[pMyData->pParams->TextLength] = L' ';
			if (pMyData->pParams->pTextFromActualText != NULL)
				pMyData->pParams->pTextFromActualText[pMyData->pParams->TextLength] = 0;
			pMyData->pParams->TextLength++;
		}
		else if ( xDiff > sogliaSpazio && !(bPrevCJK && bCurrCJK) )
		{
			// Same class: only if xDiff exceeds the threshold, and never between two CJKs
			pMyData->pParams->pText[pMyData->pParams->TextLength] = L' ';
			if (pMyData->pParams->pTextFromActualText != NULL)
				pMyData->pParams->pTextFromActualText[pMyData->pParams->TextLength] = 0;
			pMyData->pParams->TextLength++;
		}
	}

	if ( pMyData->c >= 0xFB00 && pMyData->c <= 0xFB04 )
	{
		const wchar_t *lig = NULL;
		switch ( pMyData->c )
		{
			case 0xFB00: lig = L"ff";  break;
			case 0xFB01: lig = L"fi";  break;
			case 0xFB02: lig = L"fl";  break;
			case 0xFB03: lig = L"ffi"; break;
			case 0xFB04: lig = L"ffl"; break;
		}
		if ( lig != NULL )
		{
			for ( size_t lk = 0; lig[lk] != 0; lk++ )
			{
				pMyData->pParams->pText[pMyData->pParams->TextLength] = lig[lk];
				if (pMyData->pParams->pTextFromActualText != NULL)
					pMyData->pParams->pTextFromActualText[pMyData->pParams->TextLength] = pMyData->bFromActualText ? 1 : 0;
				pMyData->pParams->TextLength++;
			}
			return 1;
		}
	}

	pMyData->pParams->pText[pMyData->pParams->TextLength] = pMyData->c;
	if (pMyData->pParams->pTextFromActualText != NULL)
		pMyData->pParams->pTextFromActualText[pMyData->pParams->TextLength] = pMyData->bFromActualText ? 1 : 0;
	pMyData->pParams->TextLength++;

	return 1;
}

double getCurrCharWidth(Params *pParams, wchar_t c, wchar_t cEncoding)
{
	double dblCurrCharWidth = -1.0;

	if (FONT_SUBTYPE_Type0 != pParams->nCurrentFontSubtype )
	{
		if ( cEncoding >= pParams->pCurrFontGlyphsWidths->FirstChar && cEncoding <= pParams->pCurrFontGlyphsWidths->LastChar )
		{
			dblCurrCharWidth = ( (cEncoding - pParams->pCurrFontGlyphsWidths->FirstChar) < pParams->pCurrFontGlyphsWidths->WidthsPhysSize ) ? pParams->pCurrFontGlyphsWidths->pWidths[cEncoding - pParams->pCurrFontGlyphsWidths->FirstChar] : -1.0;

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SINGLE_CHAR_COORD4)
			if ( L'\n' != c )
				wprintf(L"\ngetCurrCharWidth 01 -> c = '%lc'; width = %f\n", c, dblCurrCharWidth);
			else
				wprintf(L"\ngetCurrCharWidth 01 -> c = '\\n'; width = %f\n", dblCurrCharWidth);
			wprintf(L"\tc = %d; cEncoding = %d; FirstChar = %d; LastChar = %d\n", c, cEncoding, pParams->pCurrFontGlyphsWidths->FirstChar, pParams->pCurrFontGlyphsWidths->LastChar);
			#endif
		}
		else
		{
			dblCurrCharWidth = pParams->pCurrFontGlyphsWidths->MissingWidth;

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SINGLE_CHAR_COORD4)
			if ( L'\n' != c )
				wprintf(L"\ngetCurrCharWidth 02 -> c = '%lc'; width = %f\n", c, dblCurrCharWidth);
			else
				wprintf(L"\ngetCurrCharWidth 02 -> c = '\\n'; width = %f\n", dblCurrCharWidth);
			wprintf(L"\tc = %d; cEncoding = %f; FirstChar = %d; LastChar = %d\n", c, cEncoding, pParams->pCurrFontGlyphsWidths->FirstChar, pParams->pCurrFontGlyphsWidths->LastChar);
			#endif
		}
	}
	else
	{
		if ( pParams->bWisPresent )
		{
			if ( cEncoding >= pParams->pCurrFontGlyphsWidths->FirstChar && cEncoding < pParams->pCurrFontGlyphsWidths->LastChar )
			{
				dblCurrCharWidth = ( (cEncoding - pParams->pCurrFontGlyphsWidths->FirstChar) < pParams->pCurrFontGlyphsWidths->WidthsPhysSize ) ? pParams->pCurrFontGlyphsWidths->pWidths[cEncoding - pParams->pCurrFontGlyphsWidths->FirstChar] : -1.0;

				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SINGLE_CHAR_COORD4)
				if ( L'\n' != c )
					wprintf(L"\ngetCurrCharWidth 03 -> c = '%lc': width = %f\n", c, dblCurrCharWidth);
				else
					wprintf(L"\ngetCurrCharWidth 03 -> c = '\\n'; width = %f\n", dblCurrCharWidth);
				wprintf(L"\tc = %d; cEncoding = %f; FirstChar = %d; LastChar = %d\n", c, cEncoding, pParams->pCurrFontGlyphsWidths->FirstChar, pParams->pCurrFontGlyphsWidths->LastChar);
				#endif
			}
			else
			{
				dblCurrCharWidth = pParams->pCurrFontGlyphsWidths->MissingWidth;

				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SINGLE_CHAR_COORD4)
				if ( L'\n' != c )
					wprintf(L"\ngetCurrCharWidth 04 -> c = '%lc': width = %f\n", c, dblCurrCharWidth);
				else
					wprintf(L"\ngetCurrCharWidth 04 -> c = '\\n'; width = %f\n", dblCurrCharWidth);
				#endif
				wprintf(L"\tc = %d; cEncoding = %f; FirstChar = %d; LastChar = %d\n", c, cEncoding, pParams->pCurrFontGlyphsWidths->FirstChar, pParams->pCurrFontGlyphsWidths->LastChar);
			}
		}
		else
		{
			dblCurrCharWidth = pParams->pCurrFontGlyphsWidths->DW;

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SINGLE_CHAR_COORD4)
			if ( L'\n' != c )
				wprintf(L"\ngetCurrCharWidth 05 -> c = '%lc': width = %f\n", c, dblCurrCharWidth);
			else
				wprintf(L"\ngetCurrCharWidth 05 -> c = '\\n'; width = %f\n", dblCurrCharWidth);
			wprintf(L"\tc = %d; cEncoding = %f; FirstChar = %d; LastChar = %d\n", c, cEncoding, pParams->pCurrFontGlyphsWidths->FirstChar, pParams->pCurrFontGlyphsWidths->LastChar);
			#endif
		}
	}

	if ( dblCurrCharWidth < 0.0 )
	{
		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SINGLE_CHAR_COORD2) || defined(MYDEBUG_PRINT_SINGLE_CHAR_COORD4)
		wprintf(L"WARNING: Current Char Width = %f; setting it to pParams->pCurrFontGlyphsWidths->MissingWidth(%f) = %f\n", dblCurrCharWidth, pParams->pCurrFontGlyphsWidths->MissingWidth, pParams->pCurrFontGlyphsWidths->MissingWidth);
		wprintf(L"\tAlternatively I could NOT set it to pParams->pCurrFontGlyphsWidths->DW(%f) = %f\n", pParams->pCurrFontGlyphsWidths->DW, pParams->pCurrFontGlyphsWidths->DW);
		#endif

		if ( FONT_SUBTYPE_Type0 != pParams->nCurrentFontSubtype )
		{
			dblCurrCharWidth = pParams->pCurrFontGlyphsWidths->MissingWidth;
		}
		else
		{
			if ( pParams->bWisPresent )
			{
				dblCurrCharWidth = pParams->pCurrFontGlyphsWidths->MissingWidth;
			}
			else
			{
				dblCurrCharWidth = pParams->pCurrFontGlyphsWidths->DW;
			}
		}

		dblCurrCharWidth = pParams->pCurrFontGlyphsWidths->AvgWidth;
	}

	return dblCurrCharWidth;
}

unsigned int DecodeUTF16BE(const unsigned char *pBuf, size_t bufLen, size_t *pConsumed)
{
    unsigned int hi, lo;
    if (pConsumed) *pConsumed = 0;
    if (!pBuf || !pConsumed || bufLen < 2) return 0;

    hi = ((unsigned int)pBuf[0] << 8) | (unsigned int)pBuf[1];

    if (hi >= 0xD800u && hi <= 0xDBFFu) {
        if (bufLen < 4) return 0;
        lo = ((unsigned int)pBuf[2] << 8) | (unsigned int)pBuf[3];
        if (lo < 0xDC00u || lo > 0xDFFFu) return 0;
        *pConsumed = 4;
        return 0x10000u + (((hi - 0xD800u) << 10) | (lo - 0xDC00u));
    }
    if (hi >= 0xDC00u && hi <= 0xDFFFu) return 0;

    *pConsumed = 2;
    return hi;
}

// Decode an ActualText string encoded in UTF-16BE with BOM FE FF.
// Returns 1 if the string is valid, 0 if the coding is not supported/valid.
static int DecodeActualTextUTF16BE(
    const unsigned char *pRawBytes,
    size_t rawBytesLen,
    wchar_t **ppUnicode,
    size_t *pUnicodeLen)
{
    size_t inputPos = 2;
    size_t outputPos = 0;
    size_t maxUnits;
    wchar_t *pUnicode;

    if (ppUnicode == NULL || pUnicodeLen == NULL)
        return 0;

    *ppUnicode = NULL;
    *pUnicodeLen = 0;

    if (pRawBytes == NULL || rawBytesLen < 2 ||
        pRawBytes[0] != 0xFE || pRawBytes[1] != 0xFF)
        return 0;

    if (((rawBytesLen - 2) % 2) != 0)
        return 0;

    maxUnits = (rawBytesLen - 2) / 2;
    pUnicode = (wchar_t *)malloc((maxUnits + 1) * sizeof(wchar_t));
    if (pUnicode == NULL)
        return 0;

    while (inputPos < rawBytesLen)
    {
        size_t consumed = 0;
        unsigned int codePoint = DecodeUTF16BE(
            pRawBytes + inputPos, rawBytesLen - inputPos, &consumed);

        if (consumed == 0)
        {
            free(pUnicode);
            return 0;
        }

#if defined(_WIN32) || defined(_WIN64)
        if (codePoint <= 0xFFFFu)
        {
            pUnicode[outputPos++] = (wchar_t)codePoint;
        }
        else
        {
            codePoint -= 0x10000u;
            pUnicode[outputPos++] = (wchar_t)(0xD800u + (codePoint >> 10));
            pUnicode[outputPos++] = (wchar_t)(0xDC00u + (codePoint & 0x3FFu));
        }
#else
        pUnicode[outputPos++] = (wchar_t)codePoint;
#endif

        inputPos += consumed;
    }

    pUnicode[outputPos] = L'\0';
    *ppUnicode = pUnicode;
    *pUnicodeLen = outputPos;
    return 1;
}

int ManageShowTextOperator(Params *pParams, const char *szOpName,
                           wchar_t *pszString, size_t lenString,
                           wchar_t *pszEncodingString,
                           const unsigned char *pRawBytes, size_t rawBytesLen)
{
    double xCoordNext = 0.0;
    double yCoordNext = 0.0;

    double xCoordCurrent;
    double yCoordCurrent;

    double Tx = 0.0;
    double Ty = 0.0;

    TransMatrix tempTextMatrixA;
    TransMatrix tempTextMatrixB;
    TransMatrix UserSpaceMatrix;

    wchar_t cEncoding;
    wchar_t c;
    double  dblCurrCharWidth;

    double avgWidth, avgWidthScaled;
    double maxWidth, maxWidthScaled;
    double fontSpaceWidth, fontSpaceWidthScaled;
    double fontLmWidth, fontLmWidthScaled;
    double fontUmWidth, fontUmWidthScaled;

    size_t i = 0;

    wchar_t lastC = L' ';
    wchar_t lastCEncoding = 0;

	int useIdentityHCID = 0;
	int useUtf16Direct = 0;

	if (pParams->nCurrentFontSubtype == FONT_SUBTYPE_Type0 &&
		pParams->nToUnicodeStreamObjRef <= 0 &&
		pParams->bCurrentFontIdentityH &&
		pRawBytes != NULL)
	{
		useIdentityHCID = 1;
	}

	// We temporarily keep the previous heuristics
	// for other Type0 fonts, without ToUnicode.
	if (!useIdentityHCID &&
		pParams->nCurrentFontSubtype == FONT_SUBTYPE_Type0 &&
		pParams->nToUnicodeStreamObjRef <= 0 &&
		pRawBytes != NULL &&
		rawBytesLen >= 4)
	{
		size_t pairs = rawBytesLen / 2;
		size_t low_high_bytes = 0;

		for (size_t z = 0; z < pairs; z++)
		{
			unsigned char hb = pRawBytes[2 * z];

			if (hb < 0x80 || hb == 0xFE || hb == 0xFF)
				low_high_bytes++;
		}

		if (pairs > 0 && (low_high_bytes * 100 / pairs) >= 30)
		{
			useUtf16Direct = 1;
		}
	}

    size_t rawIdx = 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SINGLE_CHAR_ENCODING) || defined(DMYDEBUG_PRINT_ON_SHOW_STRING_OPERATOR) || defined(MYDEBUG_TYPE0_RAW)
	if (pParams->nCurrentPageNum == 2 && pParams->nCurrentFontSubtype == FONT_SUBTYPE_Type0 && pParams->nToUnicodeStreamObjRef <= 0)
	{
		fprintf(stderr, "[TYPE0-RAW] szTemp='%s'\n", pParams->szTemp);

		fprintf(stderr,
			"[TYPE0-RAW] EncodingObj=%d UseCMapRef=%d "
			"szTemp='%s' szUseCMap='%s'\n",
			pParams->nCurrentEncodingObj,
			pParams->nCurrentUseCMapRef,
			pParams->szTemp,
			pParams->szUseCMap);

		fprintf(stderr,
			"[TYPE0-RAW] CodeSpace1=%d CodeSpace2=%d "
			"CurrentEncodingIsUnicode=%d\n",
			pParams->bHasCodeSpaceOneByte,
			pParams->bHasCodeSpaceTwoByte,
			pParams->pCurrentEncodingArray == pParams->pArrayUnicode);

		fprintf(stderr,
			"\n[TYPE0-RAW] fontObj=%u CIDFontObj=%u "
			"BaseFont='%s' Ordering='%s' UseCMap='%s'\n",
			(unsigned)pParams->nCurrentParsingFontObjNum, (unsigned)pParams->nCurrentParsingCIDFontObjNum, pParams->szBaseFont, pParams->szCIDOrdering, pParams->szUseCMap);

		fprintf(stderr, "[TYPE0-RAW] useUtf16Direct=%d lenString=%zu rawBytesLen=%zu\n", useUtf16Direct, lenString, rawBytesLen);

		fprintf(stderr, "[TYPE0-RAW] raw bytes:");

		for (size_t z = 0; z < rawBytesLen; z++)
			fprintf(stderr, " %02X", pRawBytes[z]);

		fprintf(stderr, "\n[TYPE0-RAW] pszString:");

		if (pszString != NULL)
		{
			for (size_t z = 0; z < lenString; z++)
				fprintf(stderr, " %04X", (unsigned)pszString[z]);
		}

		fprintf(stderr, "\n[TYPE0-RAW] pszEncodingString:");

		if (pszEncodingString != NULL)
		{
			for (size_t z = 0; z < lenString; z++)
				fprintf(stderr, " %04X", (unsigned)pszEncodingString[z]);
		}

		fprintf(stderr, "\n");
	}
	#endif

	if (useIdentityHCID)
	{
    // Identity-H: each code occupies two bytes.
    // A possible isolated final byte will be managed
    // as code not valid in the main cycle.
		lenString = rawBytesLen / 2 + (rawBytesLen % 2);
	}
	else if (useUtf16Direct)
	{
		size_t idx = 0;
		size_t nChars = 0;

		while (idx < rawBytesLen)
		{
			size_t consumed = 0;

			DecodeUTF16BE(pRawBytes + idx, rawBytesLen - idx, &consumed);

			if (consumed == 0)
				consumed = 2;

			idx += consumed;
			nChars++;
		}

		lenString = nChars;
	}

    #if defined(MYDEBUG_PRINT_ALL) || defined(DMYDEBUG_PRINT_ON_SHOW_STRING_OPERATOR)
    if (pParams->nCurrentPageNum == 2 && pszString != NULL && (wcschr(pszString, L'Ｎ') || wcschr(pszString, L'N') || wcschr(pszString, L'7')))
    {
        wprintf(L"\n[NCODE] op=%hs subtype=%d toUni=%d useUtf16Direct=%d lenString=%zu rawBytesLen=%zu\n",
                szOpName, pParams->nCurrentFontSubtype,
                pParams->nToUnicodeStreamObjRef, useUtf16Direct,
                lenString, rawBytesLen);
        wprintf(L"  BaseFont='%hs' UseCMap='%hs' CIDOrdering='%hs'\n",
                pParams->szBaseFont, pParams->szUseCMap, pParams->szCIDOrdering);
        wprintf(L"  pszString='%ls'\n", pszString);
        wprintf(L"  pszEncodingString='%ls'\n", pszEncodingString);
        wprintf(L"  pRawBytes:");
        if (pRawBytes) for (size_t z = 0; z < rawBytesLen; z++) wprintf(L" %02X", pRawBytes[z]);
        wprintf(L"\n  paCustomizedFont_CharSet=%p\n", (void*)pParams->paCustomizedFont_CharSet);
    }
    #endif

    #if !defined(MYDEBUG_PRINT_ALL) && !defined(MYDEBUG_PRINT_ON_SHOW_STRING_OPERATOR) && !defined(MYDEBUG_PRINT_SINGLE_CHAR_COORD)
    UNUSED(szOpName);
    #endif

    #if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_SHOW_STRING_OPERATOR)
    wprintf(L"\nOPERATOR %s (useUtf16Direct = %d):\n", szOpName, useUtf16Direct);
    wprintf(L"\tSTRING pszString = (%ls)\n", pszString);
    wprintf(L"\tSTRING pszEncodingString = (%ls)\n", pszEncodingString);
    if (pRawBytes && rawBytesLen > 0) {
        wprintf(L"\tRAW BYTES (%lu): ", (unsigned long)rawBytesLen);
        for (size_t z = 0; z < rawBytesLen; z++) wprintf(L"%02X ", pRawBytes[z]);
        wprintf(L"\n");
    }
    wprintf(L"\tTextState      -> Tc = %f; Tw = %f; Th = %f; Tl = %f; Tfs = %f; Trise = %f\n",
            pParams->dsTextState.Tc,
            pParams->dsTextState.Tw,
            pParams->dsTextState.Th,
            pParams->dsTextState.Tl,
            pParams->dsTextState.Tfs,
            pParams->dsTextState.Trise);
    if ( NULL != pParams->pCurrFontGlyphsWidths )
    {
        wprintf(L"\tGlyphsWidths -> FirstChar = %d; LastChar = %d; WidthsArraySize = %d; MissingWidth = %f; DW = %f; dFontSpaceWidth = %f; pParams->dCurrFontSpaceWidth = %f; WritingMode = %d\n",
                pParams->pCurrFontGlyphsWidths->FirstChar,
                pParams->pCurrFontGlyphsWidths->LastChar,
                pParams->pCurrFontGlyphsWidths->WidthsArraySize,
                pParams->pCurrFontGlyphsWidths->MissingWidth,
                pParams->pCurrFontGlyphsWidths->DW,
                pParams->pCurrFontGlyphsWidths->dFontSpaceWidth,
                pParams->dCurrFontSpaceWidth,
                pParams->pCurrFontGlyphsWidths->WritingMode);
    }
    else
    {
        wprintf(L"\tGlyphsWidths -> NULL\n");
    }
    wprintf(L"\tCTM            -> a = %f; b = %f; c = %f; d = %f; e = %f; f = %f;\n",
            pParams->dCTM_Stack[pParams->nCTM_StackTop].a,
            pParams->dCTM_Stack[pParams->nCTM_StackTop].b,
            pParams->dCTM_Stack[pParams->nCTM_StackTop].c,
            pParams->dCTM_Stack[pParams->nCTM_StackTop].d,
            pParams->dCTM_Stack[pParams->nCTM_StackTop].e,
            pParams->dCTM_Stack[pParams->nCTM_StackTop].f);
    wprintf(L"\tTextMatrix     -> a = %f; b = %f; c = %f; d = %f; e = %f; f = %f;\n",
            pParams->dsTextMatrix.a,
            pParams->dsTextMatrix.b,
            pParams->dsTextMatrix.c,
            pParams->dsTextMatrix.d,
            pParams->dsTextMatrix.e,
            pParams->dsTextMatrix.f);
    wprintf(L"\tLineMatrix     -> a = %f; b = %f; c = %f; d = %f; e = %f; f = %f;\n",
            pParams->dsLineMatrix.a,
            pParams->dsLineMatrix.b,
            pParams->dsLineMatrix.c,
            pParams->dsLineMatrix.d,
            pParams->dsLineMatrix.e,
            pParams->dsLineMatrix.f);
    #endif

    // Text displayed without any font selected (missing Tf, malformed PDF): nothing to be done.
    if ( NULL == pParams->pCurrFontGlyphsWidths )
        return 1;

    pParams->dCurrFontSpaceWidthScaled = 0.0;

    avgWidth       = pParams->pCurrFontGlyphsWidths->AvgWidth;
    maxWidth       = pParams->pCurrFontGlyphsWidths->MaxWidth;
    fontSpaceWidth = pParams->pCurrFontGlyphsWidths->dFontSpaceWidth;
    fontLmWidth    = pParams->pCurrFontGlyphsWidths->dFontLmWidth;
    fontUmWidth    = pParams->pCurrFontGlyphsWidths->dFontUmWidth;

	if (fontSpaceWidth <= 0.0)
        fontSpaceWidth = (avgWidth > 0.0) ? (avgWidth * 0.5) : 0.25;
    else if (fontSpaceWidth < 0.1)
        fontSpaceWidth = 0.1;
        
    for (i = 0; i < lenString; i++)
    {
        int bInsertCurrentGlyph = 1;
        int bActualTextCharUsed = 0;
        int bUnmappedCID = 0;
        wchar_t unmappedMapValue = 0;
        wchar_t unmappedFallbackValue = 0;

        // NOTE: c and cEncoding are set below, in the branch
        // useUtf16Direct (from raw bytes) or into the branch else (from
        // pszString/pszEncodingString). We do not read them here to avoid
        // accesses out-of-bounds when pszString is empty.

        // ---------- TJ Management: advance from previous element ------------
        if (pParams->Tj != 0.0)
        {
            dblCurrCharWidth = -1.0;
            dblCurrCharWidth = getCurrCharWidth(pParams, pParams->cLastChar, pParams->cLastCharEncoding);

            if (WRITING_MODE_HORIZONTAL == pParams->pCurrFontGlyphsWidths->WritingMode)
            {
                Ty = 0.0;
                if (L' ' != pParams->cLastChar)
                    Tx = ((dblCurrCharWidth - pParams->Tj) * pParams->dsTextState.Tfs + pParams->dsTextState.Tc) * pParams->dsTextState.Th;
                else
                    Tx = ((dblCurrCharWidth - pParams->Tj) * pParams->dsTextState.Tfs + pParams->dsTextState.Tc + pParams->dsTextState.Tw) * pParams->dsTextState.Th;
            }
            else
            {
                Tx = 0.0;
                if (L' ' != pParams->cLastChar)
                    Ty = (dblCurrCharWidth - pParams->Tj) * pParams->dsTextState.Tfs + pParams->dsTextState.Tc;
                else
                    Ty = (dblCurrCharWidth - pParams->Tj) * pParams->dsTextState.Tfs + pParams->dsTextState.Tc + pParams->dsTextState.Tw;
            }

            tempTextMatrixA.a = 1;
            tempTextMatrixA.b = 0;
            tempTextMatrixA.c = 0;
            tempTextMatrixA.d = 1;
            if (WRITING_MODE_HORIZONTAL == pParams->pCurrFontGlyphsWidths->WritingMode)
            {
                tempTextMatrixA.e = Tx - pParams->dLastCharWidth;
                tempTextMatrixA.f = Ty;
            }
            else
            {
                tempTextMatrixA.e = Tx;
                tempTextMatrixA.f = Ty - pParams->dLastCharWidth;
            }

            tempTextMatrixB.a = pParams->dsTextMatrix.a;
            tempTextMatrixB.b = pParams->dsTextMatrix.b;
            tempTextMatrixB.c = pParams->dsTextMatrix.c;
            tempTextMatrixB.d = pParams->dsTextMatrix.d;
            tempTextMatrixB.e = pParams->dsTextMatrix.e;
            tempTextMatrixB.f = pParams->dsTextMatrix.f;

            MultiplyTransMatrix(&tempTextMatrixA, &tempTextMatrixB, &(pParams->dsTextMatrix));
        }

        // ------------ Calculation of the RenderingMatrix --------------
        tempTextMatrixA.a = pParams->dsTextState.Tfs * pParams->dsTextState.Th;
        tempTextMatrixA.b = 0;
        tempTextMatrixA.c = 0;
        tempTextMatrixA.d = pParams->dsTextState.Tfs;
        tempTextMatrixA.e = 0;
        tempTextMatrixA.f = pParams->dsTextState.Trise;

        MultiplyTransMatrix(&tempTextMatrixA, &(pParams->dsTextMatrix), &UserSpaceMatrix);

        MultiplyTransMatrix(&tempTextMatrixA, &(pParams->dsTextMatrix), &tempTextMatrixB);
        MultiplyTransMatrix(&tempTextMatrixB, &(pParams->dCTM_Stack[pParams->nCTM_StackTop]), &(pParams->dsRenderingMatrix));

        #if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_SHOW_STRING_OPERATOR)
        wprintf(L"\n\tRenderingMatrix -> a = %f; b = %f; c = %f; d = %f; e = %f; f = %f;\n",
                pParams->dsRenderingMatrix.a,
                pParams->dsRenderingMatrix.b,
                pParams->dsRenderingMatrix.c,
                pParams->dsRenderingMatrix.d,
                pParams->dsRenderingMatrix.e,
                pParams->dsRenderingMatrix.f);
        #endif

        xCoordCurrent = pParams->dsRenderingMatrix.e;
        yCoordCurrent = pParams->dsRenderingMatrix.f;

        // ---------- Character conversion --------------
        wchar_t finalChar = 0;

		if (useIdentityHCID)
		{
			unsigned int cid;

			if (rawIdx + 1 < rawBytesLen)
			{
				// Identity-H: reconstruction of the CID big-endian.
				cid = ((unsigned int)pRawBytes[rawIdx] << 8) | (unsigned int)pRawBytes[rawIdx + 1];

				rawIdx += 2;

				c         = (wchar_t)cid;
				cEncoding = (wchar_t)cid;

				if (pParams->nToUnicodeStreamObjRef > 0 && pParams->paCustomizedFont_CharSet != NULL && cid < 0x10000) { wchar_t uc = pParams->paCustomizedFont_CharSet[cid]; if ((uc == (wchar_t)cid && CIDCollectionHasUnicodeMap(pParams)) || uc == 0xFFFD) { wchar_t conv = ConvertCIDToUnicode(pParams, (int)cid); finalChar = (conv != 0xFFFD && conv != 0xFFFF && conv != 0xFFFE && conv != (wchar_t)cid) ? conv : (wchar_t)0xFFFD; } else if (uc == 0xFFFF || uc == 0xFFFE) finalChar = L' '; else finalChar = uc; } else finalChar = ConvertCIDToUnicode(pParams, (int)cid);

				dblCurrCharWidth = -1.0;
				dblCurrCharWidth = getCurrCharWidth(pParams, c, cEncoding);

				if (pParams->nToUnicodeStreamObjRef <= 0 && (dblCurrCharWidth < 0.0 || c == L' '))
					dblCurrCharWidth = avgWidth;
			}
			else
			{
				// Incomplete Identity-H code: one byte.
				// We can't rebuild the CID.
				rawIdx = rawBytesLen;

				c = (wchar_t)0xFFFD;
				cEncoding = (wchar_t)0xFFFD;
				finalChar = (wchar_t)0xFFFD;

				dblCurrCharWidth = avgWidth;
			}
		}
        else if (useUtf16Direct)
        {
            // Decode from raw bytes. We do not touch pszString/pszEncodingString
            // (which in this case may be empty).
            size_t consumed = 0;
            unsigned int cp = DecodeUTF16BE(pRawBytes + rawIdx, rawBytesLen - rawIdx, &consumed);

            if (consumed == 0)
            {
                cp = 0xFFFD;
                consumed = (rawBytesLen - rawIdx >= 2) ? 2 : 1;
            }
            rawIdx += consumed;

            c        = (wchar_t)cp;
            cEncoding = (wchar_t)cp;
            finalChar = KangxiToIdeograph((wchar_t)cp);

            dblCurrCharWidth = -1.0;
            dblCurrCharWidth = getCurrCharWidth(pParams, c, cEncoding);
            if (dblCurrCharWidth < 0.0 || c == L' ')
                dblCurrCharWidth = avgWidth;
        }
        else
        {
            c         = pszString[i];
            cEncoding = pszEncodingString[i];

            if (pParams->nCurrentFontSubtype == FONT_SUBTYPE_Type0 && pParams->nToUnicodeStreamObjRef <= 0)
            {

				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SINGLE_CHAR_ENCODING)
				fprintf(stderr, "\n[CID-FALLBACK] c=0x%08X cEncoding=0x%08X Ordering='%s'", (unsigned int)c, (unsigned int)cEncoding, pParams->szCIDOrdering);
				#endif

                finalChar = ConvertCIDToUnicode(pParams, (int)c);

                #if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SINGLE_CHAR_ENCODING)
				fprintf(stderr, " Unicode=U+%04X\n", (unsigned int)finalChar);
				#endif
            }
            else
            {
                finalChar = c;
            }

            // CID management not mapped (identity) and noncharacter
            if ( pParams->nCurrentFontSubtype == FONT_SUBTYPE_Type0 && pParams->nToUnicodeStreamObjRef > 0 && pParams->paCustomizedFont_CharSet != NULL )
            {
                int cid = (int)cEncoding;

                if ( cid >= 0 && cid < 0x10000 )
                {
                    wchar_t uc = pParams->paCustomizedFont_CharSet[cid];

                    if ( uc == (wchar_t)cid && CIDCollectionHasUnicodeMap(pParams) )
                    {
                        // identity = not mapped by CMap
                        wchar_t conv = ConvertCIDToUnicode(pParams, cid);
                        if ( conv != 0xFFFD && conv != 0xFFFF && conv != 0xFFFE && conv != (wchar_t)cid)
                        {
                            finalChar = conv;
                        }
                        else
                        {
                            finalChar = (wchar_t)0xFFFD;
                            bUnmappedCID = 1;
                            unmappedMapValue = uc;
                            unmappedFallbackValue = conv;
                        }
                    }
                    else if ( uc == 0xFFFD )
                    {
                        wchar_t conv = ConvertCIDToUnicode(pParams, cid);
                        if ( conv != 0xFFFD && conv != 0xFFFF && conv != 0xFFFE && conv != (wchar_t)cid)
                        {
                            finalChar = conv;
                        }
                        else
                        {
                            finalChar = (wchar_t)0xFFFD;
                            bUnmappedCID = 1;
                            unmappedMapValue = uc;
                            unmappedFallbackValue = conv;
                        }
                    }
                    else if ( uc == 0xFFFF || uc == 0xFFFE )
                    {
                        finalChar = L' ';
                    }
                    else
                    {
                        finalChar = uc;
                    }
                }
            }

            dblCurrCharWidth = -1.0;
            dblCurrCharWidth = getCurrCharWidth(pParams, c, cEncoding);
        }

        // If ActualText is active, the original glyph provides geometry,
        // while the inserted character comes from the replacement string.
        if (pParams->bActualTextActive)
        {
            bInsertCurrentGlyph = 0;

            if (pParams->pActualTextUnicode != NULL &&
                pParams->nActualTextUnicodePos < pParams->nActualTextUnicodeLen)
            {
                finalChar = pParams->pActualTextUnicode[pParams->nActualTextUnicodePos++];
                bActualTextCharUsed = 1;
                bInsertCurrentGlyph = 1;
            }
        }

        if (!bActualTextCharUsed)
            finalChar = KangxiToIdeograph(finalChar);

        #if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SINGLE_CHAR_ENCODING)
        if (bUnmappedCID && !pParams->bActualTextActive)
        {
            wprintf(
                L"\n[UNMAPPED-CID] op=%hs index=%zu "
                L"fontObj=%u cidFontObj=%u ToUnicodeObj=%d "
                L"BaseFont='%hs' CIDOrdering='%hs' "
                L"CID=0x%04X (%u) ToUnicodeValue=U+%04X "
                L"fallbackValue=U+%04X x=%.3f y=%.3f "
                L"replacement=U+FFFD\n",
                szOpName,
                i,
                (unsigned)pParams->nCurrentParsingFontObjNum,
                (unsigned)pParams->nCurrentParsingCIDFontObjNum,
                pParams->nToUnicodeStreamObjRef,
                pParams->szBaseFont,
                pParams->szCIDOrdering,
                (unsigned)(uint16_t)cEncoding,
                (unsigned)(uint16_t)cEncoding,
                (unsigned)unmappedMapValue,
                (unsigned)unmappedFallbackValue,
                xCoordCurrent,
                yCoordCurrent);
        }
        #endif

        #if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SINGLE_CHAR_ENCODING)
        wprintf(L"i = %d, c = '%lc', Value = %d; cEncoding = '%lc', Value = %d; finalChar = '%lc'; dblCurrCharWidth = %f\n",
                i, c, c, cEncoding, cEncoding, finalChar, dblCurrCharWidth);
        #endif

        #if !(defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SINGLE_CHAR_ENCODING))
        (void)bUnmappedCID;
        (void)unmappedMapValue;
        (void)unmappedFallbackValue;
        #endif

        // ------------ Horizontal/vertical advance ------------
        if (WRITING_MODE_HORIZONTAL == pParams->pCurrFontGlyphsWidths->WritingMode)
        {
            Ty = 0.0;
            if (c != L' ')
                Tx = (dblCurrCharWidth * pParams->dsTextState.Tfs + pParams->dsTextState.Tc) * pParams->dsTextState.Th;
            else
                Tx = (dblCurrCharWidth * pParams->dsTextState.Tfs + pParams->dsTextState.Tc + pParams->dsTextState.Tw) * pParams->dsTextState.Th;
        }
        else
        {
            Tx = 0.0;
            if (c != L' ')
                Ty = dblCurrCharWidth * pParams->dsTextState.Tfs + pParams->dsTextState.Tc;
            else
                Ty = dblCurrCharWidth * pParams->dsTextState.Tfs + pParams->dsTextState.Tc + pParams->dsTextState.Tw;
        }

        if (pParams->dCurrFontSpaceWidth < 0.0)
            pParams->dCurrFontSpaceWidth = 0.0;

        if (pParams->dsTextState.Tfs != 1.0)
        {
            avgWidthScaled       = (avgWidth       * pParams->dsTextState.Tfs + pParams->dsTextState.Tc + pParams->dsTextState.Tw) * pParams->dsTextState.Th;
            maxWidthScaled       = (maxWidth       * pParams->dsTextState.Tfs + pParams->dsTextState.Tc + pParams->dsTextState.Tw) * pParams->dsTextState.Th;
            fontSpaceWidthScaled = (fontSpaceWidth * pParams->dsTextState.Tfs + pParams->dsTextState.Tc + pParams->dsTextState.Tw) * pParams->dsTextState.Th;
            fontLmWidthScaled    = (fontLmWidth    * pParams->dsTextState.Tfs + pParams->dsTextState.Tc + pParams->dsTextState.Tw) * pParams->dsTextState.Th;
            fontUmWidthScaled    = (fontUmWidth    * pParams->dsTextState.Tfs + pParams->dsTextState.Tc + pParams->dsTextState.Tw) * pParams->dsTextState.Th;

            xCoordNext = pParams->dsRenderingMatrix.e + Tx;
            yCoordNext = pParams->dsRenderingMatrix.f + Ty;
        }
        else
        {
            avgWidthScaled       = avgWidth       * pParams->dsRenderingMatrix.a;
            maxWidthScaled       = maxWidth       * pParams->dsRenderingMatrix.a;
            fontSpaceWidthScaled = fontSpaceWidth * pParams->dsRenderingMatrix.a;
            fontLmWidthScaled    = fontLmWidth    * pParams->dsRenderingMatrix.a;
            fontUmWidthScaled    = fontUmWidth    * pParams->dsRenderingMatrix.a;

            xCoordNext = pParams->dsRenderingMatrix.e + (Tx * pParams->dsRenderingMatrix.a);
            yCoordNext = pParams->dsRenderingMatrix.f + (Ty * pParams->dsRenderingMatrix.a);
        }

        #if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SINGLE_CHAR_COORD)
        wprintf(L"\t%s: %lc -> TextX = %f; TextY = %f; <> Tx = %f; CurrCharWidth = %f; MissingWidth = %f\n",
                szOpName,
                finalChar,
                pParams->dsTextMatrix.e,
                pParams->dsTextMatrix.f,
                Tx,
                dblCurrCharWidth,
                pParams->pCurrFontGlyphsWidths->MissingWidth);
        wprintf(L"\txCoordNext = %f; FontSpaceWidth = %f; FontSize = %f; FontSpaceWidth * FontSize = %f\n",
                xCoordNext,
                pParams->dCurrFontSpaceWidth,
                pParams->dsTextState.Tfs,
                pParams->dCurrFontSpaceWidth * pParams->dsTextState.Tfs);
        #endif

        pParams->xCoordPrev = pParams->dsRenderingMatrix.e;

        // ---------- Advancement of TextMatrix ----------------
        tempTextMatrixA.a = 1;
        tempTextMatrixA.b = 0;
        tempTextMatrixA.c = 0;
        tempTextMatrixA.d = 1;
        tempTextMatrixA.e = Tx;
        tempTextMatrixA.f = Ty;

        tempTextMatrixB.a = pParams->dsTextMatrix.a;
        tempTextMatrixB.b = pParams->dsTextMatrix.b;
        tempTextMatrixB.c = pParams->dsTextMatrix.c;
        tempTextMatrixB.d = pParams->dsTextMatrix.d;
        tempTextMatrixB.e = pParams->dsTextMatrix.e;
        tempTextMatrixB.f = pParams->dsTextMatrix.f;

        MultiplyTransMatrix(&tempTextMatrixA, &tempTextMatrixB, &(pParams->dsTextMatrix));

        #if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SINGLE_CHAR_COORD2)
        wprintf(L"c = '%lc', XCoord = %f; YCoord = %f; CharWidth = %f; Tx = %f, xCoordNext = %f; FontSpaceWidthScaled = %f\n",
                finalChar, xCoordCurrent, yCoordCurrent, dblCurrCharWidth, Tx, xCoordNext, pParams->dCurrFontSpaceWidthScaled);
        #endif

        #if defined(MYDEBUG_PRINT_ALL) || defined(DMYDEBUG_PRINT_ON_SHOW_STRING_OPERATOR)
        if (pParams->nCurrentPageNum == 2 && pszString != NULL && (wcschr(pszString, L'Ｎ') || wcschr(pszString, L'N') || wcschr(pszString, L'7')))
        {
            if (pParams->nCurrentPageNum == 2 && (c == L'Ｎ' || c == L'N' || c == L'7' || cEncoding == 0x4E))
            {
                wprintf(L"  [CHAR %zu] c=U+%04X cEncoding=U+%04X finalChar=U+%04X bInsert=%d actualTextActive=%d x=%.3f y=%.3f\n",
                        i, (unsigned)c, (unsigned)cEncoding, (unsigned)finalChar,
                        bInsertCurrentGlyph, pParams->bActualTextActive,
                        xCoordCurrent, yCoordCurrent);
            }
        }
        #endif

        // ---------- Insertion into the tree ------------
        if (bInsertCurrentGlyph)
        {
            pParams->myRedBlackTreeKey.row = yCoordCurrent;
            pParams->myRedBlackTreeKey.col = xCoordCurrent;
            pParams->myRedBlackTreeKey.ord++;
            pParams->myRedBlackTreeData.c                        = finalChar;
            pParams->myRedBlackTreeData.bFromActualText            = bActualTextCharUsed ? 1 : 0;
            pParams->myRedBlackTreeData.currFontSpaceWidth       = fontSpaceWidth;
            pParams->myRedBlackTreeData.currFontSpaceWidthScaled = fontSpaceWidthScaled;
            pParams->myRedBlackTreeData.width                    = dblCurrCharWidth;
            pParams->myRedBlackTreeData.widthScaled              = Tx;
            pParams->myRedBlackTreeData.xCoordNext               = xCoordNext;
            pParams->myRedBlackTreeData.yCoordNext               = yCoordNext;
            pParams->myRedBlackTreeData.nCurrentFontSubtype      = pParams->nCurrentFontSubtype;
            pParams->myRedBlackTreeData.nCurrentCIDFontSubtype   = pParams->nCurrentCIDFontSubtype;
            pParams->myRedBlackTreeData.avgWidth                 = avgWidth;
            pParams->myRedBlackTreeData.avgWidthScaled           = avgWidthScaled;
            pParams->myRedBlackTreeData.maxWidth                 = maxWidth;
            pParams->myRedBlackTreeData.maxWidthScaled           = maxWidthScaled;
            pParams->myRedBlackTreeData.currFontLmWidth          = fontLmWidth;
            pParams->myRedBlackTreeData.currFontLmWidthScaled    = fontLmWidthScaled;
            pParams->myRedBlackTreeData.currFontUmWidth          = fontUmWidth;
            pParams->myRedBlackTreeData.currFontUmWidthScaled    = fontUmWidthScaled;
            pParams->myRedBlackTreeData.currFontObjRef           = pParams->nCurrentParsingFontObjNum;
            pParams->myRedBlackTreeData.Tc                       = pParams->dsTextState.Tc;
            pParams->myRedBlackTreeData.Tw                       = pParams->dsTextState.Tw;
            pParams->myRedBlackTreeData.Th                       = pParams->dsTextState.Th;
            pParams->myRedBlackTreeData.Tl                       = pParams->dsTextState.Tl;
            pParams->myRedBlackTreeData.Tfs                      = pParams->dsTextState.Tfs;
            pParams->myRedBlackTreeData.Trise                    = pParams->dsTextState.Trise;

            pParams->pLastNode = vlrbtInsertNode(&(pParams->myRedBlackTree),
                                                 &(pParams->myRedBlackTreeKey),
                                                 sizeof(pParams->myRedBlackTreeKey),
                                                 &(pParams->myRedBlackTreeData),
                                                 sizeof(pParams->myRedBlackTreeData));

            if (bActualTextCharUsed)
            {
                pParams->bActualTextHasLastPosition = 1;
                pParams->actualTextLastKey = pParams->myRedBlackTreeKey;
                pParams->actualTextLastData = pParams->myRedBlackTreeData;
            }
			else if (pParams->sequences != NULL)
            {
                wchar_t seqCid = cEncoding;
                int cidIdx = (int)seqCid;
                if (cidIdx >= 0 && cidIdx < 0x10000 && pParams->sequences[cidIdx] != NULL)
                {
                    wchar_t *seq = pParams->sequences[cidIdx];
                    // seq[0] coincides with finalChar: we insert the next
                    for (size_t sk = 1; seq[sk] != 0; sk++)
                    {
                        pParams->myRedBlackTreeKey.ord++;
                        pParams->myRedBlackTreeKey.col = xCoordCurrent + (sk * 0.05);
                        pParams->myRedBlackTreeData.c = seq[sk];
                        pParams->myRedBlackTreeData.bFromActualText = 0;
                        pParams->pLastNode = vlrbtInsertNode(&(pParams->myRedBlackTree),
                                                             &(pParams->myRedBlackTreeKey),
                                                             sizeof(pParams->myRedBlackTreeKey),
                                                             &(pParams->myRedBlackTreeData),
                                                             sizeof(pParams->myRedBlackTreeData));
                    }
                }
            }
        }

        // The advance always remains that of the original glifi, even when
        // their character is not inserted because it is replaced by ActualText.
        pParams->xCoordNextPrev = xCoordNext;
        pParams->yCoordNextPrev = yCoordNext;

        lastC         = c;
        lastCEncoding = cEncoding;

        pParams->Tj = 0.0;
    }

    // Save last character: We use the values drawn in the loop,
    // not pszString[lenString-1] (which would be out-of-bounds in modalities)
    // useUtf16Direct with pszString blank).
    pParams->cLastChar         = lastC;
    pParams->cLastCharEncoding = lastCEncoding;

    pParams->dLastCharWidth    = Tx;
    pParams->dLastCharFontSize = pParams->dsTextState.Tfs;

    return 1;
}

int ManageDecodedContentText(Params *pParams, int nPageNumber)
{
	typedef struct tagActualTextMarkedContentFrame
	{
		wchar_t *pPreviousUnicode;
		size_t nPreviousUnicodeLen;
		size_t nPreviousUnicodePos;
		int bPreviousActive;
		int bPreviousHasLastPosition;
		vlrbtKey_t previousLastKey;
		vlrbtData_t previousLastData;
		int bOverridesActualText;
	} ActualTextMarkedContentFrame;

	int retValue = 1;

	char szName[128];
	char szPrevFontResName[128];

	char keyImageObj[256];
	uint32_t keyImageObjLength;
	void *pData = NULL;
	int nFindImageObj;

	//unsigned long int nBlockSize = BLOCK_SIZE;
	//unsigned long int x = 0;

	TokenTypeEnum PrevType = T_UNKNOWN;

	unsigned char *pszString = NULL;
	size_t len;

	uint32_t bContentAlreadyProcessed;
	int nTemp;
	uint32_t nDataSize;
	int nRes;

	//int nCurrFontObjRef = 0;
	
	unsigned char *pSavedMyBlock = pParams->myBlock;
	unsigned long int nSavedMyBlockSize = pParams->nMyBlockSize;


	pParams->pLastRawStringBytes    = NULL;
	pParams->nLastRawStringBytesLen = 0;

	pParams->bReadingActualTextValue = 0;
	pParams->pActualTextUnicode = NULL;
	pParams->nActualTextUnicodeLen = 0;
	pParams->nActualTextUnicodePos = 0;
	pParams->bActualTextActive = 0;
	pParams->bActualTextHasLastPosition = 0;
	memset(&(pParams->actualTextLastKey), 0, sizeof(pParams->actualTextLastKey));
	memset(&(pParams->actualTextLastData), 0, sizeof(pParams->actualTextLastData));

	int bArrayState = 0;

	// Temporary state to recognize /ActualText in BDC direct dictionaries.
	int nContentDictDepth = 0;
	int bActualTextValuePending = 0;
	int bActualTextDictionaryHasValue = 0;
	int bActualTextDictionaryClosed = 0;
	unsigned char *pActualTextRawBytes = NULL;
	size_t nActualTextRawBytesLen = 0;
	ActualTextMarkedContentFrame markedContentStack[1024];
	int nMarkedContentStackTop = -1;

	double dNumbersStack[1024];
	int nNumsStackTop = -1;	

	TransMatrix tempTextMatrixA;

	TJStackItem TJStack[1024] = {0}; // Start the entire array at NULL/0 at the time of creation
	int nTJStackTop = -1;

	pParams->nCurrentPageNum = nPageNumber;
	
	pParams->nLastParsedFontObjNum = -1;

	pParams->cLastChar = L' ';
	pParams->cLastCharEncoding = 0;
	pParams->xCoordPrev = pParams->xCoordNextPrev = 0.0;
	pParams->yCoordNextPrev = 0.0;

	pParams->nCTM_StackTop = 0;
	pParams->dCTM_Stack[pParams->nCTM_StackTop].a = 1;
	pParams->dCTM_Stack[pParams->nCTM_StackTop].b = 0;
	pParams->dCTM_Stack[pParams->nCTM_StackTop].c = 0;
	pParams->dCTM_Stack[pParams->nCTM_StackTop].d = 1;
	pParams->dCTM_Stack[pParams->nCTM_StackTop].e = 0;
	pParams->dCTM_Stack[pParams->nCTM_StackTop].f = 0;

	pParams->dsTextMatrix.a = 1;
	pParams->dsTextMatrix.b = 0;
	pParams->dsTextMatrix.c = 0;
	pParams->dsTextMatrix.d = 1;
	pParams->dsTextMatrix.e = 0;
	pParams->dsTextMatrix.f = 0;

	pParams->dsLineMatrix.a = 1;
	pParams->dsLineMatrix.b = 0;
	pParams->dsLineMatrix.c = 0;
	pParams->dsLineMatrix.d = 1;
	pParams->dsLineMatrix.e = 0;
	pParams->dsLineMatrix.f = 0;

	pParams->dsTextState.Tc = 0;
	pParams->dsTextState.Tw = 0;
	pParams->dsTextState.Th = 1; // 100% = 100/100;
	pParams->dsTextState.Tl = 0;
	pParams->dsTextState.Tfs = 12;
	pParams->dsTextState.Trise = 0;

	pParams->bReadingStringsFromDecodedStream = 1;

	pszString = (unsigned char *)malloc(MAX_STRING_LENTGTH_IN_CONTENT_STREAM + sizeof(unsigned char));
	if ( NULL == pszString )
	{
		snprintf(pParams->szError, 8192, "ERROR ManageDecodedContent: unable to allocate memory for pszString.\n");
		myShowErrorMessage(pParams, pParams->szError, 1);
		retValue = 0;
		goto uscita;
	}

	for ( nTemp = 0; nTemp < 128; nTemp++ )
		szPrevFontResName[nTemp] = '\0';

	// ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------
	while ( pParams->nStreamsStackTop >= 0 )
	{
		qui_dopo_push:

		// PEEK STACK
		pParams->bStreamState = pParams->myStreamsStack[pParams->nStreamsStackTop].bStreamState;
		pParams->bStringIsDecoded = pParams->myStreamsStack[pParams->nStreamsStackTop].bStringIsDecoded;
		pParams->blockCurPos = pParams->myStreamsStack[pParams->nStreamsStackTop].blockCurPos;
		pParams->blockLen = pParams->myStreamsStack[pParams->nStreamsStackTop].DecodedStreamSize;
		pParams->myBlock = pParams->myStreamsStack[pParams->nStreamsStackTop].pszDecodedStream;


		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ManageContent_FN)
		wprintf(L"START STACK PEEK pParams->nStreamsStackTop = %d\n", pParams->nStreamsStackTop);
		wprintf(L"pParams->blockCurPos = %d, pParams->blockLen = %d\n", pParams->blockCurPos, pParams->blockLen);
		wprintf(L"END   STACK PEEK pParams->nStreamsStackTop = %d\n\n", pParams->nStreamsStackTop);
		#endif

		pParams->myToken.Type = T_UNKNOWN;

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ManageContent_FN)
		wprintf(L"Page %d -> MY BLOCK(len = %d, size = %lu)\n", nPageNumber, pParams->blockLen, nBlockSize);
		#endif

		szName[0] = '\0';

		PrevType = pParams->myToken.Type;

		GetNextToken(pParams);

		while ( T_VOID_STRING == pParams->myToken.Type )
		{
			GetNextToken(pParams);
			if ( T_EOF == pParams->myToken.Type )
			{
				retValue = 0;
				goto uscita;
			}
		}

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SPLITTING_WORDS) || defined(MYDEBUG_PRINT_DECODED_CONTENT_NUMSTACK)
		wprintf(L"\n\nManageDecodeContent -> START NUM STACK: nNumsStackTop = %d; nCTM_StackTop = %d\n\n", nNumsStackTop, pParams->nCTM_StackTop);
		#endif

		while ( T_EOF != pParams->myToken.Type )
		{
			// If /ActualText is followed by a non-stringa value, do not leave
			// activates the special mode of the scanner for the next tokens.
			if (bActualTextValuePending &&
			    pParams->myToken.Type != T_STRING_LITERAL &&
			    pParams->myToken.Type != T_STRING_HEXADECIMAL)
			{
				pParams->bReadingActualTextValue = 0;
				bActualTextValuePending = 0;
			}

			// The dictionary contains /ActualText only if it is followed directly by BDC.
			if (bActualTextDictionaryClosed &&
			    pParams->myToken.Type != T_CONTENT_OP_BDC)
			{
				free(pActualTextRawBytes);
				pActualTextRawBytes = NULL;
				nActualTextRawBytesLen = 0;
				bActualTextDictionaryClosed = 0;
				bActualTextDictionaryHasValue = 0;
			}

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SPLITTING_WORDS) || defined(MYDEBUG_PRINT_DECODED_CONTENT_TOKENS)
			PrintToken(&(pParams->myToken), '\0', '\0', 1);
			#endif

			switch ( pParams->myToken.Type )
			{
				case T_STRING_LITERAL:
				case T_STRING_HEXADECIMAL:
				{
					size_t i;

					pParams->bPdfHasText = 1;

					len = (size_t)pParams->myToken.vStringLen;   // real length, even with 0x00 in half
					memcpy(pszString, (unsigned char*)pParams->myToken.vString, len);
					pszString[len] = '\0';

					if (pParams->pLastRawStringBytes != NULL)
					{
						free(pParams->pLastRawStringBytes);
						pParams->pLastRawStringBytes = NULL;
					}

					pParams->pLastRawStringBytes = (unsigned char *)malloc(len + 1);
					if (pParams->pLastRawStringBytes == NULL)
					{
						snprintf(pParams->szError, 8192, "ManageDecodedContent: malloc failed for pLastRawStringBytes.\n");
						myShowErrorMessage(pParams, pParams->szError, 1);
						retValue = 0;
						goto uscita;
					}
					memcpy(pParams->pLastRawStringBytes, pszString, len);
					pParams->nLastRawStringBytesLen = len;

					// Copy now the bytes of /ActualText: pLastRawStringBytes will be'
					// replaced when the lexer meets the next string.
					if (bActualTextValuePending)
					{
						free(pActualTextRawBytes);
						pActualTextRawBytes = (unsigned char *)malloc(len > 0 ? len : 1);
						if (pActualTextRawBytes == NULL)
						{
							snprintf(pParams->szError, 8192, "ManageDecodedContent: malloc failed for ActualText raw bytes.\n");
							myShowErrorMessage(pParams, pParams->szError, 1);
							retValue = 0;
							goto uscita;
						}
						if (len > 0)
						{
							memcpy(pActualTextRawBytes, pParams->pLastRawStringBytes, len);
						}
						nActualTextRawBytesLen = len;
						bActualTextValuePending = 0;
						bActualTextDictionaryHasValue = 1;
					}

					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ManageContent_PrintStrings) || defined(MYDEBUG_PRINT_SINGLE_CHAR_COORD) && !defined(MYDEBUG_PRINT_ON_SHOW_STRING_OPERATOR)
					wprintf(L"\nSTRING 1: pParams->pUtf8String = <%ls>\n", pParams->pUtf8String);
					#endif

					pParams->lenUtf8String = wcsnlen(pParams->pUtf8String, MAX_STRING_LENTGTH_IN_CONTENT_STREAM);

					if ( bArrayState )
					{
						nTJStackTop++;
						if ( nTJStackTop >= 1024 )
						{
							snprintf(pParams->szError, 8192, "ERROR ManageDecodedContent: TJStack full.\n\n");
							myShowErrorMessage(pParams, pParams->szError, 1);
							#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SPLITTING_WORDS) || defined(MYDEBUG_PRINT_DECODED_CONTENT_TOKENS)
							wprintf(L"ERROR ManageDecodedContent: TJStack full.\n\n");
							#endif
							retValue = 0;
							goto uscita;
						}
						TJStack[nTJStackTop].Type = TJSTACK_ITEMTYPE_STRING;
						TJStack[nTJStackTop].pUtf8String = NULL;

						TJStack[nTJStackTop].pEncodingString = (wchar_t*)malloc(sizeof(wchar_t) * pParams->lenUtf8String + sizeof(wchar_t));
						if ( NULL == TJStack[nTJStackTop].pEncodingString )
						{
							snprintf(pParams->szError, 8192, "ERROR ManageDecodedContent: malloc failed for TJStack[%d].pUtf8String.\n\n", nTJStackTop);
							myShowErrorMessage(pParams, pParams->szError, 1);
							retValue = 0;
							goto uscita;
						}

						TJStack[nTJStackTop].pUtf8String = (wchar_t*)malloc(sizeof(wchar_t) * pParams->lenUtf8String + sizeof(wchar_t));
						if ( NULL == TJStack[nTJStackTop].pUtf8String )
						{
							snprintf(pParams->szError, 8192, "ERROR ManageDecodedContent: malloc failed for TJStack[%d].pUtf8String.\n\n", nTJStackTop);
							myShowErrorMessage(pParams, pParams->szError, 1);
							retValue = 0;
							goto uscita;
						}

						for ( i = 0; i < pParams->lenUtf8String; i++ )
						{
							TJStack[nTJStackTop].pEncodingString[i] = pParams->pEncodingString[i];
							TJStack[nTJStackTop].pUtf8String[i] = pParams->pUtf8String[i];
						}

						TJStack[nTJStackTop].pEncodingString[i] = L'\0';
						TJStack[nTJStackTop].pUtf8String[i] = L'\0';
						TJStack[nTJStackTop].lenUtf8String = pParams->lenUtf8String;

						// > > > copy of crude bytes in TJStack (real length, not strnlen) < < < < < < < > > > > > > > > > > > > > > > > > > > > > > > > > ) copy of crude bytes
						TJStack[nTJStackTop].pRawBytes = (unsigned char *)malloc(len);
						if (TJStack[nTJStackTop].pRawBytes == NULL)
						{
							snprintf(pParams->szError, 8192, "ERROR ManageDecodedContent: malloc failed for TJStack[%d].pRawBytes.\n", nTJStackTop);
							myShowErrorMessage(pParams, pParams->szError, 1);
							retValue = 0;
							goto uscita;
						}
						memcpy(TJStack[nTJStackTop].pRawBytes, pszString, len);
						TJStack[nTJStackTop].rawBytesLen = len;

						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_SHOW_STRING_OPERATOR)
						wprintf(L"\nENQUEUE(%d) STRING -> (%ls) len = %lu\n", nTJStackTop, TJStack[nTJStackTop].pUtf8String, TJStack[nTJStackTop].lenUtf8String);
						#endif
					}
					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_SHOW_STRING_OPERATOR)
					else
					{
						wprintf(L"\nSTRING <%ls>\n", pParams->pUtf8String);
					}
					#endif
				}
				break;
				case T_INT_LITERAL:
				{
					double dblLastNumber = (double)pParams->myToken.vInt;

					if ( !bArrayState )
					{
						nNumsStackTop++;
						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SPLITTING_WORDS) || defined(MYDEBUG_PRINT_DECODED_CONTENT_NUMSTACK)
						wprintf(L"ManageDecodeContent -> NUM STACK: nNumsStackTop = %d; nCTM_StackTop = %d\n\n", nNumsStackTop, pParams->nCTM_StackTop);
						#endif
						if ( nNumsStackTop >= 1024 )
						{
							snprintf(pParams->szError, 8192, "ERROR ManageDecodedContent: dNumbersStack full.\n\n");
							myShowErrorMessage(pParams, pParams->szError, 1);
							#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SPLITTING_WORDS) || defined(MYDEBUG_PRINT_DECODED_CONTENT_TOKENS)
							wprintf(L"ERROR ManageDecodedContent: dNumbersStack full.\n\n");
							#endif
							retValue = 0;
							goto uscita;
						}
						dNumbersStack[nNumsStackTop] = dblLastNumber;
					}
					else
					{
						nTJStackTop++;
						if ( nTJStackTop >= 1024 )
						{
							snprintf(pParams->szError, 8192, "ERROR ManageDecodedContent: TJStack full.\n\n");
							myShowErrorMessage(pParams, pParams->szError, 1);
							#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SPLITTING_WORDS) || defined(MYDEBUG_PRINT_DECODED_CONTENT_TOKENS)
							wprintf(L"ERROR ManageDecodedContent: TJStack full.\n\n");
							#endif
							retValue = 0;
							goto uscita;
						}
						TJStack[nTJStackTop].Type = TJSTACK_ITEMTYPE_NUMBER;
						TJStack[nTJStackTop].dNum = dblLastNumber;
						TJStack[nTJStackTop].pUtf8String = NULL;

						TJStack[nTJStackTop].pRawBytes   = NULL;
						TJStack[nTJStackTop].rawBytesLen = 0;

						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_SHOW_STRING_OPERATOR)
						wprintf(L"\nENQUEUE(%d) NUMBER -> %f\n", nTJStackTop, TJStack[nTJStackTop].dNum);
						#endif
					}
				}
				break;
				case T_REAL_LITERAL:
				{
					double dblLastNumber = pParams->myToken.vDouble;

					if ( !bArrayState )
					{
						nNumsStackTop++;
						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SPLITTING_WORDS) || defined(MYDEBUG_PRINT_DECODED_CONTENT_NUMSTACK)
						wprintf(L"ManageDecodeContent -> NUM STACK: nNumsStackTop = %d; nCTM_StackTop = %d\n\n", nNumsStackTop, pParams->nCTM_StackTop);
						#endif
						if ( nNumsStackTop >= 1024 )
						{
							snprintf(pParams->szError, 8192, "ERROR ManageDecodedContent: dNumbersStack full.\n\n");
							myShowErrorMessage(pParams, pParams->szError, 1);
							#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SPLITTING_WORDS) || defined(MYDEBUG_PRINT_DECODED_CONTENT_TOKENS)
							wprintf(L"ERROR ManageDecodedContent: dNumbersStack full.\n\n");
							#endif
							retValue = 0;
							goto uscita;
						}
						dNumbersStack[nNumsStackTop] = dblLastNumber;
					}
					else
					{
						nTJStackTop++;
						if ( nTJStackTop >= 1024 )
						{
							snprintf(pParams->szError, 8192, "ERROR ManageDecodedContent: TJStack full.\n\n");
							myShowErrorMessage(pParams, pParams->szError, 1);
							#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SPLITTING_WORDS) || defined(MYDEBUG_PRINT_DECODED_CONTENT_TOKENS)
							wprintf(L"ERROR ManageDecodedContent: TJStack full.\n\n");
							#endif
							retValue = 0;
							goto uscita;
						}
						TJStack[nTJStackTop].Type = TJSTACK_ITEMTYPE_NUMBER;
						TJStack[nTJStackTop].dNum = dblLastNumber;
						TJStack[nTJStackTop].pUtf8String = NULL;

						TJStack[nTJStackTop].pRawBytes   = NULL;
						TJStack[nTJStackTop].rawBytesLen = 0;

						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_SHOW_STRING_OPERATOR)
						wprintf(L"\nENQUEUE(%d) NUMBER -> %f\n", nTJStackTop, TJStack[nTJStackTop].dNum);
						#endif
					}
				}
				break;
				case T_DICT_BEGIN:
				{
					if (nContentDictDepth == 0)
					{
						free(pActualTextRawBytes);
						pActualTextRawBytes = NULL;
						nActualTextRawBytesLen = 0;
						bActualTextValuePending = 0;
						bActualTextDictionaryHasValue = 0;
						bActualTextDictionaryClosed = 0;
					}
					nContentDictDepth++;
				}
				break;
				case T_DICT_END:
				{
					if (nContentDictDepth > 0)
					{
						nContentDictDepth--;
						if (nContentDictDepth == 0)
							bActualTextDictionaryClosed = bActualTextDictionaryHasValue;
					}
				}
				break;
				case T_NAME:
				{
					strncpy(szName, pParams->myToken.vString, 127);
					if (nContentDictDepth == 1 &&
					    strcmp(pParams->myToken.vString, "ActualText") == 0)
					{
						pParams->bReadingActualTextValue = 1;
						bActualTextValuePending = 1;
					}
				}
				break;
				case T_CONTENT_OP_BMC:
				case T_CONTENT_OP_BDC:
				{
					if (nMarkedContentStackTop + 1 >= 1024)
					{
						snprintf(pParams->szError, 8192, "ManageDecodedContent: stack BMC/BDC pieno.\n");
						myShowErrorMessage(pParams, pParams->szError, 1);
						retValue = 0;
						goto uscita;
					}

					nMarkedContentStackTop++;
					markedContentStack[nMarkedContentStackTop].pPreviousUnicode = pParams->pActualTextUnicode;
					markedContentStack[nMarkedContentStackTop].nPreviousUnicodeLen = pParams->nActualTextUnicodeLen;
					markedContentStack[nMarkedContentStackTop].nPreviousUnicodePos = pParams->nActualTextUnicodePos;
					markedContentStack[nMarkedContentStackTop].bPreviousActive = pParams->bActualTextActive;
					markedContentStack[nMarkedContentStackTop].bPreviousHasLastPosition = pParams->bActualTextHasLastPosition;
					markedContentStack[nMarkedContentStackTop].previousLastKey = pParams->actualTextLastKey;
					markedContentStack[nMarkedContentStackTop].previousLastData = pParams->actualTextLastData;
					markedContentStack[nMarkedContentStackTop].bOverridesActualText = 0;

					if (pParams->myToken.Type == T_CONTENT_OP_BDC &&
					    bActualTextDictionaryClosed &&
					    bActualTextDictionaryHasValue &&
					    pActualTextRawBytes != NULL &&
					    nActualTextRawBytesLen <= MAX_STRING_LENTGTH_IN_CONTENT_STREAM)
					{
						wchar_t *pDecodedActualText = NULL;
						size_t nDecodedActualTextLen = 0;
						int nDecodeResult = DecodeActualTextUTF16BE(
							pActualTextRawBytes, nActualTextRawBytesLen,
							&pDecodedActualText, &nDecodedActualTextLen);

						#if defined(MYDEBUG_PRINT_ON_PARSE_ENCRYPT_OBJ)
						wprintf(L"\n[ActualText] Direct BDC dictionary: %lu bytes: <",
							       (unsigned long)nActualTextRawBytesLen);
						for (size_t iActualText = 0; iActualText < nActualTextRawBytesLen; iActualText++)
							wprintf(L"%02X", (unsigned int)pActualTextRawBytes[iActualText]);
						wprintf(L">\n");
						#endif

						if (nDecodeResult == 1)
						{
							markedContentStack[nMarkedContentStackTop].bOverridesActualText = 1;
							pParams->pActualTextUnicode = pDecodedActualText;
							pParams->nActualTextUnicodeLen = nDecodedActualTextLen;
							pParams->nActualTextUnicodePos = 0;
							pParams->bActualTextActive = 1;
							pParams->bActualTextHasLastPosition = 0;
							#if defined(MYDEBUG_PRINT_ON_PARSE_ENCRYPT_OBJ)
							wprintf(L"[ActualText] Activated: %lu Unicode characters.",
							       (unsigned long)nDecodedActualTextLen);
							for (size_t iActualText = 0; iActualText < nDecodedActualTextLen; iActualText++)
								wprintf(L" U+%04X", (unsigned int)pDecodedActualText[iActualText]);
							wprintf(L"\n");
							#endif
						}
						else
						{
							#if defined(MYDEBUG_PRINT_ON_PARSE_ENCRYPT_OBJ)
							wprintf(L"[ActualText] Value is not valid UTF-16BE with BOM: original text not replaced.\n");
							#endif
						}

						free(pActualTextRawBytes);
						pActualTextRawBytes = NULL;
						nActualTextRawBytesLen = 0;
					}

					bActualTextDictionaryClosed = 0;
					bActualTextDictionaryHasValue = 0;
				}
				break;
				case T_CONTENT_OP_EMC:
				{
					if (nMarkedContentStackTop < 0)
					{
						#if defined(MYDEBUG_PRINT_ON_PARSE_ENCRYPT_OBJ)
						 wprintf(L"[ActualText] Avviso: EMC senza BMC/BDC corrispondente.\n");
						#endif
						break;
					}

					ActualTextMarkedContentFrame *pFrame = &markedContentStack[nMarkedContentStackTop];
					if (pFrame->bOverridesActualText)
					{
						if (pParams->nActualTextUnicodePos < pParams->nActualTextUnicodeLen)
						{
							if (pParams->bActualTextHasLastPosition)
							{
								while (pParams->nActualTextUnicodePos < pParams->nActualTextUnicodeLen)
								{
									pParams->myRedBlackTreeKey = pParams->actualTextLastKey;
									pParams->myRedBlackTreeKey.ord++;
									pParams->myRedBlackTreeData = pParams->actualTextLastData;
									pParams->myRedBlackTreeData.c = pParams->pActualTextUnicode[pParams->nActualTextUnicodePos++];
									pParams->myRedBlackTreeData.bFromActualText = 1;
									pParams->pLastNode = vlrbtInsertNode(&(pParams->myRedBlackTree),
											 &(pParams->myRedBlackTreeKey), sizeof(pParams->myRedBlackTreeKey),
											 &(pParams->myRedBlackTreeData), sizeof(pParams->myRedBlackTreeData));
									pParams->actualTextLastKey = pParams->myRedBlackTreeKey;
									pParams->actualTextLastData = pParams->myRedBlackTreeData;
								}
								#if defined(MYDEBUG_PRINT_ON_PARSE_ENCRYPT_OBJ)
								wprintf(L"[ActualText] Warning: additional characters inserted at the position of the last glyph.\n");
								#endif
							}
							else
							{
								#if defined(MYDEBUG_PRINT_ON_PARSE_ENCRYPT_OBJ)
								wprintf(L"[ActualText] Warning: no glyph available to position the remaining replacement characters.\n");
								#endif
							}
						}

						free(pParams->pActualTextUnicode);
						pParams->pActualTextUnicode = pFrame->pPreviousUnicode;
						pParams->nActualTextUnicodeLen = pFrame->nPreviousUnicodeLen;
						pParams->nActualTextUnicodePos = pFrame->nPreviousUnicodePos;
						pParams->bActualTextActive = pFrame->bPreviousActive;
						pParams->bActualTextHasLastPosition = pFrame->bPreviousHasLastPosition;
						pParams->actualTextLastKey = pFrame->previousLastKey;
						pParams->actualTextLastData = pFrame->previousLastData;
					}
					nMarkedContentStackTop--;
				}
				break;
				case T_QOPAREN:
				{
					bArrayState = 1;
				}
				break;
				case T_QCPAREN:
				{
					bArrayState = 0;
				}
				break;
				case T_CONTENT_OP_Td:
				{
					double dX;
					double dY;

					TransMatrix tmA;
					TransMatrix tmB;

					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SPLITTING_WORDS) || defined(MYDEBUG_PRINT_DECODED_CONTENT_NUMSTACK)
					wprintf(L"ManageDecodeContent -> NUM STACK: nNumsStackTop = %d; nCTM_StackTop = %d\n\n", nNumsStackTop, pParams->nCTM_StackTop);
					#endif

					if ( nNumsStackTop < 1 )
					{
						snprintf(pParams->szError, 8192, "ERROR ManageDecodedContent: dNumbersStack operator 'Td': the stack holds fewer than 2 numbers: %d.\n\n", nNumsStackTop);
						myShowErrorMessage(pParams, pParams->szError, 1);
						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SPLITTING_WORDS) || defined(MYDEBUG_PRINT_DECODED_CONTENT_TOKENS)
						wprintf(L"ERROR ManageDecodedContent: dNumbersStack operator 'Td': the stack holds fewer than 2 numbers : %d.\n\n", nNumsStackTop);
						#endif
						retValue = 0;
						goto uscita;
					}

					dY = dNumbersStack[nNumsStackTop];
					nNumsStackTop--;
					dX = dNumbersStack[nNumsStackTop];
					nNumsStackTop--;

					tmA.a = 1;
					tmA.b = 0;
					tmA.c = 0;
					tmA.d = 1;
					tmA.e = dX;
					tmA.f = dY;

					tmB.a = pParams->dsLineMatrix.a;
					tmB.b = pParams->dsLineMatrix.b;
					tmB.c = pParams->dsLineMatrix.c;
					tmB.d = pParams->dsLineMatrix.d;
					tmB.e = pParams->dsLineMatrix.e;
					tmB.f = pParams->dsLineMatrix.f;

					MultiplyTransMatrix(&tmA, &tmB, &(pParams->dsLineMatrix));

					pParams->dsTextMatrix.a = pParams->dsLineMatrix.a;
					pParams->dsTextMatrix.b = pParams->dsLineMatrix.b;
					pParams->dsTextMatrix.c = pParams->dsLineMatrix.c;
					pParams->dsTextMatrix.d = pParams->dsLineMatrix.d;
					pParams->dsTextMatrix.e = pParams->dsLineMatrix.e;
					pParams->dsTextMatrix.f = pParams->dsLineMatrix.f;

					if ( dY != 0 )
					{
						pParams->cLastChar = L' ';
						pParams->cLastCharEncoding = 0;

						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SINGLE_CHAR_COORD) || defined(MYDEBUG_PRINT_DECODED_CONTENT_TOKENS)
						wprintf(L"\n\tNEW LINE WITH OPERATOR 'Td'\n");
						#endif
					}

					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_POSITIONING_STRING_OPERATOR)
					wprintf(L"\nOPERATOR Td(dX = %f; dY = %f):\n", dX, dY);
					wprintf(L"\tTextState    -> Tc = %f; Tw = %f; Th = %f; Tl = %f; Tfs = %f; Trise = %f\n",
							pParams->dsTextState.Tc,
							pParams->dsTextState.Tw,
							pParams->dsTextState.Th,
							pParams->dsTextState.Tl,
							pParams->dsTextState.Tfs,
							pParams->dsTextState.Trise);
					wprintf(L"\tCTM          -> a = %f; b = %f; c = %f; d = %f; e = %f; f = %f;\n",
							pParams->dCTM_Stack[pParams->nCTM_StackTop].a,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].b,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].c,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].d,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].e,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].f);
					wprintf(L"\tTextMatrix   -> a = %f; b = %f; c = %f; d = %f; e = %f; f = %f;\n",
							pParams->dsTextMatrix.a,
							pParams->dsTextMatrix.b,
							pParams->dsTextMatrix.c,
							pParams->dsTextMatrix.d,
							pParams->dsTextMatrix.e,
							pParams->dsTextMatrix.f);
					wprintf(L"\tLineMatrix   -> a = %f; b = %f; c = %f; d = %f; e = %f; f = %f;\n",
							pParams->dsLineMatrix.a,
							pParams->dsLineMatrix.b,
							pParams->dsLineMatrix.c,
							pParams->dsLineMatrix.d,
							pParams->dsLineMatrix.e,
							pParams->dsLineMatrix.f);

					#endif
				}
				break;
				case T_CONTENT_OP_TD:
				{
					double dX;
					double dY;

					TransMatrix tmA;
					TransMatrix tmB;

					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SPLITTING_WORDS) || defined(MYDEBUG_PRINT_DECODED_CONTENT_NUMSTACK)
					wprintf(L"ManageDecodeContent -> NUM STACK: nNumsStackTop = %d; nCTM_StackTop = %d\n\n", nNumsStackTop, pParams->nCTM_StackTop);
					#endif

					if ( nNumsStackTop < 1 )
					{
						snprintf(pParams->szError, 8192, "ERROR ManageDecodedContent: dNumbersStack operator 'Td': the stack holds fewer than 2 numbers: %d.\n\n", nNumsStackTop);
						myShowErrorMessage(pParams, pParams->szError, 1);
						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SPLITTING_WORDS) || defined(MYDEBUG_PRINT_DECODED_CONTENT_TOKENS)
						wprintf(L"ERROR ManageDecodedContent: dNumbersStack operator 'Td': the stack holds fewer than 2 numbers : %d.\n\n", nNumsStackTop);
						#endif
						retValue = 0;
						goto uscita;
					}

					dY = dNumbersStack[nNumsStackTop];
					nNumsStackTop--;
					dX = dNumbersStack[nNumsStackTop];
					nNumsStackTop--;

					pParams->dsTextState.Tl = -dY;

					tmA.a = 1;
					tmA.b = 0;
					tmA.c = 0;
					tmA.d = 1;
					tmA.e = dX;
					tmA.f = dY;


					tmB.a = pParams->dsLineMatrix.a;
					tmB.b = pParams->dsLineMatrix.b;
					tmB.c = pParams->dsLineMatrix.c;
					tmB.d = pParams->dsLineMatrix.d;
					tmB.e = pParams->dsLineMatrix.e;
					tmB.f = pParams->dsLineMatrix.f;

					MultiplyTransMatrix(&tmA, &tmB, &(pParams->dsLineMatrix));

					pParams->dsTextMatrix.a = pParams->dsLineMatrix.a;
					pParams->dsTextMatrix.b = pParams->dsLineMatrix.b;
					pParams->dsTextMatrix.c = pParams->dsLineMatrix.c;
					pParams->dsTextMatrix.d = pParams->dsLineMatrix.d;
					pParams->dsTextMatrix.e = pParams->dsLineMatrix.e;
					pParams->dsTextMatrix.f = pParams->dsLineMatrix.f;

					if ( dY != 0 )
					{
						pParams->cLastChar = L' ';
						pParams->cLastCharEncoding = 0;

						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SINGLE_CHAR_COORD) || defined(MYDEBUG_PRINT_DECODED_CONTENT_TOKENS)
						wprintf(L"\n\tNEW LINE WITH OPERATOR 'TD'\n");
						#endif
					}

					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_POSITIONING_STRING_OPERATOR)
					wprintf(L"\nOPERATOR TD(dX = %f; dY = %f):\n", dX, dY);
					wprintf(L"\tTextState    -> Tc = %f; Tw = %f; Th = %f; Tl = %f; Tfs = %f; Trise = %f\n",
							pParams->dsTextState.Tc,
							pParams->dsTextState.Tw,
							pParams->dsTextState.Th,
							pParams->dsTextState.Tl,
							pParams->dsTextState.Tfs,
							pParams->dsTextState.Trise);
					wprintf(L"\tCTM          -> a = %f; b = %f; c = %f; d = %f; e = %f; f = %f;\n",
							pParams->dCTM_Stack[pParams->nCTM_StackTop].a,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].b,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].c,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].d,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].e,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].f);
					wprintf(L"\tTextMatrix   -> a = %f; b = %f; c = %f; d = %f; e = %f; f = %f;\n",
							pParams->dsTextMatrix.a,
							pParams->dsTextMatrix.b,
							pParams->dsTextMatrix.c,
							pParams->dsTextMatrix.d,
							pParams->dsTextMatrix.e,
							pParams->dsTextMatrix.f);
					wprintf(L"\tLineMatrix   -> a = %f; b = %f; c = %f; d = %f; e = %f; f = %f;\n",
							pParams->dsLineMatrix.a,
							pParams->dsLineMatrix.b,
							pParams->dsLineMatrix.c,
							pParams->dsLineMatrix.d,
							pParams->dsLineMatrix.e,
							pParams->dsLineMatrix.f);
					#endif
				}
				break;
				case T_CONTENT_OP_Tm:
				{
					double dblPrevY = 0.0;

					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ManageContent_PrintStrings) || defined(MYDEBUG_PRINT_DECODED_CONTENT_TOKENS)
					wprintf(L"\n");
					#endif

					if ( nNumsStackTop < 5 )
					{
						snprintf(pParams->szError, 8192, "ERROR ManageDecodedContent: dNumbersStack operator 'cm': the stack holds fewer than 6 numbers: %d.\n\n", nNumsStackTop);
						myShowErrorMessage(pParams, pParams->szError, 1);
						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SPLITTING_WORDS) || defined(MYDEBUG_PRINT_DECODED_CONTENT_TOKENS)
						wprintf(L"ERROR ManageDecodedContent: dNumbersStack operator 'cm': the stack holds fewer than 6 numbers : %d.\n\n", nNumsStackTop);
						#endif
						retValue = 0;
						goto uscita;
					}

					dblPrevY = pParams->dsTextMatrix.f;

					pParams->dsTextMatrix.f = pParams->dsLineMatrix.f = dNumbersStack[nNumsStackTop];
					nNumsStackTop--;
					pParams->dsTextMatrix.e = pParams->dsLineMatrix.e = dNumbersStack[nNumsStackTop];
					nNumsStackTop--;
					pParams->dsTextMatrix.d = pParams->dsLineMatrix.d = dNumbersStack[nNumsStackTop];
					nNumsStackTop--;
					pParams->dsTextMatrix.c = pParams->dsLineMatrix.c = dNumbersStack[nNumsStackTop];
					nNumsStackTop--;
					pParams->dsTextMatrix.b = pParams->dsLineMatrix.b = dNumbersStack[nNumsStackTop];
					nNumsStackTop--;
					pParams->dsTextMatrix.a = pParams->dsLineMatrix.a = dNumbersStack[nNumsStackTop];
					nNumsStackTop--;

					if ( pParams->dsTextMatrix.f != dblPrevY )
					{
						pParams->cLastChar = L' ';
						pParams->cLastCharEncoding = 0;

						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SINGLE_CHAR_COORD) || defined(MYDEBUG_PRINT_DECODED_CONTENT_TOKENS)
						wprintf(L"\n\tNEW LINE WITH OPERATOR 'Tm'\n");
						#endif
					}

					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SPLITTING_WORDS) || defined(MYDEBUG_PRINT_DECODED_CONTENT_NUMSTACK)
					wprintf(L"ManageDecodeContent -> NUM STACK: nNumsStackTop = %d; nCTM_StackTop = %d\n\n", nNumsStackTop, pParams->nCTM_StackTop);
					#endif

					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_POSITIONING_STRING_OPERATOR)
					wprintf(L"\nOPERATOR Tm:\n");
					wprintf(L"\tTextState    -> Tc = %f; Tw = %f; Th = %f; Tl = %f; Tfs = %f; Trise = %f\n",
							pParams->dsTextState.Tc,
							pParams->dsTextState.Tw,
							pParams->dsTextState.Th,
							pParams->dsTextState.Tl,
							pParams->dsTextState.Tfs,
							pParams->dsTextState.Trise);
					wprintf(L"\tCTM          -> a = %f; b = %f; c = %f; d = %f; e = %f; f = %f;\n",
							pParams->dCTM_Stack[pParams->nCTM_StackTop].a,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].b,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].c,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].d,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].e,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].f);
					wprintf(L"\tTextMatrix   -> a = %f; b = %f; c = %f; d = %f; e = %f; f = %f;\n",
							pParams->dsTextMatrix.a,
							pParams->dsTextMatrix.b,
							pParams->dsTextMatrix.c,
							pParams->dsTextMatrix.d,
							pParams->dsTextMatrix.e,
							pParams->dsTextMatrix.f);
					wprintf(L"\tLineMatrix   -> a = %f; b = %f; c = %f; d = %f; e = %f; f = %f;\n",
							pParams->dsLineMatrix.a,
							pParams->dsLineMatrix.b,
							pParams->dsLineMatrix.c,
							pParams->dsLineMatrix.d,
							pParams->dsLineMatrix.e,
							pParams->dsLineMatrix.f);
					#endif
				}
				break;
				case T_CONTENT_OP_TSTAR:
				{
					double dY = -(pParams->dsTextState.Tl);
					TransMatrix tmA;
					TransMatrix tmB;

					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SPLITTING_WORDS) || defined(MYDEBUG_PRINT_DECODED_CONTENT_NUMSTACK)
					wprintf(L"ManageDecodeContent -> NUM STACK: nNumsStackTop = %d; nCTM_StackTop = %d\n\n", nNumsStackTop, pParams->nCTM_StackTop);
					#endif

					if ( pParams->dsTextState.Tl != 0.0 )
					{
						tmA.a = 1;
						tmA.b = 0;
						tmA.c = 0;
						tmA.d = 1;
						tmA.e = 0;
						tmA.f = dY;

						tmB.a = pParams->dsLineMatrix.a;
						tmB.b = pParams->dsLineMatrix.b;
						tmB.c = pParams->dsLineMatrix.c;
						tmB.d = pParams->dsLineMatrix.d;
						tmB.e = pParams->dsLineMatrix.e;
						tmB.f = pParams->dsLineMatrix.f;

						MultiplyTransMatrix(&tmA, &tmB, &(pParams->dsLineMatrix));

						pParams->dsTextMatrix.a = pParams->dsLineMatrix.a;
						pParams->dsTextMatrix.b = pParams->dsLineMatrix.b;
						pParams->dsTextMatrix.c = pParams->dsLineMatrix.c;
						pParams->dsTextMatrix.d = pParams->dsLineMatrix.d;
						pParams->dsTextMatrix.e = pParams->dsLineMatrix.e;
						pParams->dsTextMatrix.f = pParams->dsLineMatrix.f;

						pParams->cLastChar = L' ';
						pParams->cLastCharEncoding = 0;

						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SINGLE_CHAR_COORD) || defined(MYDEBUG_PRINT_DECODED_CONTENT_TOKENS)
						wprintf(L"\n\tNEW LINE WITH OPERATOR 'T*'\n");
						#endif

						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ManageContent_FN) || defined(MYDEBUG_PRINT_ON_ManageContent_PrintStrings)
						if ( '\0' != pParams->szWordsToSearch[0] )
							wprintf(L"\n");
						#endif
					}

					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_POSITIONING_STRING_OPERATOR)
					wprintf(L"\nOPERATOR T*:\n");
					wprintf(L"\tTextState    -> Tc = %f; Tw = %f; Th = %f; Tl = %f; Tfs = %f; Trise = %f\n",
							pParams->dsTextState.Tc,
							pParams->dsTextState.Tw,
							pParams->dsTextState.Th,
							pParams->dsTextState.Tl,
							pParams->dsTextState.Tfs,
							pParams->dsTextState.Trise);
					wprintf(L"\tCTM          -> a = %f; b = %f; c = %f; d = %f; e = %f; f = %f;\n",
							pParams->dCTM_Stack[pParams->nCTM_StackTop].a,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].b,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].c,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].d,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].e,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].f);
					wprintf(L"\tTextMatrix   -> a = %f; b = %f; c = %f; d = %f; e = %f; f = %f;\n",
							pParams->dsTextMatrix.a,
							pParams->dsTextMatrix.b,
							pParams->dsTextMatrix.c,
							pParams->dsTextMatrix.d,
							pParams->dsTextMatrix.e,
							pParams->dsTextMatrix.f);
					wprintf(L"\tLineMatrix   -> a = %f; b = %f; c = %f; d = %f; e = %f; f = %f;\n",
							pParams->dsLineMatrix.a,
							pParams->dsLineMatrix.b,
							pParams->dsLineMatrix.c,
							pParams->dsLineMatrix.d,
							pParams->dsLineMatrix.e,
							pParams->dsLineMatrix.f);
					#endif
				}
				break;
				case T_CONTENT_OP_Tj:
				{
					pParams->Tj = 0.0;
					ManageShowTextOperator(pParams, "Tj",
						pParams->pUtf8String, pParams->lenUtf8String,
						pParams->pEncodingString,
						pParams->pLastRawStringBytes, pParams->nLastRawStringBytesLen);
				}
				break;
				case T_CONTENT_OP_SINGLEQUOTE:
				{
					double dY = -(pParams->dsTextState.Tl);
					TransMatrix tmA;
					TransMatrix tmB;

					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SPLITTING_WORDS) || defined(MYDEBUG_PRINT_DECODED_CONTENT_NUMSTACK)
					wprintf(L"ManageDecodeContent -> NUM STACK: nNumsStackTop = %d; nCTM_StackTop = %d\n\n", nNumsStackTop, pParams->nCTM_StackTop);
					#endif

					if ( pParams->dsTextState.Tl != 0.0 )
					{
						tmA.a = 1;
						tmA.b = 0;
						tmA.c = 0;
						tmA.d = 1;
						tmA.e = 0;
						tmA.f = dY;

						tmB.a = pParams->dsTextMatrix.a;
						tmB.b = pParams->dsTextMatrix.b;
						tmB.c = pParams->dsTextMatrix.c;
						tmB.d = pParams->dsTextMatrix.d;
						tmB.e = pParams->dsTextMatrix.e;
						tmB.f = pParams->dsTextMatrix.f;

						MultiplyTransMatrix(&tmA, &tmB, &(pParams->dsTextMatrix));

						pParams->cLastChar = L' ';
						pParams->cLastCharEncoding = 0;

						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SPLITTING_WORDS) || defined(MYDEBUG_PRINT_DECODED_CONTENT_TOKENS)
						wprintf(L"\n\tNEW LINE WITH OPERATOR \'\n\n");
						#endif

						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ManageContent_FN) || defined(MYDEBUG_PRINT_ON_ManageContent_PrintStrings)
						if ( '\0' != pParams->szWordsToSearch[0] )
							wprintf(L"\n");
						#endif
					}

					pParams->Tj = 0.0;
					ManageShowTextOperator(pParams, "'",
						pParams->pUtf8String, pParams->lenUtf8String,
						pParams->pEncodingString,
						pParams->pLastRawStringBytes, pParams->nLastRawStringBytesLen);
				}
				break;
				case T_CONTENT_OP_DOUBLEQUOTE:
				{
					double dY = -(pParams->dsTextState.Tl);
					TransMatrix tmA;
					TransMatrix tmB;

					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SPLITTING_WORDS) || defined(MYDEBUG_PRINT_DECODED_CONTENT_NUMSTACK)
					wprintf(L"ManageDecodeContent -> NUM STACK: nNumsStackTop = %d; nCTM_StackTop = %d\n\n", nNumsStackTop, pParams->nCTM_StackTop);
					#endif

					if ( nNumsStackTop < 1 )
					{
						snprintf(pParams->szError, 8192, "ERROR ManageDecodedContent: dNumbersStack operator '\"': the stack holds fewer than 2 numbers: %d.\n\n", nNumsStackTop);
						myShowErrorMessage(pParams, pParams->szError, 1);
						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SPLITTING_WORDS) || defined(MYDEBUG_PRINT_DECODED_CONTENT_TOKENS)
						wprintf(L"ERROR ManageDecodedContent: dNumbersStack operator '\"': the stack holds fewer than 2 numbers : %d.\n\n", nNumsStackTop);
						#endif
						retValue = 0;
						goto uscita;
					}

					pParams->dsTextState.Tc = dNumbersStack[nNumsStackTop];
					nNumsStackTop--;
					pParams->dsTextState.Tw = dNumbersStack[nNumsStackTop];
					nNumsStackTop--;

					if ( pParams->dsTextState.Tl != 0.0 )
					{
						tmA.a = 1;
						tmA.b = 0;
						tmA.c = 0;
						tmA.d = 1;
						tmA.e = 0;
						tmA.f = dY;

						tmB.a = pParams->dsLineMatrix.a;
						tmB.b = pParams->dsLineMatrix.b;
						tmB.c = pParams->dsLineMatrix.c;
						tmB.d = pParams->dsLineMatrix.d;
						tmB.e = pParams->dsLineMatrix.e;
						tmB.f = pParams->dsLineMatrix.f;

						MultiplyTransMatrix(&tmA, &tmB, &(pParams->dsLineMatrix));

						pParams->dsTextMatrix.a = pParams->dsLineMatrix.a;
						pParams->dsTextMatrix.b = pParams->dsLineMatrix.b;
						pParams->dsTextMatrix.c = pParams->dsLineMatrix.c;
						pParams->dsTextMatrix.d = pParams->dsLineMatrix.d;
						pParams->dsTextMatrix.e = pParams->dsLineMatrix.e;
						pParams->dsTextMatrix.f = pParams->dsLineMatrix.f;

						pParams->cLastChar = L' ';
						pParams->cLastCharEncoding = 0;

						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SPLITTING_WORDS) || defined(MYDEBUG_PRINT_DECODED_CONTENT_TOKENS)
						wprintf(L"\n\tNEW LINE WITH OPERATOR \"\n\n");
						#endif

						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ManageContent_FN) || defined(MYDEBUG_PRINT_ON_ManageContent_PrintStrings)
						if ( '\0' != pParams->szWordsToSearch[0] )
							wprintf(L"\n");
						#endif
					}

					pParams->Tj = 0.0;
					ManageShowTextOperator(pParams, "\"",
						pParams->pUtf8String, pParams->lenUtf8String,
						pParams->pEncodingString,
						pParams->pLastRawStringBytes, pParams->nLastRawStringBytesLen);
				}
				break;
				case T_CONTENT_OP_TJ:
				{
					int k = 0;
					while ( k <= nTJStackTop )
					{
						switch ( TJStack[k].Type )
						{
							case TJSTACK_ITEMTYPE_STRING:
								#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_SHOW_STRING_OPERATOR) || defined(MYDEBUG_PRINT_ON_ManageContent_FN) || defined(MYDEBUG_PRINT_ON_ManageContent_PrintStrings) || defined(MYDEBUG_PRINT_DECODED_CONTENT_TOKENS)
								wprintf(L"TJStack[%d].pUtf8String = '%ls'\n\n", nTJStackTop, TJStack[k].pUtf8String);
								#endif

								ManageShowTextOperator(pParams, "TJ",
									TJStack[k].pUtf8String, TJStack[k].lenUtf8String,
									TJStack[k].pEncodingString,
									TJStack[k].pRawBytes, TJStack[k].rawBytesLen);

								free(TJStack[k].pEncodingString);
								TJStack[k].pEncodingString = NULL;
								free(TJStack[k].pUtf8String);
								TJStack[k].pUtf8String = NULL;

								free(TJStack[k].pRawBytes);
								TJStack[k].pRawBytes = NULL;
								TJStack[k].rawBytesLen = 0;

								pParams->Tj = 0.0;

								break;
							case TJSTACK_ITEMTYPE_NUMBER:
								pParams->Tj = TJStack[k].dNum * 0.001;

								#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_SHOW_STRING_OPERATOR)
								wprintf(L"\n\tDEQUEUE NUMBER TJStack[%d].dNum = '%f'\n", k, TJStack[k].dNum);
								#endif
								break;
							default:
								break;
						}

						k++;
					}
					nTJStackTop = -1;
					pParams->Tj = 0.0;
				}
				break;
				case T_CONTENT_OP_Tc:
				{
					if ( nNumsStackTop < 0 )
					{
						snprintf(pParams->szError, 8192, "ERROR ManageDecodedContent: dNumbersStack operator 'Tc': the stack is empty.\n\n");
						myShowErrorMessage(pParams, pParams->szError, 1);
						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SPLITTING_WORDS)
						wprintf(L"ERROR ManageDecodedContent: dNumbersStack operator 'Tc': the stack is empty.\n\n");
						#endif
						retValue = 0;
						goto uscita;
					}

					pParams->dsTextState.Tc = dNumbersStack[nNumsStackTop];
					nNumsStackTop--;

					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_POSITIONING_STRING_OPERATOR)
					wprintf(L"\nOPERATOR Tc:\n");
					wprintf(L"\tTextState    -> Tc = %f; Tw = %f; Th = %f; Tl = %f; Tfs = %f; Trise = %f\n",
							pParams->dsTextState.Tc,
							pParams->dsTextState.Tw,
							pParams->dsTextState.Th,
							pParams->dsTextState.Tl,
							pParams->dsTextState.Tfs,
							pParams->dsTextState.Trise);
					wprintf(L"\tCTM          -> a = %f; b = %f; c = %f; d = %f; e = %f; f = %f;\n",
							pParams->dCTM_Stack[pParams->nCTM_StackTop].a,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].b,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].c,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].d,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].e,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].f);
					wprintf(L"\tTextMatrix   -> a = %f; b = %f; c = %f; d = %f; e = %f; f = %f;\n",
							pParams->dsTextMatrix.a,
							pParams->dsTextMatrix.b,
							pParams->dsTextMatrix.c,
							pParams->dsTextMatrix.d,
							pParams->dsTextMatrix.e,
							pParams->dsTextMatrix.f);
					wprintf(L"\tLineMatrix   -> a = %f; b = %f; c = %f; d = %f; e = %f; f = %f;\n",
							pParams->dsLineMatrix.a,
							pParams->dsLineMatrix.b,
							pParams->dsLineMatrix.c,
							pParams->dsLineMatrix.d,
							pParams->dsLineMatrix.e,
							pParams->dsLineMatrix.f);
					#endif

					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SPLITTING_WORDS) || defined(MYDEBUG_PRINT_DECODED_CONTENT_NUMSTACK)
					wprintf(L"ManageDecodeContent -> NUM STACK: nNumsStackTop = %d; nCTM_StackTop = %d\n\n", nNumsStackTop, pParams->nCTM_StackTop);
					#endif
				}
				break;
				case T_CONTENT_OP_Tw:
				{
					if ( nNumsStackTop < 0 )
					{
						snprintf(pParams->szError, 8192, "ERROR ManageDecodedContent: dNumbersStack operator 'Tw': the stack is empty.\n\n");
						myShowErrorMessage(pParams, pParams->szError, 1);
						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SPLITTING_WORDS) || defined(MYDEBUG_PRINT_DECODED_CONTENT_TOKENS)
						wprintf(L"ERROR ManageDecodedContent: dNumbersStack operator 'Tw': the stack is empty.\n\n");
						#endif
						retValue = 0;
						goto uscita;
					}

					pParams->dsTextState.Tw = dNumbersStack[nNumsStackTop];
					nNumsStackTop--;

					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_POSITIONING_STRING_OPERATOR)
					wprintf(L"\nOPERATOR Tw:\n");
					wprintf(L"\tTextState    -> Tc = %f; Tw = %f; Th = %f; Tl = %f; Tfs = %f; Trise = %f\n",
							pParams->dsTextState.Tc,
							pParams->dsTextState.Tw,
							pParams->dsTextState.Th,
							pParams->dsTextState.Tl,
							pParams->dsTextState.Tfs,
							pParams->dsTextState.Trise);
					wprintf(L"\tCTM          -> a = %f; b = %f; c = %f; d = %f; e = %f; f = %f;\n",
							pParams->dCTM_Stack[pParams->nCTM_StackTop].a,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].b,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].c,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].d,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].e,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].f);
					wprintf(L"\tTextMatrix   -> a = %f; b = %f; c = %f; d = %f; e = %f; f = %f;\n",
							pParams->dsTextMatrix.a,
							pParams->dsTextMatrix.b,
							pParams->dsTextMatrix.c,
							pParams->dsTextMatrix.d,
							pParams->dsTextMatrix.e,
							pParams->dsTextMatrix.f);
					wprintf(L"\tLineMatrix   -> a = %f; b = %f; c = %f; d = %f; e = %f; f = %f;\n",
							pParams->dsLineMatrix.a,
							pParams->dsLineMatrix.b,
							pParams->dsLineMatrix.c,
							pParams->dsLineMatrix.d,
							pParams->dsLineMatrix.e,
							pParams->dsLineMatrix.f);
					#endif

					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SPLITTING_WORDS) || defined(MYDEBUG_PRINT_DECODED_CONTENT_NUMSTACK)
					wprintf(L"ManageDecodeContent -> NUM STACK: nNumsStackTop = %d; nCTM_StackTop = %d\n\n", nNumsStackTop, pParams->nCTM_StackTop);
					#endif
				}
				break;
				case T_CONTENT_OP_Tz:
				{
					if ( nNumsStackTop < 0 )
					{
						snprintf(pParams->szError, 8192, "ERROR ManageDecodedContent: dNumbersStack operator 'Tz': the stack is empty.\n\n");
						myShowErrorMessage(pParams, pParams->szError, 1);
						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SPLITTING_WORDS) || defined(MYDEBUG_PRINT_DECODED_CONTENT_TOKENS)
						wprintf(L"ERROR ManageDecodedContent: dNumbersStack operator 'Tz': the stack is empty.\n\n");
						#endif
						retValue = 0;
						goto uscita;
					}

					pParams->dsTextState.Th = dNumbersStack[nNumsStackTop]/100.0; // percentale, therefore divided 100 -> cent.
					nNumsStackTop--;

					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_POSITIONING_STRING_OPERATOR)
					wprintf(L"\nOPERATOR Tz:\n");
					wprintf(L"\tTextState    -> Tc = %f; Tw = %f; Th = %f; Tl = %f; Tfs = %f; Trise = %f\n",
							pParams->dsTextState.Tc,
							pParams->dsTextState.Tw,
							pParams->dsTextState.Th,
							pParams->dsTextState.Tl,
							pParams->dsTextState.Tfs,
							pParams->dsTextState.Trise);
					wprintf(L"\tCTM          -> a = %f; b = %f; c = %f; d = %f; e = %f; f = %f;\n",
							pParams->dCTM_Stack[pParams->nCTM_StackTop].a,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].b,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].c,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].d,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].e,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].f);
					wprintf(L"\tTextMatrix   -> a = %f; b = %f; c = %f; d = %f; e = %f; f = %f;\n",
							pParams->dsTextMatrix.a,
							pParams->dsTextMatrix.b,
							pParams->dsTextMatrix.c,
							pParams->dsTextMatrix.d,
							pParams->dsTextMatrix.e,
							pParams->dsTextMatrix.f);
					wprintf(L"\tLineMatrix   -> a = %f; b = %f; c = %f; d = %f; e = %f; f = %f;\n",
							pParams->dsLineMatrix.a,
							pParams->dsLineMatrix.b,
							pParams->dsLineMatrix.c,
							pParams->dsLineMatrix.d,
							pParams->dsLineMatrix.e,
							pParams->dsLineMatrix.f);
					#endif

					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SPLITTING_WORDS) || defined(MYDEBUG_PRINT_DECODED_CONTENT_NUMSTACK)
					wprintf(L"ManageDecodeContent -> NUM STACK: nNumsStackTop = %d; nCTM_StackTop = %d\n\n", nNumsStackTop, pParams->nCTM_StackTop);
					#endif
				}
				break;
				case T_CONTENT_OP_TL:
				{
					if ( nNumsStackTop < 0 )
					{
						snprintf(pParams->szError, 8192, "ERROR ManageDecodedContent: dNumbersStack operator 'TL': the stack is empty.\n\n");
						myShowErrorMessage(pParams, pParams->szError, 1);
						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SPLITTING_WORDS) || defined(MYDEBUG_PRINT_DECODED_CONTENT_TOKENS)
						wprintf(L"ERROR ManageDecodedContent: dNumbersStack operator 'TL': the stack is empty.\n\n");
						#endif
						retValue = 0;
						goto uscita;
					}

					pParams->dsTextState.Tl = dNumbersStack[nNumsStackTop];
					nNumsStackTop--;

					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_POSITIONING_STRING_OPERATOR)
					wprintf(L"\nOPERATOR TL:\n");
					wprintf(L"\tTextState    -> Tc = %f; Tw = %f; Th = %f; Tl = %f; Tfs = %f; Trise = %f\n",
							pParams->dsTextState.Tc,
							pParams->dsTextState.Tw,
							pParams->dsTextState.Th,
							pParams->dsTextState.Tl,
							pParams->dsTextState.Tfs,
							pParams->dsTextState.Trise);
					wprintf(L"\tCTM          -> a = %f; b = %f; c = %f; d = %f; e = %f; f = %f;\n",
							pParams->dCTM_Stack[pParams->nCTM_StackTop].a,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].b,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].c,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].d,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].e,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].f);
					wprintf(L"\tTextMatrix   -> a = %f; b = %f; c = %f; d = %f; e = %f; f = %f;\n",
							pParams->dsTextMatrix.a,
							pParams->dsTextMatrix.b,
							pParams->dsTextMatrix.c,
							pParams->dsTextMatrix.d,
							pParams->dsTextMatrix.e,
							pParams->dsTextMatrix.f);
					wprintf(L"\tLineMatrix   -> a = %f; b = %f; c = %f; d = %f; e = %f; f = %f;\n",
							pParams->dsLineMatrix.a,
							pParams->dsLineMatrix.b,
							pParams->dsLineMatrix.c,
							pParams->dsLineMatrix.d,
							pParams->dsLineMatrix.e,
							pParams->dsLineMatrix.f);
					#endif

					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SPLITTING_WORDS) || defined(MYDEBUG_PRINT_DECODED_CONTENT_NUMSTACK)
					wprintf(L"ManageDecodeContent -> NUM STACK: nNumsStackTop = %d; nCTM_StackTop = %d\n\n", nNumsStackTop, pParams->nCTM_StackTop);
					#endif
				}
				break;
				case T_CONTENT_OP_Ts:
				{
					if ( nNumsStackTop < 0 )
					{
						snprintf(pParams->szError, 8192, "ERROR ManageDecodedContent: dNumbersStack operator 'Ts': the stack is empty.\n\n");
						myShowErrorMessage(pParams, pParams->szError, 1);
						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SPLITTING_WORDS) || defined(MYDEBUG_PRINT_DECODED_CONTENT_TOKENS)
						wprintf(L"ERROR ManageDecodedContent: dNumbersStack operator 'Ts': the stack is empty.\n\n");
						#endif
						retValue = 0;
						goto uscita;
					}

					pParams->dsTextState.Trise = dNumbersStack[nNumsStackTop];
					nNumsStackTop--;

					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_POSITIONING_STRING_OPERATOR)
					wprintf(L"\nOPERATOR Ts:\n");
					wprintf(L"\tTextState    -> Tc = %f; Tw = %f; Th = %f; Tl = %f; Tfs = %f; Trise = %f\n",
							pParams->dsTextState.Tc,
							pParams->dsTextState.Tw,
							pParams->dsTextState.Th,
							pParams->dsTextState.Tl,
							pParams->dsTextState.Tfs,
							pParams->dsTextState.Trise);
					wprintf(L"\tCTM          -> a = %f; b = %f; c = %f; d = %f; e = %f; f = %f;\n",
							pParams->dCTM_Stack[pParams->nCTM_StackTop].a,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].b,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].c,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].d,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].e,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].f);
					wprintf(L"\tTextMatrix   -> a = %f; b = %f; c = %f; d = %f; e = %f; f = %f;\n",
							pParams->dsTextMatrix.a,
							pParams->dsTextMatrix.b,
							pParams->dsTextMatrix.c,
							pParams->dsTextMatrix.d,
							pParams->dsTextMatrix.e,
							pParams->dsTextMatrix.f);
					wprintf(L"\tLineMatrix   -> a = %f; b = %f; c = %f; d = %f; e = %f; f = %f;\n",
							pParams->dsLineMatrix.a,
							pParams->dsLineMatrix.b,
							pParams->dsLineMatrix.c,
							pParams->dsLineMatrix.d,
							pParams->dsLineMatrix.e,
							pParams->dsLineMatrix.f);
					#endif

					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SPLITTING_WORDS) || defined(MYDEBUG_PRINT_DECODED_CONTENT_NUMSTACK)
					wprintf(L"ManageDecodeContent -> NUM STACK: nNumsStackTop = %d; nCTM_StackTop = %d\n\n", nNumsStackTop, pParams->nCTM_StackTop);
					#endif
				}
				break;
				case T_CONTENT_OP_Tr:
				{
					if ( nNumsStackTop < 0 )
					{
						snprintf(pParams->szError, 8192, "ERROR ManageDecodedContent: dNumbersStack operator 'Tr': the stack is empty.\n\n");
						myShowErrorMessage(pParams, pParams->szError, 1);
						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SPLITTING_WORDS) || defined(MYDEBUG_PRINT_DECODED_CONTENT_TOKENS)
						wprintf(L"ERROR ManageDecodedContent: dNumbersStack operator 'Tr': the stack is empty.\n\n");
						#endif
						retValue = 0;
						goto uscita;
					}
					nNumsStackTop--;

					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_POSITIONING_STRING_OPERATOR)
					wprintf(L"\nOPERATOR Tr(%f):\n", dNumbersStack[nNumsStackTop + 1]);
					wprintf(L"\tTextState    -> Tc = %f; Tw = %f; Th = %f; Tl = %f; Tfs = %f; Trise = %f\n",
							pParams->dsTextState.Tc,
							pParams->dsTextState.Tw,
							pParams->dsTextState.Th,
							pParams->dsTextState.Tl,
							pParams->dsTextState.Tfs,
							pParams->dsTextState.Trise);
					wprintf(L"\tCTM          -> a = %f; b = %f; c = %f; d = %f; e = %f; f = %f;\n",
							pParams->dCTM_Stack[pParams->nCTM_StackTop].a,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].b,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].c,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].d,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].e,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].f);
					wprintf(L"\tTextMatrix   -> a = %f; b = %f; c = %f; d = %f; e = %f; f = %f;\n",
							pParams->dsTextMatrix.a,
							pParams->dsTextMatrix.b,
							pParams->dsTextMatrix.c,
							pParams->dsTextMatrix.d,
							pParams->dsTextMatrix.e,
							pParams->dsTextMatrix.f);
					wprintf(L"\tLineMatrix   -> a = %f; b = %f; c = %f; d = %f; e = %f; f = %f;\n",
							pParams->dsLineMatrix.a,
							pParams->dsLineMatrix.b,
							pParams->dsLineMatrix.c,
							pParams->dsLineMatrix.d,
							pParams->dsLineMatrix.e,
							pParams->dsLineMatrix.f);
					#endif

					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SPLITTING_WORDS) || defined(MYDEBUG_PRINT_DECODED_CONTENT_NUMSTACK)
					wprintf(L"ManageDecodeContent -> NUM STACK: nNumsStackTop = %d; nCTM_StackTop = %d\n\n", nNumsStackTop, pParams->nCTM_StackTop);
					#endif
				}
				break;
				case T_CONTENT_OP_Do:
				{
					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SPLITTING_WORDS) || defined(MYDEBUG_PRINT_DECODED_CONTENT_NUMSTACK)
					wprintf(L"ManageDecodeContent -> NUM STACK: nNumsStackTop = %d; nCTM_StackTop = %d\n\n", nNumsStackTop, pParams->nCTM_StackTop);
					#endif

					if ( '\0' != szName[0] )
					{
						len = strnlen(szName, 128);
						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ManageContent_FN) || defined(MYDEBUG_PRINT_ON_ManageContent_FN_ShowResourceSelected) || defined(MYDEBUG_PRINT_DECODED_CONTENT_TOKENS)
						wprintf(L"FOUND 'Do' command: fetching Resource %s\n", szName);
						#endif

						nRes = scopeFind(&(pParams->pPagesArray[nPageNumber].myScopeHT_XObjRef), szName, len + sizeof(char), (void*)&nTemp, &nDataSize, &bContentAlreadyProcessed, 0);
						if ( nRes >= 0 ) // TROVATO
						{
							if ( !bContentAlreadyProcessed )
							{
								snprintf(keyImageObj, 256, "k%u", nTemp);
								keyImageObjLength = strnlen(keyImageObj, 256);
								pData = NULL;
								nDataSize = 0;
								nFindImageObj = genhtFind(&(pParams->myHT_ImageObjs), keyImageObj, keyImageObjLength + sizeof(char), &pData, &nDataSize);

								if ( nFindImageObj < 0 )
								{
									#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ManageContent_FN) || defined(MYDEBUG_PRINT_ON_ManageContent_FN_ShowResourceSelected) || defined(MYDEBUG_PRINT_DECODED_CONTENT_TOKENS)
									wprintf(L"\tParsing object %d 0 R, then returning right away.\n", nTemp);
									#endif

									bContentAlreadyProcessed = 1;
									if ( !scopeUpdateValue(&(pParams->pPagesArray[nPageNumber].myScopeHT_XObjRef), szName, len + sizeof(char), (void*)&nTemp, nDataSize, bContentAlreadyProcessed, 1, 0) )
									{
										snprintf(pParams->szError, 8192, "\nERROR ManageDecodedContent scopeUpdateValue 1 : unable to update bContentAlreadyProcessed\n");
										myShowErrorMessage(pParams, pParams->szError, 1);
										retValue = 0;
										goto uscita;
									}

									// **********************************************************************
									scopePush(&(pParams->pPagesArray[nPageNumber].myScopeHT_XObjRef));
									scopePush(&(pParams->pPagesArray[nPageNumber].myScopeHT_FontsRef));
									scopePush(&(pParams->pPagesArray[nPageNumber].myScopeHT_GsRef));

									pParams->bStreamState = 0;
									pParams->bStringIsDecoded = 0;
									pParams->myStreamsStack[pParams->nStreamsStackTop].blockCurPos = pParams->blockCurPos;

									pParams->myBlock = pSavedMyBlock;
									pParams->nMyBlockSize = nSavedMyBlockSize;

									mydictionaryqueuelist_Init(&(pParams->CurrentContent.decodeParms), 1, 1);
									mystringqueuelist_Init(&(pParams->CurrentContent.queueFilters));

									if ( !ParseStreamXObject(pParams, nTemp) )
									{
										snprintf(pParams->szError, 8192, "ERROR ManageDecodedContent ParseStreamXObject.\n");
										myShowErrorMessage(pParams, pParams->szError, 1);

										snprintf(pParams->szError, 8192, "\n***** START OF INVALID OBJECT DUMP:\n");
										myShowErrorMessage(pParams, pParams->szError, 1);
										{ if ( NULL != pParams->fpErrors ) PrintThisObject(pParams, nTemp, 0, 0, pParams->fpErrors); }
										snprintf(pParams->szError, 8192, "\n***** END OF INVALID OBJECT DUMP:\n");
										myShowErrorMessage(pParams, pParams->szError, 1);

										retValue = 0;
										goto uscita;
									}

									pSavedMyBlock = pParams->myBlock;
									nSavedMyBlockSize = pParams->nMyBlockSize;
									pParams->myBlock = pParams->myStreamsStack[pParams->nStreamsStackTop].pszDecodedStream;

									if ( !(pParams->bXObjIsImage) )
									{
										PushXObjDecodedContent(pParams, nPageNumber, nTemp);
									}
									else
									{
										#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ManageContent_FN) || defined(MYDEBUG_PRINT_ON_ManageContent_FN_ShowResourceSelected) || defined(MYDEBUG_PRINT_DECODED_CONTENT_TOKENS)
										wprintf(L"\tManageDecodedContent: The %d 0 R object is an image.\n\n", nTemp);
										#endif

										pParams->bStreamState = pParams->myStreamsStack[pParams->nStreamsStackTop].bStreamState;
										pParams->bStringIsDecoded = pParams->myStreamsStack[pParams->nStreamsStackTop].bStringIsDecoded;
										pParams->blockCurPos = pParams->myStreamsStack[pParams->nStreamsStackTop].blockCurPos;

										// An image does not put anything on the stream stack, so no
										// "free:" make the pop of the blown brooms above: we do it here,
										// otherwise the brooms are blurred and, at the end of a XObject Form, comes
										// removed the wrong broom (the resources of the form "sport" those of the page).
										scopePop(&(pParams->pPagesArray[nPageNumber].myScopeHT_XObjRef));
										scopePop(&(pParams->pPagesArray[nPageNumber].myScopeHT_FontsRef));
										scopePop(&(pParams->pPagesArray[nPageNumber].myScopeHT_GsRef));
									}

									mystringqueuelist_Free(&(pParams->CurrentContent.queueFilters));
									mydictionaryqueuelist_Free(&(pParams->CurrentContent.decodeParms));
									pParams->myDataDecodeParams.numFilter = 0;

									goto qui_dopo_push;
								}
								#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ManageContent_FN) || defined(MYDEBUG_PRINT_ON_ManageContent_FN_ShowResourceSelected) || defined(MYDEBUG_PRINT_DECODED_CONTENT_TOKENS)
								else
								{
									wprintf(L"\tManageDecodedContent: Object %d 0 R is an image. Exiting.\n\n", nTemp);
								}
								#endif
								// **********************************************************************
							}
							#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ManageContent_FN) || defined(MYDEBUG_PRINT_ON_ManageContent_FN_ShowResourceSelected) || defined(MYDEBUG_PRINT_DECODED_CONTENT_TOKENS)
							else
							{
								wprintf(L"\tObject %d 0 R already processed.\n", nTemp);
							}
							#endif
						}
						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ManageContent_FN) || defined(MYDEBUG_PRINT_ON_ManageContent_FN_ShowResourceSelected) || defined(MYDEBUG_PRINT_DECODED_CONTENT_TOKENS)
						else
						{
							wprintf(L"\tXOBJ RESOURCE '%s' NOT FOUND!!!\n", szName);
						}
						#endif

						szName[0] = '\0';
					}
					else
					{
						snprintf(pParams->szError, 8192, "ERROR ManageDecodedContent: found command 'Do' but it is not preceded by the Resource name!\n");
						myShowErrorMessage(pParams, pParams->szError, 1);
						retValue = 0;
						goto uscita;
					}
				}
				break;
				case T_CONTENT_OP_Tf:
				{
					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SPLITTING_WORDS) || defined(MYDEBUG_PRINT_DECODED_CONTENT_NUMSTACK)
					wprintf(L"ManageDecodeContent -> NUM STACK: nNumsStackTop = %d; nCTM_StackTop = %d\n\n", nNumsStackTop, pParams->nCTM_StackTop);
					#endif

					if ( '\0' != szName[0] )
					{
						len = strnlen(szName, 128);

						if ( nNumsStackTop < 0 )
						{
							snprintf(pParams->szError, 8192, "ERROR ManageDecodedContent: dNumbersStack operator 'Tf': the stack holds fewer than 1 number: %d.\n\n", nNumsStackTop);
							myShowErrorMessage(pParams, pParams->szError, 1);
							#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SPLITTING_WORDS) || defined(MYDEBUG_PRINT_DECODED_CONTENT_TOKENS)
							wprintf(L"ERROR ManageDecodedContent: dNumbersStack operator 'Tf': the stack holds fewer than 1 number: %d.\n\n", nNumsStackTop);
							#endif
							retValue = 0;
							goto uscita;
						}

						pParams->dsTextState.Tfs = dNumbersStack[nNumsStackTop];
						nNumsStackTop--;

						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ManageContent_FN) || defined(MYDEBUG_PRINT_ON_ManageContent_FN_ShowFontSelected) || defined(MYDEBUG_PRINT_DECODED_CONTENT_TOKENS)
						wprintf(L"\nFOUND 'Tf FONT SELECTOR' command: fetching Resource %s\n", szName);
						#endif

						nRes = scopeFind(&(pParams->pPagesArray[nPageNumber].myScopeHT_FontsRef), szName, len + sizeof(char), (void*)&nTemp, &nDataSize, &bContentAlreadyProcessed, 0);
						if ( nRes >= 0 ) // FOUND
						{
							#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ManageContent_FN) || defined(MYDEBUG_PRINT_ON_ManageContent_FN_ShowFontSelected) || defined(MYDEBUG_PRINT_DECODED_CONTENT_TOKENS)
							wprintf(L"\tParsing FONT object %d 0 R, then returning right away.\n", nTemp);
							#endif
							
							if ( nTemp == pParams->nLastParsedFontObjNum )
							{
								// Same font of the last time: the global state is already correct.
								strncpy(szPrevFontResName, szName, len);
								break; // Get out of the house without doing anything!
							}

							pParams->bStreamState = 0;
							pParams->bStringIsDecoded = 0;
							pParams->myStreamsStack[pParams->nStreamsStackTop].blockCurPos = pParams->blockCurPos;

							pParams->myBlock = pSavedMyBlock;
							pParams->nMyBlockSize = nSavedMyBlockSize;

							pParams->bCurrParsingFontIsCIDFont = 0;
							
							if ( !ParseFontObject(pParams, nTemp) )
							{
								snprintf(pParams->szError, 8192, "ERROR ManageDecodedContent ParseFontObject.\n");
								myShowErrorMessage(pParams, pParams->szError, 1);

								snprintf(pParams->szError, 8192, "\n***** HERE IS THE WRONG OBJECT:\n");
								myShowErrorMessage(pParams, pParams->szError, 1);

								{ if ( NULL != pParams->fpErrors ) PrintThisObject(pParams, nTemp, 0, 0, pParams->fpErrors); }
								snprintf(pParams->szError, 8192, "\n***** END OF WRONG OBJECT:\n");
								myShowErrorMessage(pParams, pParams->szError, 1);
								retValue = 0;
								goto uscita;
							}
							
							pSavedMyBlock = pParams->myBlock;
							nSavedMyBlockSize = pParams->nMyBlockSize;
							pParams->myBlock = pParams->myStreamsStack[pParams->nStreamsStackTop].pszDecodedStream;

							pParams->nLastParsedFontObjNum = nTemp;

							pParams->pCurrFontGlyphsWidths = pParams->myObjsTable[nTemp]->pGlyphsWidths;
							pParams->dCurrFontSpaceWidth = pParams->pCurrFontGlyphsWidths->dFontSpaceWidth;

							#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ManageContent_FN) || defined(MYDEBUG_PRINT_ON_ManageContent_FN_ShowFontSelected) || defined(MYDEBUG_PRINT_DECODED_CONTENT_TOKENS)
							wprintf(L"\tFONT %d 0 R -> dCurrFontSpaceWidth -> %f; FontSize = %f\n", nTemp, pParams->dCurrFontSpaceWidth, pParams->dsTextState.Tfs);
							wprintf(L"\tTextState      -> Tc = %f; Tw = %f; Th = %f; Tl = %f; Tfs = %f; Trise = %f\n",
									pParams->dsTextState.Tc,
									pParams->dsTextState.Tw,
									pParams->dsTextState.Th,
									pParams->dsTextState.Tl,
									pParams->dsTextState.Tfs,
									pParams->dsTextState.Trise);

							wprintf(L"\tFirstChar = %d; LastChar = %d; WidthsArraySize = %d; MissingWidth = %f; AvgWidth = %f; MaxWidth = %f; DW = %f\n\n",
									pParams->pCurrFontGlyphsWidths->FirstChar,
									pParams->pCurrFontGlyphsWidths->LastChar,
									pParams->pCurrFontGlyphsWidths->WidthsArraySize,
									pParams->pCurrFontGlyphsWidths->MissingWidth,
									pParams->pCurrFontGlyphsWidths->AvgWidth,
									pParams->pCurrFontGlyphsWidths->MaxWidth,
									pParams->pCurrFontGlyphsWidths->DW);
							#endif

							pParams->bStreamState = pParams->myStreamsStack[pParams->nStreamsStackTop].bStreamState;
							pParams->bStringIsDecoded = pParams->myStreamsStack[pParams->nStreamsStackTop].bStringIsDecoded;
							pParams->blockCurPos = pParams->myStreamsStack[pParams->nStreamsStackTop].blockCurPos;

							strncpy(szPrevFontResName, szName, len);
							#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ManageContent_FN) || defined(MYDEBUG_PRINT_ON_ManageContent_FN_ShowFontSelected)
							wprintf(L"\nEHI 2: szName = '%s' -> szPrevFontResName = '%s'\n", szName, szPrevFontResName);
							#endif
							goto qui_dopo_push;
						}
						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ManageContent_FN) || defined(MYDEBUG_PRINT_ON_ManageContent_FN_ShowFontSelected) || defined(MYDEBUG_PRINT_DECODED_CONTENT_TOKENS)
						else
						{
							wprintf(L"\tFONT RESOURCE '%s' NOT FOUND!!!\n", szName);
						}
						#endif
					}
					else
					{
						snprintf(pParams->szError, 8192, "ERROR ManageDecodedContent: found operator 'Tf' but it is not preceded by the Resource name!\n");
						myShowErrorMessage(pParams, pParams->szError, 1);
						retValue = 0;
						goto uscita;
					}
				}
				break;
				case T_CONTENT_OP_gs:
				{
					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SPLITTING_WORDS) || defined(MYDEBUG_PRINT_DECODED_CONTENT_NUMSTACK)
					wprintf(L"ManageDecodeContent -> NUM STACK: nNumsStackTop = %d; nCTM_StackTop = %d\n\n", nNumsStackTop, pParams->nCTM_StackTop);
					#endif

					if ( '\0' != szName[0] )
					{
						len = strnlen(szName, 128);

						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ManageContent_FN) || defined(MYDEBUG_PRINT_ON_ManageContent_FN_ShowGsSelected) || defined(MYDEBUG_PRINT_DECODED_CONTENT_TOKENS)
						wprintf(L"\nFOUND 'gs GRAPHIC STATE SELECTOR' command: fetching Resource %s\n", szName);
						#endif

						nRes = scopeFind(&(pParams->pPagesArray[nPageNumber].myScopeHT_GsRef), szName, len + sizeof(char), (void*)&nTemp, &nDataSize, &bContentAlreadyProcessed, 0);
						if ( nRes >= 0 ) // FOUND
						{
							#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ManageContent_FN) || defined(MYDEBUG_PRINT_ON_ManageContent_FN_ShowGsSelected) || defined(MYDEBUG_PRINT_DECODED_CONTENT_TOKENS)
							wprintf(L"\tParsing GS object %d 0 R, then returning right away.\n", nTemp);
							#endif

							pParams->bStreamState = 0;
							pParams->bStringIsDecoded = 0;
							pParams->myStreamsStack[pParams->nStreamsStackTop].blockCurPos = pParams->blockCurPos;

							pParams->myBlock = pSavedMyBlock;
							pParams->nMyBlockSize = nSavedMyBlockSize;

							if ( !ParseGsObject(pParams, nTemp) )
							{
								snprintf(pParams->szError, 8192, "ERROR ManageDecodedContent ParseGsObject.\n");
								myShowErrorMessage(pParams, pParams->szError, 1);

								snprintf(pParams->szError, 8192, "\n***** HERE IS THE WRONG OBJECT:\n");
								myShowErrorMessage(pParams, pParams->szError, 1);

								{ if ( NULL != pParams->fpErrors ) PrintThisObject(pParams, nTemp, 0, 0, pParams->fpErrors); }
								snprintf(pParams->szError, 8192, "\n***** END OF WRONG OBJECT:\n");
								myShowErrorMessage(pParams, pParams->szError, 1);
								retValue = 0;
								goto uscita;
							}

							if ( pParams->nCurrentGsObjFontObjNum > 0 )
							{
								pParams->dsTextState.Tfs = pParams->dCurrentGsObjFontSize;

								pParams->bCurrParsingFontIsCIDFont = 0;
								if ( !ParseFontObject(pParams, pParams->nCurrentGsObjFontObjNum) )
								{
									snprintf(pParams->szError, 8192, "ERROR ManageDecodedContent ParseFontObject.\n");
									myShowErrorMessage(pParams, pParams->szError, 1);

									snprintf(pParams->szError, 8192, "\n***** HERE IS THE WRONG OBJECT:\n");
									myShowErrorMessage(pParams, pParams->szError, 1);

									{ if ( NULL != pParams->fpErrors ) PrintThisObject(pParams, nTemp, 0, 0, pParams->fpErrors); }
									snprintf(pParams->szError, 8192, "\n***** END OF WRONG OBJECT:\n");
									myShowErrorMessage(pParams, pParams->szError, 1);
									retValue = 0;
									goto uscita;
								}

								// nTemp is the GS object (ExtGState), not the font: the font data are
								// in the object nCurrentGsObjFontObjNum. The current font has changed, so
								// also the cache of the last parsoned font (otherwise a next
								// 'Tf' on the same font last time would be wronged.'
								pParams->nLastParsedFontObjNum = (int)pParams->nCurrentGsObjFontObjNum;
								pParams->pCurrFontGlyphsWidths = pParams->myObjsTable[pParams->nCurrentGsObjFontObjNum]->pGlyphsWidths;
								pParams->dCurrFontSpaceWidth = pParams->pCurrFontGlyphsWidths->dFontSpaceWidth;

								#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ManageContent_FN) || defined(MYDEBUG_PRINT_ON_ManageContent_FN_ShowGsSelected) || defined(MYDEBUG_PRINT_DECODED_CONTENT_TOKENS)
								wprintf(L"\tFONT %d 0 R -> dCurrFontSpaceWidth -> %f; FontSize = %f\n", (int)pParams->nCurrentGsObjFontObjNum, pParams->dCurrFontSpaceWidth, pParams->dsTextState.Tfs);
								wprintf(L"\tTextState      -> Tc = %f; Tw = %f; Th = %f; Tl = %f; Tfs = %f; Trise = %f\n",
										pParams->dsTextState.Tc,
										pParams->dsTextState.Tw,
										pParams->dsTextState.Th,
										pParams->dsTextState.Tl,
										pParams->dsTextState.Tfs,
										pParams->dsTextState.Trise);
								wprintf(L"\tFirstChar = %d; LastChar = %d; WidthsArraySize = %d; MissingWidth = %f; AvgWidth = %f; MaxWidth = %f; DW = %f\n\n",
										pParams->pCurrFontGlyphsWidths->FirstChar,
										pParams->pCurrFontGlyphsWidths->LastChar,
										pParams->pCurrFontGlyphsWidths->WidthsArraySize,
										pParams->pCurrFontGlyphsWidths->MissingWidth,
										pParams->pCurrFontGlyphsWidths->AvgWidth,
										pParams->pCurrFontGlyphsWidths->MaxWidth,
										pParams->pCurrFontGlyphsWidths->DW);
								#endif
							}
							#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ManageContent_FN) || defined(MYDEBUG_PRINT_ON_ManageContent_FN_ShowGsSelected) || defined(MYDEBUG_PRINT_DECODED_CONTENT_TOKENS)
							else
							{
								wprintf(L"\tObject GS %d 0 R has no references to FONT objects.\n\n", nTemp);
							}
							#endif

							pSavedMyBlock = pParams->myBlock;
							nSavedMyBlockSize = pParams->nMyBlockSize;
							pParams->myBlock = pParams->myStreamsStack[pParams->nStreamsStackTop].pszDecodedStream;

							pParams->bStreamState = pParams->myStreamsStack[pParams->nStreamsStackTop].bStreamState;
							pParams->bStringIsDecoded = pParams->myStreamsStack[pParams->nStreamsStackTop].bStringIsDecoded;
							pParams->blockCurPos = pParams->myStreamsStack[pParams->nStreamsStackTop].blockCurPos;

							strncpy(szPrevFontResName, szName, len);
							#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ManageContent_FN) || defined(MYDEBUG_PRINT_ON_ManageContent_FN_ShowGsSelected)
							wprintf(L"\nEHI 2: szName = '%s' -> szPrevFontResName = '%s'\n", szName, szPrevFontResName);
							#endif
							//szName[0] = '\0';
							goto qui_dopo_push;
						}
						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ManageContent_FN) || defined(MYDEBUG_PRINT_ON_ManageContent_FN_ShowFontSelected) || defined(MYDEBUG_PRINT_DECODED_CONTENT_TOKENS)
						else
						{
							wprintf(L"\tGS RESOURCE '%s' NOT FOUND!!!\n", szName);
						}
						#endif
					}
					else
					{
						snprintf(pParams->szError, 8192, "ERROR ManageDecodedContent: found command 'Do' but it is not preceded by the Resource name!\n");
						myShowErrorMessage(pParams, pParams->szError, 1);
						retValue = 0;
						goto uscita;
					}
				}
				break;
				case T_CONTENT_OP_BI:
				{
					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SPLITTING_WORDS) || defined(MYDEBUG_PRINT_DECODED_CONTENT_NUMSTACK)
					wprintf(L"ManageDecodeContent -> NUM STACK: nNumsStackTop = %d; nCTM_StackTop = %d\n\n", nNumsStackTop, pParams->nCTM_StackTop);
					#endif

					// LET'S IGNORE THE OPERATOR BI(Begin Image)
					goto libera;
				}
				break;
				case T_CONTENT_OP_cm:
				{
					TransMatrix tmA;
					TransMatrix tmB;

					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ManageContent_PrintStrings) || defined(MYDEBUG_PRINT_DECODED_CONTENT_TOKENS)
					wprintf(L"\n");
					#endif

					if ( nNumsStackTop < 5 )
					{
						snprintf(pParams->szError, 8192, "ERROR ManageDecodedContent: dNumbersStack operator 'cm': the stack holds fewer than 6 numbers: %d.\n\n", nNumsStackTop);
						myShowErrorMessage(pParams, pParams->szError, 1);
						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SPLITTING_WORDS) || defined(MYDEBUG_PRINT_DECODED_CONTENT_TOKENS)
						wprintf(L"ERROR ManageDecodedContent: dNumbersStack operator 'cm': the stack holds fewer than 6 numbers: %d.\n\n", nNumsStackTop);
						#endif
						retValue = 0;
						goto uscita;
					}

					tmA.f = dNumbersStack[nNumsStackTop];
					nNumsStackTop--;
					tmA.e = dNumbersStack[nNumsStackTop];
					nNumsStackTop--;
					tmA.d = dNumbersStack[nNumsStackTop];
					nNumsStackTop--;
					tmA.c = dNumbersStack[nNumsStackTop];
					nNumsStackTop--;
					tmA.b = dNumbersStack[nNumsStackTop];
					nNumsStackTop--;
					tmA.a = dNumbersStack[nNumsStackTop];
					nNumsStackTop--;

					tmB.f = pParams->dCTM_Stack[pParams->nCTM_StackTop].f;
					tmB.e = pParams->dCTM_Stack[pParams->nCTM_StackTop].e;
					tmB.d = pParams->dCTM_Stack[pParams->nCTM_StackTop].d;
					tmB.c = pParams->dCTM_Stack[pParams->nCTM_StackTop].c;
					tmB.b = pParams->dCTM_Stack[pParams->nCTM_StackTop].b;
					tmB.a = pParams->dCTM_Stack[pParams->nCTM_StackTop].a;

					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SPLITTING_WORDS) || defined(MYDEBUG_PRINT_DECODED_CONTENT_NUMSTACK)
					wprintf(L"ManageDecodeContent -> NUM STACK: nNumsStackTop = %d; nCTM_StackTop = %d\n\n", nNumsStackTop, pParams->nCTM_StackTop);
					#endif

					MultiplyTransMatrix(&tmA, &tmB, &(pParams->dCTM_Stack[pParams->nCTM_StackTop]));

					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_POSITIONING_STRING_OPERATOR)
					wprintf(L"\nOPERATOR cm:\n");
					wprintf(L"\tTextState    -> Tc = %f; Tw = %f; Th = %f; Tl = %f; Tfs = %f; Trise = %f\n",
							pParams->dsTextState.Tc,
							pParams->dsTextState.Tw,
							pParams->dsTextState.Th,
							pParams->dsTextState.Tl,
							pParams->dsTextState.Tfs,
							pParams->dsTextState.Trise);
					wprintf(L"\tCTM          -> a = %f; b = %f; c = %f; d = %f; e = %f; f = %f;\n",
							pParams->dCTM_Stack[pParams->nCTM_StackTop].a,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].b,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].c,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].d,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].e,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].f);
					wprintf(L"\tTextMatrix   -> a = %f; b = %f; c = %f; d = %f; e = %f; f = %f;\n",
							pParams->dsTextMatrix.a,
							pParams->dsTextMatrix.b,
							pParams->dsTextMatrix.c,
							pParams->dsTextMatrix.d,
							pParams->dsTextMatrix.e,
							pParams->dsTextMatrix.f);
					wprintf(L"\tLineMatrix   -> a = %f; b = %f; c = %f; d = %f; e = %f; f = %f;\n",
							pParams->dsLineMatrix.a,
							pParams->dsLineMatrix.b,
							pParams->dsLineMatrix.c,
							pParams->dsLineMatrix.d,
							pParams->dsLineMatrix.e,
							pParams->dsLineMatrix.f);
					#endif
				}
				break;
				case T_CONTENT_OP_q:
				{
					pParams->nCTM_StackTop++;
					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SPLITTING_WORDS) || defined(MYDEBUG_PRINT_DECODED_CONTENT_NUMSTACK)
					wprintf(L"ManageDecodeContent -> NUM STACK: nNumsStackTop = %d; nCTM_StackTop = %d\n\n", nNumsStackTop, pParams->nCTM_StackTop);
					#endif
					if ( pParams->nCTM_StackTop >= 1024 )
					{
						snprintf(pParams->szError, 8192, "ERROR ManageDecodedContent: dCTM_Stack operator 'q': stack full.\n\n");
						myShowErrorMessage(pParams, pParams->szError, 1);
						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SPLITTING_WORDS) || defined(MYDEBUG_PRINT_DECODED_CONTENT_TOKENS)
						wprintf(L"ERROR ManageDecodedContent: dCTM_Stack operator 'cm': stack full.\n\n");
						#endif
						retValue = 0;
						goto uscita;
					}

					pParams->dCTM_Stack[pParams->nCTM_StackTop].a = pParams->dCTM_Stack[pParams->nCTM_StackTop - 1].a;
					pParams->dCTM_Stack[pParams->nCTM_StackTop].b = pParams->dCTM_Stack[pParams->nCTM_StackTop - 1].b;
					pParams->dCTM_Stack[pParams->nCTM_StackTop].c = pParams->dCTM_Stack[pParams->nCTM_StackTop - 1].c;
					pParams->dCTM_Stack[pParams->nCTM_StackTop].d = pParams->dCTM_Stack[pParams->nCTM_StackTop - 1].d;
					pParams->dCTM_Stack[pParams->nCTM_StackTop].e = pParams->dCTM_Stack[pParams->nCTM_StackTop - 1].e;
					pParams->dCTM_Stack[pParams->nCTM_StackTop].f = pParams->dCTM_Stack[pParams->nCTM_StackTop - 1].f;

					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_POSITIONING_STRING_OPERATOR)
					wprintf(L"\nOPERATOR q:\n");
					wprintf(L"\tTextState    -> Tc = %f; Tw = %f; Th = %f; Tl = %f; Tfs = %f; Trise = %f\n",
							pParams->dsTextState.Tc,
							pParams->dsTextState.Tw,
							pParams->dsTextState.Th,
							pParams->dsTextState.Tl,
							pParams->dsTextState.Tfs,
							pParams->dsTextState.Trise);
					wprintf(L"\tCTM          -> a = %f; b = %f; c = %f; d = %f; e = %f; f = %f;\n",
							pParams->dCTM_Stack[pParams->nCTM_StackTop].a,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].b,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].c,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].d,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].e,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].f);
					wprintf(L"\tTextMatrix   -> a = %f; b = %f; c = %f; d = %f; e = %f; f = %f;\n",
							pParams->dsTextMatrix.a,
							pParams->dsTextMatrix.b,
							pParams->dsTextMatrix.c,
							pParams->dsTextMatrix.d,
							pParams->dsTextMatrix.e,
							pParams->dsTextMatrix.f);
					wprintf(L"\tLineMatrix   -> a = %f; b = %f; c = %f; d = %f; e = %f; f = %f;\n",
							pParams->dsLineMatrix.a,
							pParams->dsLineMatrix.b,
							pParams->dsLineMatrix.c,
							pParams->dsLineMatrix.d,
							pParams->dsLineMatrix.e,
							pParams->dsLineMatrix.f);
					#endif
				}
				break;
				case T_CONTENT_OP_Q:
				{
					pParams->nCTM_StackTop--;
					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SPLITTING_WORDS) || defined(MYDEBUG_PRINT_DECODED_CONTENT_NUMSTACK)
					wprintf(L"ManageDecodeContent -> NUM STACK: nNumsStackTop = %d; nCTM_StackTop = %d\n\n", nNumsStackTop, pParams->nCTM_StackTop);
					#endif
					if ( pParams->nCTM_StackTop < 0 )
					{
						snprintf(pParams->szError, 8192, "ERROR ManageDecodedContent: nCTM_StackTop operator 'Q': the stack holds fewer than 1 number.\n\n");
						myShowErrorMessage(pParams, pParams->szError, 1);
						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SPLITTING_WORDS) || defined(MYDEBUG_PRINT_DECODED_CONTENT_TOKENS)
						wprintf(L"ERROR ManageDecodedContent: nCTM_StackTop operator 'Q': the stack holds fewer than 1 number.\n\n");
						#endif
						retValue = 0;
						goto uscita;
					}

					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_POSITIONING_STRING_OPERATOR)
					wprintf(L"\nOPERATOR Q:\n");
					wprintf(L"\tTextState    -> Tc = %f; Tw = %f; Th = %f; Tl = %f; Tfs = %f; Trise = %f\n",
							pParams->dsTextState.Tc,
							pParams->dsTextState.Tw,
							pParams->dsTextState.Th,
							pParams->dsTextState.Tl,
							pParams->dsTextState.Tfs,
							pParams->dsTextState.Trise);
					wprintf(L"\tCTM          -> a = %f; b = %f; c = %f; d = %f; e = %f; f = %f;\n",
							pParams->dCTM_Stack[pParams->nCTM_StackTop].a,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].b,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].c,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].d,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].e,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].f);
					wprintf(L"\tTextMatrix   -> a = %f; b = %f; c = %f; d = %f; e = %f; f = %f;\n",
							pParams->dsTextMatrix.a,
							pParams->dsTextMatrix.b,
							pParams->dsTextMatrix.c,
							pParams->dsTextMatrix.d,
							pParams->dsTextMatrix.e,
							pParams->dsTextMatrix.f);
					wprintf(L"\tLineMatrix   -> a = %f; b = %f; c = %f; d = %f; e = %f; f = %f;\n",
							pParams->dsLineMatrix.a,
							pParams->dsLineMatrix.b,
							pParams->dsLineMatrix.c,
							pParams->dsLineMatrix.d,
							pParams->dsLineMatrix.e,
							pParams->dsLineMatrix.f);
					#endif
				}
				break;
				case T_CONTENT_OP_BT:
				{
					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SPLITTING_WORDS) || defined(MYDEBUG_PRINT_DECODED_CONTENT_NUMSTACK)
					wprintf(L"ManageDecodeContent -> NUM STACK: nNumsStackTop = %d; nCTM_StackTop = %d\n\n", nNumsStackTop, pParams->nCTM_StackTop);
					#endif

					tempTextMatrixA.a = 1;
					tempTextMatrixA.b = 0;
					tempTextMatrixA.c = 0;
					tempTextMatrixA.d = 1;
					tempTextMatrixA.e = 0;
					tempTextMatrixA.f = 0;

					MultiplyTransMatrix(&tempTextMatrixA, &(pParams->dCTM_Stack[pParams->nCTM_StackTop]), &(pParams->dsTextMatrix));

					pParams->dsLineMatrix.a = pParams->dsTextMatrix.a;
					pParams->dsLineMatrix.b = pParams->dsTextMatrix.b;
					pParams->dsLineMatrix.c = pParams->dsTextMatrix.c;
					pParams->dsLineMatrix.d = pParams->dsTextMatrix.d;
					pParams->dsLineMatrix.e = pParams->dsTextMatrix.e;
					pParams->dsLineMatrix.f = pParams->dsTextMatrix.f;

					pParams->Tj = 0.0;

					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_POSITIONING_STRING_OPERATOR)
					wprintf(L"\nOPERATOR BT:\n");
					wprintf(L"\tTextState    -> Tc = %f; Tw = %f; Th = %f; Tl = %f; Tfs = %f; Trise = %f\n",
							pParams->dsTextState.Tc,
							pParams->dsTextState.Tw,
							pParams->dsTextState.Th,
							pParams->dsTextState.Tl,
							pParams->dsTextState.Tfs,
							pParams->dsTextState.Trise);
					wprintf(L"\tCTM          -> a = %f; b = %f; c = %f; d = %f; e = %f; f = %f;\n",
							pParams->dCTM_Stack[pParams->nCTM_StackTop].a,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].b,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].c,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].d,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].e,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].f);
					wprintf(L"\tTextMatrix   -> a = %f; b = %f; c = %f; d = %f; e = %f; f = %f;\n",
							pParams->dsTextMatrix.a,
							pParams->dsTextMatrix.b,
							pParams->dsTextMatrix.c,
							pParams->dsTextMatrix.d,
							pParams->dsTextMatrix.e,
							pParams->dsTextMatrix.f);
					wprintf(L"\tLineMatrix   -> a = %f; b = %f; c = %f; d = %f; e = %f; f = %f;\n",
							pParams->dsLineMatrix.a,
							pParams->dsLineMatrix.b,
							pParams->dsLineMatrix.c,
							pParams->dsLineMatrix.d,
							pParams->dsLineMatrix.e,
							pParams->dsLineMatrix.f);
					#endif
				}
				break;
				case T_CONTENT_OP_ET:
				{
					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SPLITTING_WORDS) || defined(MYDEBUG_PRINT_DECODED_CONTENT_NUMSTACK)
					wprintf(L"ManageDecodeContent -> NUM STACK: nNumsStackTop = %d; nCTM_StackTop = %d\n\n", nNumsStackTop, pParams->nCTM_StackTop);
					#endif

					pParams->dsLineMatrix.a = pParams->dsTextMatrix.a = 1;
					pParams->dsLineMatrix.b = pParams->dsTextMatrix.b = 0;
					pParams->dsLineMatrix.c = pParams->dsTextMatrix.c = 0;
					pParams->dsLineMatrix.d = pParams->dsTextMatrix.d = 1;
					pParams->dsLineMatrix.e = pParams->dsTextMatrix.e = 0;
					pParams->dsLineMatrix.f = pParams->dsTextMatrix.f = 0;

					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_POSITIONING_STRING_OPERATOR)
					wprintf(L"\nOPERATOR ET:\n");
					wprintf(L"\tTextState    -> Tc = %f; Tw = %f; Th = %f; Tl = %f; Tfs = %f; Trise = %f\n",
							pParams->dsTextState.Tc,
							pParams->dsTextState.Tw,
							pParams->dsTextState.Th,
							pParams->dsTextState.Tl,
							pParams->dsTextState.Tfs,
							pParams->dsTextState.Trise);
					wprintf(L"\tCTM          -> a = %f; b = %f; c = %f; d = %f; e = %f; f = %f;\n",
							pParams->dCTM_Stack[pParams->nCTM_StackTop].a,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].b,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].c,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].d,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].e,
							pParams->dCTM_Stack[pParams->nCTM_StackTop].f);
					wprintf(L"\tTextMatrix   -> a = %f; b = %f; c = %f; d = %f; e = %f; f = %f;\n",
							pParams->dsTextMatrix.a,
							pParams->dsTextMatrix.b,
							pParams->dsTextMatrix.c,
							pParams->dsTextMatrix.d,
							pParams->dsTextMatrix.e,
							pParams->dsTextMatrix.f);
					wprintf(L"\tLineMatrix   -> a = %f; b = %f; c = %f; d = %f; e = %f; f = %f;\n",
							pParams->dsLineMatrix.a,
							pParams->dsLineMatrix.b,
							pParams->dsLineMatrix.c,
							pParams->dsLineMatrix.d,
							pParams->dsLineMatrix.e,
							pParams->dsLineMatrix.f);
					#endif
				}
				break;
				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ManageContent_PrintStrings) || defined(MYDEBUG_PRINT_DECODED_CONTENT_TOKENS)
				case T_STRING:
				{
					wprintf(L"\tT_STRING -> <%s>\n\n", pParams->myToken.vString);
				}
				break;
				#endif
				default:
				{
					;
				}
				break;
			} // END switch

			if ( pParams->bCurrTokenIsOperator )
			{
				nNumsStackTop = -1;

				while ( nTJStackTop >= 0 )
				{
					free(TJStack[nTJStackTop].pEncodingString);
					TJStack[nTJStackTop].pEncodingString = NULL;
					free(TJStack[nTJStackTop].pUtf8String);
					TJStack[nTJStackTop].pUtf8String = NULL;

					free(TJStack[nTJStackTop].pRawBytes);
					TJStack[nTJStackTop].pRawBytes = NULL;
					TJStack[nTJStackTop].rawBytesLen = 0;

					nTJStackTop--;
				}
			}

			GetNextToken(pParams);

			while ( T_VOID_STRING == pParams->myToken.Type )
			{
				GetNextToken(pParams);
				if ( T_EOF == pParams->myToken.Type )
				{
					retValue = 0;
					goto uscita;
				}
			}
		}

		libera:

		if (pParams->pLastRawStringBytes != NULL)
		{
			free(pParams->pLastRawStringBytes);
			pParams->pLastRawStringBytes = NULL;
			pParams->nLastRawStringBytesLen = 0;
		}

		// POP
		if ( NULL != pParams->myStreamsStack[pParams->nStreamsStackTop].pszDecodedStream )
			free(pParams->myStreamsStack[pParams->nStreamsStackTop].pszDecodedStream);
		pParams->pMyBlockSrc = NULL;
		pParams->myStreamsStack[pParams->nStreamsStackTop].pszDecodedStream = NULL;
		pParams->nStreamsStackTop--;

		scopePop(&(pParams->pPagesArray[nPageNumber].myScopeHT_XObjRef));
		scopePop(&(pParams->pPagesArray[nPageNumber].myScopeHT_FontsRef));
		scopePop(&(pParams->pPagesArray[nPageNumber].myScopeHT_GsRef));

		mystringqueuelist_Free(&(pParams->CurrentContent.queueFilters));
		mydictionaryqueuelist_Free(&(pParams->CurrentContent.decodeParms));
		pParams->myDataDecodeParams.numFilter = 0;
		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ManageContent_FN)
		wprintf(L"AFTER STACK POP: pParams->nStreamsStackTop = %d\n", pParams->nStreamsStackTop);
		#endif


		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ManageContent_FN)
		wprintf(L"\n");
		#endif
	}

uscita:

	pParams->myBlock = pSavedMyBlock;
	pParams->nMyBlockSize = nSavedMyBlockSize;


	// In the event of unclosed markers, it restores and frees all the annihilated ActualText contexts.
	while (nMarkedContentStackTop >= 0)
	{
		ActualTextMarkedContentFrame *pFrame = &markedContentStack[nMarkedContentStackTop--];
		if (pFrame->bOverridesActualText)
		{
			free(pParams->pActualTextUnicode);
			pParams->pActualTextUnicode = pFrame->pPreviousUnicode;
			pParams->nActualTextUnicodeLen = pFrame->nPreviousUnicodeLen;
			pParams->nActualTextUnicodePos = pFrame->nPreviousUnicodePos;
			pParams->bActualTextActive = pFrame->bPreviousActive;
			pParams->bActualTextHasLastPosition = pFrame->bPreviousHasLastPosition;
			pParams->actualTextLastKey = pFrame->previousLastKey;
			pParams->actualTextLastData = pFrame->previousLastData;
		}
	}
	free(pParams->pActualTextUnicode);
	pParams->pActualTextUnicode = NULL;
	pParams->nActualTextUnicodeLen = 0;
	pParams->nActualTextUnicodePos = 0;
	pParams->bActualTextActive = 0;
	pParams->bActualTextHasLastPosition = 0;

	free(pActualTextRawBytes);
	pActualTextRawBytes = NULL;
	nActualTextRawBytesLen = 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_SPLITTING_WORDS) || defined(MYDEBUG_PRINT_DECODED_CONTENT_NUMSTACK)
	wprintf(L"\n\nManageDecodeContent -> END NUM STACK: nNumsStackTop = %d; nCTM_StackTop = %d\n\n\n", nNumsStackTop, pParams->nCTM_StackTop);
	#endif

	pParams->bReadingStringsFromDecodedStream = 0;

	pParams->bReadingActualTextValue = 0;

	if ( NULL != pszString )
	{
		free(pszString);
		pszString = NULL;
	}

	while ( pParams->nStreamsStackTop >= 0 )
	{
		if ( NULL != pParams->myStreamsStack[pParams->nStreamsStackTop].pszDecodedStream )
			free(pParams->myStreamsStack[pParams->nStreamsStackTop].pszDecodedStream);
		pParams->pMyBlockSrc = NULL;
		pParams->myStreamsStack[pParams->nStreamsStackTop].pszDecodedStream = NULL;

		pParams->nStreamsStackTop--;
	}

	if ( NULL != pParams->pCodeSpaceRangeArray )
	{
		free(pParams->pCodeSpaceRangeArray);
		pParams->pCodeSpaceRangeArray = NULL;
	}

	mystringqueuelist_Free(&(pParams->CurrentContent.queueFilters));
	mydictionaryqueuelist_Free(&(pParams->CurrentContent.decodeParms));
	pParams->myDataDecodeParams.numFilter = 0;

	pParams->bStreamState = 0;
	pParams->bStringIsDecoded = 0;
	pParams->myToken.Type = PrevType;

	return retValue;
}

// Normalizes the visual order of the vowels "prefixed" in
// some Indic scriptures: in Devanagari, Tamil and Bengalese, certain vowels
// sign VISIVAMENT on the left of the consonant, but in Unicode
// go LOGICAMENTS later. Some PDF generators (e.g. LuaLaTeX + HarfBuzz)
// emit the glyphs in visual order, so here we reverse the couple
// (vocal, consonant) in (consonant, vocal).
//
// Edit pParams->pText in place. It only works on Devanagari, Tamil, Bengalese.
//
static void NormalizeIndicVisualOrder(Params *pParams)
{
    if (pParams == NULL || pParams->pText == NULL) return;
    size_t len = pParams->TextLength;
    if (len < 2) return;

    size_t i = 0;
    while (i + 1 < len)
    {
        wchar_t c1 = pParams->pText[i];
        wchar_t c2 = pParams->pText[i + 1];
        int bNeedSwap = 0;
        int bPairContainsActualText = 0;

        if (pParams->pTextFromActualText != NULL)
        {
            bPairContainsActualText =
                pParams->pTextFromActualText[i] != 0 ||
                pParams->pTextFromActualText[i + 1] != 0;
        }

        // /ActualText is already in logical Unicode order.
        // Do not apply the visual-to-logical heuristic to a pair that
        // contains one of its characters.
        if (!bPairContainsActualText && c1 == 0x093F && c2 >= 0x0915 && c2 <= 0x0939)
			bNeedSwap = 1;
        else if (!bPairContainsActualText && (c1 == 0x0BC6 || c1 == 0x0BC7 || c1 == 0x0BC8) && c2 >= 0x0B95 && c2 <= 0x0BB9)
			bNeedSwap = 1;
        else if (!bPairContainsActualText && (c1 == 0x09BF || c1 == 0x09C7 || c1 == 0x09C8) && c2 >= 0x0995 && c2 <= 0x09B9)
			bNeedSwap = 1;

        if (bNeedSwap)
        {
            pParams->pText[i]     = c2;
            pParams->pText[i + 1] = c1;
            i += 2;
        }
        else
        {
            i++;
        }
    }
}

// Matra compound in Tamil and Kannada (standardization manual NFC).
// Edit pText in place.
static void ComposeTamilKannadaMatras(Params *pParams)
{
    if (pParams == NULL || pParams->pText == NULL) return;
    size_t len = pParams->TextLength;
    if (len < 2) return;

    size_t i = 0, out = 0;
    while (i < len)
    {
        wchar_t c1 = pParams->pText[i];
        wchar_t c2 = (i + 1 < len) ? pParams->pText[i + 1] : 0;
        wchar_t composed = 0;

        // Tamil
        if      (c1 == 0x0BC6 && c2 == 0x0BBE) composed = 0x0BCA;
        else if (c1 == 0x0BC7 && c2 == 0x0BBE) composed = 0x0BCB;
        else if (c1 == 0x0BC8 && c2 == 0x0BBE) composed = 0x0BCC;
        // Kannada
        else if (c1 == 0x0CBF && c2 == 0x0CD5) composed = 0x0CC0;
        else if (c1 == 0x0CC6 && c2 == 0x0CD5) composed = 0x0CC7;
        else if (c1 == 0x0CC6 && c2 == 0x0CD6) composed = 0x0CC8;
        else if (c1 == 0x0CCA && c2 == 0x0CD5) composed = 0x0CCB;

        if (composed)
        {
            pParams->pText[out++] = composed;
            i += 2;
        }
        else
        {
            pParams->pText[out++] = c1;
            i++;
        }
    }
    pParams->pText[out] = 0;
    pParams->TextLength = out;
}

// Removes spurious space between a Bengal virama (U+09CD) and consonant
// which follows. The Bengal virama has explicit form and in a joint
// should be attached to the consonant. Some PDFs (e.g. LuaLaTeX/HarfBuzz)
// separate it with a small gap that the spatial algorithm interprets
// erroneously as space.
// It acts ONLY on Bengalese: Tamil, Kannada, etc. use different viramas
// (U+0BCD, U+0CCD) and are not touched.
static void NormalizeBengaliSpuriousSpace(Params *pParams)
{
    if (pParams == NULL || pParams->pText == NULL) return;
    size_t len = pParams->TextLength;
    if (len < 3) return;

    size_t i = 0, out = 0;
    while (i < len)
    {
        wchar_t c1 = pParams->pText[i];
        if (c1 == 0x09CD && i + 2 < len &&
            pParams->pText[i + 1] == L' ' &&
            pParams->pText[i + 2] >= 0x0995 && pParams->pText[i + 2] <= 0x09B9)
        {
            // virama + space + Bengal consonant: remove the space
            pParams->pText[out++] = c1;
            i += 2;
        }
        else
        {
            pParams->pText[out++] = c1;
            i++;
        }
    }
    pParams->pText[out] = 0;
    pParams->TextLength = out;
}

// Returns 1 if the request concerns a single file.
// For --extracttextfrom the file is always single.
// For --path distinguishes a file from a directory via stat().
static int IsSingleFilePasswordRequest(Params *pParams)
{
    struct stat st;

    if (pParams == NULL)
        return 0;

    if (pParams->szFilePdf[0] != '\0')
        return 1;

    if (pParams->szPath[0] == '\0')
        return 0;

    if (stat(pParams->szPath, &st) != 0)
        return 0;

#if defined(_WIN64) || defined(_WIN32)
    return ((st.st_mode & _S_IFMT) != _S_IFDIR);
#else
    return !S_ISDIR(st.st_mode);
#endif
}

static int AuthenticateCurrentPdf(Params *pParams)
{
    static const unsigned char emptyPassword[] = "";

    PdfCryptoParams *cp;
    char password[4096];
    size_t passwordLength = 0;
    int bSingleFile;
    const char *error_msg = NULL;

    if (pParams == NULL || pParams->pCryptoParams == NULL)
        return 0;

    cp = pParams->pCryptoParams;
    bSingleFile = IsSingleFilePasswordRequest(pParams);

    // Do not repeat authentication if the document key has already been stored.
    if (cp->bUseProvidedFileKey && cp->lenFileKey > 0)
        return 1;

    // Authentication should not depend on a specific stream.
    cp->pInput = NULL;
    cp->lenInput = 0;

    // First attempt: empty user password.
    cp->pPassword = emptyPassword;
    cp->lenPassword = 0;
    cp->bPasswordSet = 1;

    if (PdfCryptoParams_Authenticate(cp))
        goto autenticazione_riuscita;

    // The empty password is not valid. Delete the reference.
    cp->pPassword = NULL;
    cp->lenPassword = 0;
    cp->bPasswordSet = 0;

    // If it is not a single file OR callback is not set (NULL),
    // we skip the file without asking the user anything.
    if (!bSingleFile || pParams->pOnUserPassword == NULL)
    {
        pParams->bSkipCurrentPdf = 1;
        ReportPasswordWarning(pParams, L"Non-empty user password: PDF ignored.");
        return 0;
    }

    // Single file And callback present: allows more attempts.
    for (;;)
    {
        // Call to the client function!
        // Note: If the client wants to cancel, return 0 or set out len to 0.
        if (!pParams->pOnUserPassword(pParams->pOnUserPasswordUser, pParams->szFileName, error_msg, password, sizeof(password), &passwordLength))
        {
            memset(password, 0, sizeof(password));
            ReportPasswordWarning(pParams, L"Password request cancelled.");
            return 0;
        }

        // If the client returns an empty password (e.g. the user pressed Enter)
        if (passwordLength == 0)
        {
            ReportPasswordWarning(pParams, L"Password request cancelled.");
            memset(password, 0, sizeof(password));
            return 0;
        }

        cp->pPassword = (const unsigned char *)password;
        cp->lenPassword = passwordLength;
        cp->bPasswordSet = 1;

        if (PdfCryptoParams_Authenticate(cp))
            goto autenticazione_riuscita;

        // If it fails, we prepare the error message for the next round
        cp->pPassword = NULL;
        cp->lenPassword = 0;
        cp->bPasswordSet = 0;
        memset(password, 0, sizeof(password));

        error_msg = "Invalid password. Try again.";
    }

autenticazione_riuscita:
    // Cleaning and parsing metadata Info (leave your existing code unchanged)
    cp->pPassword = NULL;
    cp->lenPassword = 0;
    cp->bPasswordSet = 0;
    memset(password, 0, sizeof(password));

    if (!pParams->bInfoObjectParsed && pParams->myPdfTrailer.Info.Number > 0)
    {
        uint32_t saved_nCurrentParsingObj       = pParams->nCurrentParsingObj;
        uint32_t saved_nCurrentObjNum           = pParams->nCurrentObjNum;
        uint32_t saved_nCurrentParsingLengthObj = pParams->nCurrentParsingLengthObj;
        int      saved_blockLen                 = pParams->blockLen;
        int      saved_blockCurPos              = pParams->blockCurPos;
        int      saved_nObjToParse              = pParams->nObjToParse;
        pfnReadNextChar saved_pReadNextChar     = pParams->pReadNextChar;

        ParseInfoObject(pParams, pParams->myPdfTrailer.Info.Number);
        pParams->bInfoObjectParsed = 1;

        pParams->nCurrentParsingObj       = saved_nCurrentParsingObj;
        pParams->nCurrentObjNum           = saved_nCurrentObjNum;
        pParams->nCurrentParsingLengthObj = saved_nCurrentParsingLengthObj;
        pParams->blockLen                 = saved_blockLen;
        pParams->blockCurPos              = saved_blockCurPos;
        pParams->nObjToParse              = saved_nObjToParse;
        pParams->pReadNextChar            = saved_pReadNextChar;
    }

    return 1;
}

int ManageContent(Params *pParams, int nPageNumber)
{
	int retValue = 1;

	MyContent_t myContent;
	MyContent_t *pContent;
	MyContentQueueItem_t* pContentItem;
	unsigned long int totalLengthFromPdf = 0;

	unsigned long int k;

	size_t DecodedStreamSize = 0;

	unsigned long int offsetEncodedStream = 0;

	unsigned char *pszDecodedStream = NULL;
	unsigned long int offsetDecodedStream = 0;

	unsigned char *pszDecodedStreamNew = NULL;

	unsigned long int bytesAllocatedForDecodedStreamOnStack = 0;

	int nTemp;

	#if !defined(MYDEBUG_PRINT_ALL) && !defined(MYDEBUG_PRINT_ON_ManageContent_PrintContent) && !defined(MYDEBUG_PRINT_ON_ManageContent_PrintContent_HEXCODECHAR)
	UNUSED(k);
	#endif

	#if !defined(MYDEBUG_PRINT_ALL) && !defined(MYDEBUG_PRINT_ON_ManageContent_FN)
	UNUSED(nPageNumber);
	#endif

	vlrbtInit(&(pParams->myRedBlackTree), VlRbtCompareFuncOrd, VlRbtOnTraverseFunc);

	for ( nTemp = 0; nTemp < STREAMS_STACK_SIZE; nTemp++ )
		pParams->myStreamsStack[nTemp].pszDecodedStream = NULL;

	pContentItem = pParams->pPagesArray[nPageNumber].queueContens.head;
	totalLengthFromPdf = 0;
	while ( NULL != pContentItem )
	{
		totalLengthFromPdf += pContentItem->myContent.LengthFromPdf;
		pContentItem = pContentItem->next;
	}

	if ( totalLengthFromPdf <= 0 )
		goto uscita;


	if ( pParams->isEncrypted )
	{
		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ManageContent_FN) || defined(MYDEBUG_PRINT_ON_PARSE_ENCRYPT_OBJ)
		wprintf(L"\n\nManageContent: AVVIO ParseEncryptObject -> pParams->myPdfTrailer.Encrypt.Number -> %d\n\n", pParams->myPdfTrailer.Encrypt.Number);
		#endif

		pParams->bOnParseEncryptObject = 1;
		if ( !ParseEncryptObject(pParams, pParams->myPdfTrailer.Encrypt.Number) )
		{
			snprintf(pParams->szError, 8192, "ERROR ManageDecodedContent ParseEncryptObject.\n");
			myShowErrorMessage(pParams, pParams->szError, 1);

			snprintf(pParams->szError, 8192, "\n***** HERE IS THE WRONG OBJECT:\n");
			myShowErrorMessage(pParams, pParams->szError, 1);

			{ if ( NULL != pParams->fpErrors ) PrintThisObject(pParams, pParams->myPdfTrailer.Encrypt.Number, 0, 0, pParams->fpErrors); }
			snprintf(pParams->szError, 8192, "\n***** END OF WRONG OBJECT:\n");
			myShowErrorMessage(pParams, pParams->szError, 1);
			retValue = 0;
			goto uscita;
		}
		pParams->bOnParseEncryptObject = 0;

		// Check the password before decrypting the page flows.
		if (!AuthenticateCurrentPdf(pParams))
		{
			retValue = 0;
			goto uscita;
		}
	}
	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ManageContent_FN) || defined(MYDEBUG_PRINT_ON_PARSE_ENCRYPT_OBJ)
	else
	{
		wprintf(L"\n\nManageContent: PDF NOT ENCRYPTED! EXITING!\n\n");
	}
	#endif

	pParams->nStreamsStackTop = 0;
	pParams->pMyBlockSrc = NULL;

	myContent.bExternalFile = 0;
	myContent.LengthFromPdf = 0;
	myContent.Offset = 0;
	mydictionaryqueuelist_Init(&(myContent.decodeParms), 1, 1);
	mystringqueuelist_Init(&(myContent.queueFilters));

	pContent = &myContent;

	if ( pParams->pPagesArray[nPageNumber].queueContens.count == 1 )
	{
		if ( mycontentqueuelist_Dequeue(&(pParams->pPagesArray[nPageNumber].queueContens), &myContent) )
		{
			pszDecodedStream = getDecodedStream(pParams, &DecodedStreamSize, pContent);
			if ( NULL == pszDecodedStream )
			{
				retValue = 0;
				goto uscita;
			}
			pParams->myStreamsStack[pParams->nStreamsStackTop].pszDecodedStream = pszDecodedStream;
			pszDecodedStream = NULL;
			offsetDecodedStream = DecodedStreamSize;
		}
	}
	else
	{
		DecodedStreamSize = ( totalLengthFromPdf * 4 ) + 65536;
		if ( DecodedStreamSize > 2097152 )
			DecodedStreamSize = 2097152;
		if ( DecodedStreamSize < totalLengthFromPdf )
			DecodedStreamSize = totalLengthFromPdf + 65536;

		pParams->myStreamsStack[pParams->nStreamsStackTop].pszDecodedStream = (unsigned char *)malloc( DecodedStreamSize );
		if ( NULL == pParams->myStreamsStack[pParams->nStreamsStackTop].pszDecodedStream )
		{
			snprintf(pParams->szError, 8192, "ERROR ManageContent: unable to allocate memory for pszDecodedStream on stack %d.\n", pParams->nStreamsStackTop);
			myShowErrorMessage(pParams, pParams->szError, 1);
			pParams->nStreamsStackTop--;
			retValue = 0;
			goto uscita;
		}

		bytesAllocatedForDecodedStreamOnStack = DecodedStreamSize;
		offsetEncodedStream = 0;

		while ( mycontentqueuelist_Dequeue(&(pParams->pPagesArray[nPageNumber].queueContens), &myContent) )
		{
			offsetEncodedStream += pContent->LengthFromPdf;

			if ( NULL != pszDecodedStream )
			{
				free(pszDecodedStream);
				pszDecodedStream = NULL;
			}

			pszDecodedStream = getDecodedStream(pParams, &DecodedStreamSize, pContent);
			if ( NULL == pszDecodedStream )
			{
				retValue = 0;
				goto uscita;
			}

			if ( DecodedStreamSize >= (bytesAllocatedForDecodedStreamOnStack - offsetDecodedStream) )
			{
				size_t needed = offsetDecodedStream + DecodedStreamSize + 1;
				while ( bytesAllocatedForDecodedStreamOnStack < needed )
				{
					bytesAllocatedForDecodedStreamOnStack *= 2;
				}

				pszDecodedStreamNew = (unsigned char*)realloc(pParams->myStreamsStack[pParams->nStreamsStackTop].pszDecodedStream, bytesAllocatedForDecodedStreamOnStack);
				if ( NULL == pszDecodedStreamNew )
				{
					snprintf(pParams->szError, 8192, "ERROR ManageContent: unable to reallocate %lu bytes to read the stream\n", bytesAllocatedForDecodedStreamOnStack);
					myShowErrorMessage(pParams, pParams->szError, 1);

					retValue = 0;
					goto uscita;
				}

				pParams->pMyBlockSrc = NULL;
				pParams->myStreamsStack[pParams->nStreamsStackTop].pszDecodedStream = pszDecodedStreamNew;
			}

			memcpy(pParams->myStreamsStack[pParams->nStreamsStackTop].pszDecodedStream + offsetDecodedStream, pszDecodedStream, DecodedStreamSize);
			offsetDecodedStream += DecodedStreamSize;

			free(pszDecodedStream);
			pszDecodedStream = NULL;
		}

		if ( pParams->myStreamsStack[pParams->nStreamsStackTop].pszDecodedStream != NULL )
		{
			pszDecodedStreamNew = (unsigned char*)realloc(pParams->myStreamsStack[pParams->nStreamsStackTop].pszDecodedStream, offsetDecodedStream + 1);
			if ( NULL != pszDecodedStreamNew )
				pParams->myStreamsStack[pParams->nStreamsStackTop].pszDecodedStream = pszDecodedStreamNew;
			pParams->myStreamsStack[pParams->nStreamsStackTop].pszDecodedStream[offsetDecodedStream] = '\0';
		}
	}

	pParams->myStreamsStack[pParams->nStreamsStackTop].DecodedStreamSize = offsetDecodedStream;
	pParams->myStreamsStack[pParams->nStreamsStackTop].blockLen = offsetDecodedStream;
	pParams->myStreamsStack[pParams->nStreamsStackTop].bStreamState = 1;
	pParams->myStreamsStack[pParams->nStreamsStackTop].bStringIsDecoded = 1;
	pParams->myStreamsStack[pParams->nStreamsStackTop].blockCurPos = 0;
	
	// PUSH END

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ManageContent_FN)
	wprintf(L"STREAM -> Length = %lu", totalLengthFromPdf);
	wprintf(L"\n");
	#endif

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ManageContent_PrintContent)
	wprintf(L"\n\nManageContent -> START OF DECODED STREAM AFTER myInflate: pParams->nStreamsStackTop = %d; blockLen = %d\n", pParams->nStreamsStackTop, pParams->myStreamsStack[pParams->nStreamsStackTop].blockLen);
	for ( k = 0; k < offsetDecodedStream; k++ )
	{
		if ( pParams->myStreamsStack[pParams->nStreamsStackTop].pszDecodedStream[k] == '\0' )
			wprintf(L"\\0");
		else
			wprintf(L"%c", pParams->myStreamsStack[pParams->nStreamsStackTop].pszDecodedStream[k]);
	}
	wprintf(L"ManageContent -> END OF DECODED STREAM AFTER myInflate. pParams->nStreamsStackTop = %d; blockLen = %d\n", pParams->nStreamsStackTop, pParams->myStreamsStack[pParams->nStreamsStackTop].blockLen);
	#endif

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ManageContent_PrintContent_HEXCODECHAR)
	wprintf(L"\n\nManageContent -> START OF DECODED STREAM AFTER myInflate(HEXCODECHAR):\n");
	for ( k = 0; k < offsetDecodedStream; k++ )
	{
		if ( pParams->myStreamsStack[pParams->nStreamsStackTop].pszDecodedStream[k] == '\0' )
			wprintf(L"<00>");
		else
			wprintf(L"<%X>", pParams->myStreamsStack[pParams->nStreamsStackTop].pszDecodedStream[k]);
	}
	wprintf(L"ManageContent -> END OF DECODED STREAM AFTER myInflate(HEXCODECHAR).\n\n");
	#endif

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ManageContent_FN)
	wprintf(L"END OF STREAM(Page %d)     *********************.\n", nPageNumber);
	#endif

	pParams->cLastChar = L' ';
	pParams->cLastCharEncoding = 0;

	pParams->myRedBlackTreeData.pCurrentNode = NULL;

	pParams->myRedBlackTreeKey.ord = 0;

	pParams->myRedBlackTreeData.pParams = pParams;
	
	if ( SORT_GLYPHS_BY_ROW == pParams->nSortGlyphs )
		vlrbtSetCompareFunc(&(pParams->myRedBlackTree), VlRbtCompareFuncRow);
	else
		vlrbtSetCompareFunc(&(pParams->myRedBlackTree), VlRbtCompareFuncOrd);

	vlrbtSetOnTraverseFunc(&(pParams->myRedBlackTree), VlRbtOnTraverseFunc);

	pParams->TextLength = 0;
	
	BidiReset(&(pParams->myBidi));
	
	retValue = ManageDecodedContentText(pParams, nPageNumber);

	while ( pParams->nStreamsStackTop >= 0 )
	{
		if ( NULL != pParams->myStreamsStack[pParams->nStreamsStackTop].pszDecodedStream )
		{
			free(pParams->myStreamsStack[pParams->nStreamsStackTop].pszDecodedStream);
			pParams->myStreamsStack[pParams->nStreamsStackTop].pszDecodedStream = NULL;
		}
		pParams->pMyBlockSrc = NULL;
		pParams->nStreamsStackTop--;
	}

	if ( retValue && pParams->myRedBlackTree.count > 0 )
	{
		int bPrint = 0;
		int bSearch = 0;

		int numChars = (pParams->myRedBlackTree.count * 2) + 64;

		pParams->pText = (wchar_t*)calloc((size_t)numChars + 1, sizeof(wchar_t));
		if ( NULL == pParams->pText )
		{
			snprintf(pParams->szError, 8192, "ERROR ManageContent: unable to allocate bytes for the text\n");
			myShowErrorMessage(pParams, pParams->szError, 1);
			retValue = 0;
			goto uscita;
		}

		pParams->pTextFromActualText = (unsigned char*)calloc((size_t)numChars + 1, sizeof(unsigned char));
		if ( NULL == pParams->pTextFromActualText )
		{
			snprintf(pParams->szError, 8192, "ERROR ManageContent: unable to allocate the ActualText origins buffer\n");
			myShowErrorMessage(pParams, pParams->szError, 1);
			retValue = 0;
			goto uscita;
		}

		vlrbtTraverseInOrder(&(pParams->myRedBlackTree));

		BidiEndLine(&(pParams->myBidi));

		NormalizeIndicVisualOrder(pParams);
		if (pParams->pTextFromActualText != NULL)
		{
			free(pParams->pTextFromActualText);
			pParams->pTextFromActualText = NULL;
		}
		ComposeTamilKannadaMatras(pParams);
		NormalizeBengaliSpuriousSpace(pParams);

        // reversal of RTL run per line
        ReverseRTLRunsInText(&(pParams->myBidi), pParams->pText);
        BidiReset(&(pParams->myBidi));

		if ( NULL != pParams->pfnPageText )
				bPrint = 1;
		if ( NULL != pParams->pfnWordFound && pParams->countWordsToSearch > 0 )
				bSearch = 1;

		ManageExtractedText(pParams, bPrint, bSearch);
	}

uscita:

	vlrbtFree(&(pParams->myRedBlackTree));

	if ( NULL != pParams->pText )
	{
		free(pParams->pText);
		pParams->pText = NULL;
	}
	if ( NULL != pParams->pTextFromActualText )
	{
		free(pParams->pTextFromActualText);
		pParams->pTextFromActualText = NULL;
	}

	if ( NULL != pszDecodedStream )
	{
		free(pszDecodedStream);
		pszDecodedStream = NULL;
	}

	while ( pParams->nStreamsStackTop >= 0 )
	{
		if ( NULL != pParams->myStreamsStack[pParams->nStreamsStackTop].pszDecodedStream )
			free(pParams->myStreamsStack[pParams->nStreamsStackTop].pszDecodedStream);
		pParams->pMyBlockSrc = NULL;
		pParams->myStreamsStack[pParams->nStreamsStackTop].pszDecodedStream = NULL;

		pParams->nStreamsStackTop--;
	}

	return retValue;
}

// ============================================================
// Helper for Bug C (CJK multi-character and single characters).
// Must be FIRST of ManageExtractedText and FOLLOW InsertWordIntoTst
// (or after parser.h was included, because the
// InsertWordIntoTst statement is in parser.h).
// ============================================================

// Inserts the current CJK run into the TST, temporarily switching
// pParams->pwszCurrentWord / idxCurrentWordChar with pwszAsianRun / *pIdxAsianRun.
// Needed because InsertWordIntoTst always reads pParams->pwszCurrentWord.
static void FlushAsianRunToTst(Params *pParams, wchar_t *pwszAsianRun, int *pIdxAsianRun)
{
    wchar_t *pSavedWord;
    int nSavedIdx;

    if ( NULL == pwszAsianRun || NULL == pIdxAsianRun )
        return;

    if ( *pIdxAsianRun <= 0 )
        return;

    pSavedWord = pParams->pwszCurrentWord;
    nSavedIdx  = pParams->idxCurrentWordChar;

    pwszAsianRun[*pIdxAsianRun] = L'\0';

    pParams->pwszCurrentWord   = pwszAsianRun;
    pParams->idxCurrentWordChar = *pIdxAsianRun;

    InsertWordIntoTst(pParams);

    pParams->pwszCurrentWord   = pSavedWord;
    pParams->idxCurrentWordChar = nSavedIdx;

    *pIdxAsianRun = 0;
    pwszAsianRun[0] = L'\0';
}

// Enters a single character in TST as a token.
// Save and restore pwszCurrentWord / idxCurrentWordChar status,
// because InsertWordIntoTst will clear them.
static void InsertSingleCharToTst(Params *pParams, wchar_t c)
{
    wchar_t *pSavedWord;
    int nSavedIdx;
    wchar_t wzSingle[2];

    pSavedWord = pParams->pwszCurrentWord;
    nSavedIdx  = pParams->idxCurrentWordChar;

    wzSingle[0] = c;
    wzSingle[1] = L'\0';

    pParams->pwszCurrentWord   = wzSingle;
    pParams->idxCurrentWordChar = 1;

    InsertWordIntoTst(pParams);

    pParams->pwszCurrentWord   = pSavedWord;
    pParams->idxCurrentWordChar = nSavedIdx;
}


int ManageExtractedText(Params *pParams, int bPrint, int bSearch)
{
    int retValue = 1;

    size_t k;
    wchar_t c;

    size_t searchInputLength = 0;
    size_t searchTextLength = 0;

    wchar_t *pSearchInput = NULL;
    wchar_t *pSearchText = NULL;

    MyUnicodeNFCStatus nfcStatus;

    // Buffer for current CJK run (Bug C).
    wchar_t *pwszAsianRun = NULL;
    int idxAsianRun = 0;

    pwszAsianRun = (wchar_t*)malloc(
        MAX_STRING_LENTGTH_IN_CONTENT_STREAM + sizeof(wchar_t)
    );

    if ( NULL == pwszAsianRun )
    {
        snprintf(
            pParams->szError,
            8192,
            "ERROR ManageExtractedText: unable to allocate memory for pwszAsianRun.\n"
        );

        myShowErrorMessage(pParams, pParams->szError, 1);
        retValue = 0;
        goto uscita;
    }
    pwszAsianRun[0] = L'\0';

    pParams->pwszCurrentWord = (wchar_t*)malloc(
        MAX_STRING_LENTGTH_IN_CONTENT_STREAM + sizeof(wchar_t)
    );

    if ( NULL == pParams->pwszCurrentWord )
    {
        snprintf(
            pParams->szError,
            8192,
            "ERROR ManageExtractedText: unable to allocate memory for pParams->pwszCurrentWord.\n"
        );

        myShowErrorMessage(pParams, pParams->szError, 1);
        retValue = 0;
        goto uscita;
    }

    pParams->pwszPreviousWord = (wchar_t*)malloc(
        MAX_STRING_LENTGTH_IN_CONTENT_STREAM + sizeof(wchar_t)
    );

    if ( NULL == pParams->pwszPreviousWord )
    {
        snprintf(
            pParams->szError,
            8192,
            "ERROR ManageExtractedText: unable to allocate memory for pParams->pwszPreviousWord.\n"
        );

        myShowErrorMessage(pParams, pParams->szError, 1);
        retValue = 0;
        goto uscita;
    }

    pParams->bStateSillab = 0;

    pParams->idxCurrentWordChar = 0;
    pParams->pwszCurrentWord[0] = L'\0';

    pParams->idxPreviousWordChar = 0;
    pParams->pwszPreviousWord[0] = L'\0';


    // ============================================================
    // 
    // Preparation of the text to index and normalize NFC.
    //
    // The original text pParams->pText is NOT changed.
    // ============================================================

    if ( bSearch )
    {
        size_t textLength;

        textLength = (size_t)pParams->TextLength;

        // Control against any overflow in size
        // of the allocation.

        if ( textLength > (((size_t)-1) / sizeof(wchar_t)) - 1 )
        {
            snprintf(
                pParams->szError,
                8192,
                "ERROR ManageExtractedText: text too large for NFC normalization.\n"
            );

            myShowErrorMessage(pParams, pParams->szError, 1);
            retValue = 0;
            goto uscita;
        }

        pSearchInput = (wchar_t*)malloc(
            (textLength + 1) * sizeof(wchar_t)
        );

        if ( NULL == pSearchInput )
        {
            snprintf(
                pParams->szError,
                8192,
                "ERROR ManageExtractedText: unable to allocate the temporary buffer for NFC normalization.\n"
            );

            myShowErrorMessage(pParams, pParams->szError, 1);
            retValue = 0;
            goto uscita;
        }

        // Copy the original text, discarding the same characters
        // which were already excluded from the previous function:
        //
        // U+FFFD
        // U+D800 - U+DFFF
        // U+001F

        for ( k = 0; k < textLength; k++ )
        {
            c = pParams->pText[k];

            if (
                c == 0xFFFD ||
                (c >= 0xD800 && c <= 0xDFFF) ||
                c == 0x001F
            )
            {
                continue;
            }

            pSearchInput[searchInputLength++] = c;
        }

        pSearchInput[searchInputLength] = L'\0';

        // Unicode NFC standardization.
        //
        // pSearchText is allocated by the NFC function.
        // Its length is returned to searchTextLength.

        nfcStatus = myUnicodeNFC_Normalize(pSearchInput, searchInputLength, &pSearchText, &searchTextLength);

        free(pSearchInput);
        pSearchInput = NULL;

        if ( MY_UNICODE_NFC_OK != nfcStatus )
        {
            snprintf( pParams->szError, 8192, "ERROR ManageExtractedText: NFC normalization failed: %s.\n", myUnicodeNFC_StatusString(nfcStatus) );
            myShowErrorMessage(pParams, pParams->szError, 1);
            retValue = 0;
            goto uscita;
        }
    }

    // ============================================================
    // 
    // Print original text.
    // We do not print pSearchText because it is normalized NFC.
    // Textual extraction must preserve behavior
    // previous.
    // ============================================================

    if ( bPrint )
    {
        // The final text is collected in a buffer and delivered to the callback (in UTF-8) all at once.
        size_t nOut = 0;
        wchar_t *pOut = (wchar_t*)malloc(sizeof(wchar_t) * (2 * (size_t)pParams->TextLength + 2));

        if ( NULL != pOut )
        {
            for ( k = 0; k < pParams->TextLength; k++ )
            {
                c = pParams->pText[k];

                // PULISHING CONTROL CHARACTERISTICS:
                // excludes all characters from 0x00 to 0x1F, MA preserves
                // \t (0x09), \n (0x0A) e \r (0x0D).
                if ( c < 0x0020 && c != 0x0009 && c != 0x000A && c != 0x000D )
                {
                    continue;
                }

                // It also excludes the control character of DEL (127) and invalid replacements.
                if (
                    c == 0xFFFD ||
                    (c >= 0xD800 && c <= 0xDFFF) ||
                    c == 0x007F
                )
                {
                    continue;
                }

                // FINAL OUTPUT FILTER: Cleans Unprintable Control Characters
                // and octal residues before writing on screen or on files, resetting regressions.
                if ( c < 32 && c != L'\n' && c != L'\r' && c != L'\t' )
                {
                    c = L' ';
                }

                // LETTERAL EXAPE FILTER (e.g. \030, \027)
                // state: 0 normal, 1 '\' encountered, 2 first digit, 3 second digit
                {
                    int bSkipWrite = 0;

                    if ( pParams->nOctalFilterState == 0 && c == L'\\' )
                    {
                        pParams->nOctalFilterState = 1;
                        bSkipWrite = 1; // Stop writing to see if it follows an octal number
                    }
                    else if ( pParams->nOctalFilterState == 1 )
                    {
                        if ( c >= L'0' && c <= L'7' ) pParams->nOctalFilterState = 2;
                        else { pParams->nOctalFilterState = 0; pOut[nOut++] = L'\\'; }
                    }
                    else if ( pParams->nOctalFilterState == 2 )
                    {
                        if ( c >= L'0' && c <= L'7' ) pParams->nOctalFilterState = 3;
                        else { pParams->nOctalFilterState = 0; pOut[nOut++] = L'\\'; pOut[nOut++] = L' '; }
                    }
                    else if ( pParams->nOctalFilterState == 3 )
                    {
                        pParams->nOctalFilterState = 0;
                        bSkipWrite = 1;
                        pOut[nOut++] = L' ';
                    }

                    if ( !bSkipWrite )
                        pOut[nOut++] = c;
                }
            }

            if ( NULL != pParams->pfnPageText )
            {
                size_t nUtf8Len = 0;
                char *pUtf8 = myWideToUtf8(pOut, nOut, &nUtf8Len);

                if ( NULL != pUtf8 )
                {
                    pParams->bPageTextEmitted = 1;
                    if ( pParams->pfnPageText(pParams->pPageTextUser, pParams->szFileName, pParams->nCurrentPage, pUtf8, nUtf8Len) )
                        pParams->bCancelRequested = 1;
                    free(pUtf8);
                }
            }

            free(pOut);
        }
    }

    // ============================================================
    // 
    // Normalized text indexing NFC.
    // ============================================================

    if ( bSearch )
    {
        for ( k = 0; k < searchTextLength; k++ )
        {
            c = pSearchText[k];

            // RECONDITIONAL ASIATIC VERTICAL SCRITTURE:
            // if we meet a head or an isolated space and be the
            // character before that later are Asian glyphs
            // (CJK), we skip the separator.
            if ( (c == L'\n' || c == L'\r' || c == L' ') && k > 0 && (k + 1) < searchTextLength )
            {
                wchar_t cPrev = pSearchText[k - 1];
                wchar_t cNext = pSearchText[k + 1];

                if ( IS_ASIAN_SCRIPT(cPrev) && IS_ASIAN_SCRIPT(cNext) )
                {
                    continue;
                }
            }

            c = towlower(c);

            // BUG C: flush of the CJK run before entering a branch
            // Not-CJK. Cover in one point the "Western" branches,
            // The final eelse.
            if ( !IS_ASIAN_SCRIPT(c) && idxAsianRun > 0 )
            {
                FlushAsianRunToTst(pParams, pwszAsianRun, &idxAsianRun);
            }

            // Round (U+0964) and double date (U+0965)
            // are word separators, not part of the word itself.
            // Devanagari, Bengalese and other scriptures use them as
            // equivalent of the stationary point.
            if ( c == 0x0964 || c == 0x0965 )
            {
                // Closes the current word (if not empty) and closes it
                // fits into TST. It doesn't accumulate the danda.

                pParams->pwszCurrentWord[pParams->idxCurrentWordChar] = L'\0';

                InsertWordIntoTst(pParams);
            }

            // ASIAN LOGIC (CJK): bigrams + single character + full run.
            else if ( IS_ASIAN_SCRIPT(c) )
            {
                // If there was a Western word accumulated
                // Previously, we save it first.

                if (
                    pParams->idxCurrentWordChar > 0 &&
                    !IS_ASIAN_SCRIPT(pParams->pwszCurrentWord[0])
                )
                {
                    pParams->pwszCurrentWord[pParams->idxCurrentWordChar] = L'\0';

                    InsertWordIntoTst(pParams);
                }

                // Bigram (existing behavior).
                if ( pParams->idxCurrentWordChar == 0 )
                {
                    pParams->pwszCurrentWord[pParams->idxCurrentWordChar++] = c;
                }
                else
                {
                    pParams->pwszCurrentWord[pParams->idxCurrentWordChar++] = c;

                    pParams->pwszCurrentWord[pParams->idxCurrentWordChar] = L'\0';

                    InsertWordIntoTst(pParams);

                    // Slides current character in position
                    // initial 0 to allow the next cycle
                    // to partner with him.
                    pParams->pwszCurrentWord[0] = c;

                    pParams->idxCurrentWordChar = 1;
                }

                // BUG C: It also emits the single character and accumulates
                // in the CJK run. InsertSingleCharToTst and FlushAsianRunToTst
                // save/restore pwszCurrentWord status, so
                // the carry-over (idx=1, pwsz[0]=c) remains valid for
                // next round.
                {
                    int nSavedIdx = pParams->idxCurrentWordChar;
                    wchar_t cSavedFirst = (nSavedIdx > 0) ? pParams->pwszCurrentWord[0] : L'\0';

                    InsertSingleCharToTst(pParams, c);

                    if ( idxAsianRun < MAX_STRING_LENTGTH_IN_CONTENT_STREAM )
                    {
                        pwszAsianRun[idxAsianRun++] = c;
                        pwszAsianRun[idxAsianRun] = L'\0';
                    }

                    pParams->idxCurrentWordChar = nSavedIdx;
                    if ( nSavedIdx > 0 )
                        pParams->pwszCurrentWord[0] = cSavedFirst;
                }
            }

            // OCCIDENTAL RAM / STANDARD
            // (Remove CJK/Thai languages from here)

            else if (
                 (c >= 0x0041 && c <= 0x007A) ||
                 (c >= 0x00C0 && c <= 0x00FF) ||
                 (c >= 0x0100 && c <= 0x017F) ||
                 (c >= 0x0180 && c <= 0x024F) ||
                 (c >= 0x0250 && c <= 0x02AF) ||
                 (c >= 0x1D00 && c <= 0x1DBF) ||
                 (c >= 0x1E00 && c <= 0x1EFF) ||
                 (c >= 0x2C60 && c <= 0x2C7F) ||
                 (c >= 0xA720 && c <= 0xA7FF) ||
                 (c >= 0xAB30 && c <= 0xAB7F) ||
                 (c >= 0xFB00 && c <= 0xFB06) ||
                 (c >= 0x0370 && c <= 0x03FF) ||
                 (c >= 0x1F00 && c <= 0x1FFF) ||
                 (c >= 0x0400 && c <= 0x04FF) ||
                 (c >= 0x0500 && c <= 0x052F) ||
                 (c >= 0x2DE0 && c <= 0x2DFF) ||
                 (c >= 0xA640 && c <= 0xA69F) ||
                 (c >= 0x1C80 && c <= 0x1C8F) ||
                 (c >= 0x0530 && c <= 0x058F) ||
                 (c >= 0x10A0 && c <= 0x10FF) ||
                 (c >= 0x1C90 && c <= 0x1CBF) ||
                 (c >= 0x2D00 && c <= 0x2D2F) ||
                 (c >= 0x02B0 && c <= 0x02FF) ||
                 (c >= 0xA700 && c <= 0xA71F) ||
                 (c >= 0x0300 && c <= 0x036F) ||
                 (c >= 0x1AB0 && c <= 0x1AFF) ||
                 (c >= 0x1DC0 && c <= 0x1DFF) ||
                 (c >= 0x20D0 && c <= 0x20FF) ||
                 (c >= 0xFE20 && c <= 0xFE2F) ||
                 (c >= 0x16A0 && c <= 0x16F0) ||
                 (c >= 0x1680 && c <= 0x169F) ||
                 (c >= 0x0590 && c <= 0x05FF) ||
                 (c >= 0xFB1D && c <= 0xFB4F) ||
                 (c >= 0x0600 && c <= 0x06FF) ||
                 (c >= 0x0750 && c <= 0x077F) ||
                 (c >= 0x08A0 && c <= 0x08FF) ||
                 (c >= 0xFB50 && c <= 0xFDFF) ||
                 (c >= 0xFE70 && c <= 0xFEFF) ||
                 (c >= 0x0700 && c <= 0x074F) ||
                 (c >= 0x0800 && c <= 0x083F) ||
                 (c >= 0x0840 && c <= 0x085F) ||
                 (c >= 0x0900 && c <= 0x097F) ||
                 (c >= 0x0980 && c <= 0x09FF) ||
                 (c >= 0x0A00 && c <= 0x0A7F) ||
                 (c >= 0x0A80 && c <= 0x0AFF) ||
                 (c >= 0x0B00 && c <= 0x0B7F) ||
                 (c >= 0x0B80 && c <= 0x0BFF) ||
                 (c >= 0x0C00 && c <= 0x0C7F) ||
                 (c >= 0x0C80 && c <= 0x0CFF) ||
                 (c >= 0x0D00 && c <= 0x0D7F) ||
                 (c >= 0x0780 && c <= 0x07BF) ||
                 (c >= 0x0D80 && c <= 0x0DFF) ||
                 (c >= 0x0F00 && c <= 0x0FFF) ||
                 (c >= 0x1800 && c <= 0x18AF) ||
                 (c >= 0x1900 && c <= 0x194F) ||
                 (c >= 0xABC0 && c <= 0xABFF) ||
                 (c >= 0x1C50 && c <= 0x1C7F) ||
                 (c >= 0x1C00 && c <= 0x1C4F) ||
                 (c >= 0xA880 && c <= 0xA8DF) ||
                 (c >= 0xA840 && c <= 0xA87F) ||
                 (c >= 0xA800 && c <= 0xA82F) ||
                 (c >= 0x0E00 && c <= 0x0E7F) ||   // Thai: full block (letters + digits)
                 (c >= 0x0E80 && c <= 0x0EFF) ||
                 (c >= 0x1000 && c <= 0x109F) ||
                 (c >= 0x1780 && c <= 0x17FF) ||
                 (c >= 0x1950 && c <= 0x197F) ||
                 (c >= 0x1980 && c <= 0x19DF) ||
                 (c >= 0x1A20 && c <= 0x1AAF) ||
                 (c >= 0xAA80 && c <= 0xAADF) ||
                 (c >= 0xA900 && c <= 0xA92F) ||
                 (c >= 0xAA00 && c <= 0xAA5F) ||
                 (c >= 0x1700 && c <= 0x171F) ||
                 (c >= 0x1720 && c <= 0x173F) ||
                 (c >= 0x1740 && c <= 0x175F) ||
                 (c >= 0x1760 && c <= 0x177F) ||
                 (c >= 0x1A00 && c <= 0x1A1F) ||
                 (c >= 0x1B00 && c <= 0x1B7F) ||
                 (c >= 0xA980 && c <= 0xA9DF) ||
                 (c >= 0xA930 && c <= 0xA95F) ||
                 (c >= 0x1BC0 && c <= 0x1BFF) ||
                 (c >= 0x1B80 && c <= 0x1BBF) ||
                 (c >= 0xF900 && c <= 0xFAFF) ||
                 (c >= 0x3190 && c <= 0x319F) ||
                 (c >= 0x2E80 && c <= 0x2FD5) ||
                 (c >= 0x31C0 && c <= 0x31EF) ||
                 (c >= 0x1200 && c <= 0x137F) ||
                 (c >= 0x2D30 && c <= 0x2D7F) ||
                 (c >= 0x07C7 && c <= 0x07FF) ||
                 (c >= 0xA500 && c <= 0xA63F) ||
                 (c >= 0xA6A0 && c <= 0xA6FF) ||
                 (c >= 0x13A0 && c <= 0x13FF) ||
                 (c >= 0xAB70 && c <= 0xABBF) ||
                 (c >= 0x1400 && c <= 0x167F) ||
                 (c >= 0x0030 && c <= 0x0039) ||
                 (c >= 0x0660 && c <= 0x0669) ||
                 (c >= 0x06F0 && c <= 0x06F9) ||
                 (c >= 0x0966 && c <= 0x096F) ||
                 (c >= 0x09E6 && c <= 0x09EF) ||
                 (c >= 0x0A66 && c <= 0x0A6F) ||
                 (c >= 0x0AE6 && c <= 0x0AEF) ||
                 (c >= 0x0B66 && c <= 0x0B6F) ||
                 (c >= 0x0BE6 && c <= 0x0BEF) ||
                 (c >= 0x0C66 && c <= 0x0C6F) ||
                 (c >= 0x0CE6 && c <= 0x0CEF) ||
                 (c >= 0x0D66 && c <= 0x0D6F) ||
                 (c >= 0x0ED0 && c <= 0x0ED9) ||
                 (c >= 0x1040 && c <= 0x1049) ||
                 (c >= 0xFF10 && c <= 0xFF19) ||   // fullwidth digits
                 (c >= 0x2800 && c <= 0x28FF)
               )
            {
                // If we suddenly pass from an Asian script
                // to a Westerner, we clear the index.

                if (
                    pParams->idxCurrentWordChar > 0 &&
                    IS_ASIAN_SCRIPT(pParams->pwszCurrentWord[0])
                )
                {
                    pParams->idxCurrentWordChar = 0;
                }

                pParams->pwszCurrentWord[pParams->idxCurrentWordChar++] = c;
            }

            // Syllabus management:
            // the hyphen separates the word between two lines.

            else if ( L'-' == c )
            {
                if ( pParams->idxCurrentWordChar > 0 )
                {
                    int nCopy;

                    // We cover the first part of the word
                    // syllable in pwszPreviousWord.

                    nCopy = 0;

                    while ( nCopy < pParams->idxCurrentWordChar )
                    {
                        pParams->pwszPreviousWord[nCopy] =
                            pParams->pwszCurrentWord[nCopy];

                        nCopy++;
                    }

                    pParams->pwszPreviousWord[nCopy] = L'\0';

                    pParams->idxPreviousWordChar = nCopy;

                    // Clear the current buffer.
                    // The continuation will be accumulated here.

                    pParams->idxCurrentWordChar = 0;
                    pParams->pwszCurrentWord[0] = L'\0';

                    pParams->bStateSillab = 1;
                }
            }

            else
            {
                pParams->pwszCurrentWord[pParams->idxCurrentWordChar] = L'\0';

                InsertWordIntoTst(pParams);
            }
        }
    }

    // BUG C: final flush of the CJK run, if the text ends with CJK.
    FlushAsianRunToTst(pParams, pwszAsianRun, &idxAsianRun);

    // We keep the call in the same logical position
    // of the original function.

    pParams->pwszCurrentWord[pParams->idxCurrentWordChar] = L'\0';

    InsertWordIntoTst(pParams);

uscita:

    // Release of temporary NFC buffers.

    if ( NULL != pSearchInput )
    {
        free(pSearchInput);
        pSearchInput = NULL;
    }

    if ( NULL != pSearchText )
    {
        free(pSearchText);
        pSearchText = NULL;
    }

    if ( NULL != pwszAsianRun )
    {
        free(pwszAsianRun);
        pwszAsianRun = NULL;
    }

    // Releasing buffers used for construction
    // words.

    if ( NULL != pParams->pwszCurrentWord )
    {
        free(pParams->pwszCurrentWord);
        pParams->pwszCurrentWord = NULL;
    }

    if ( NULL != pParams->pwszPreviousWord )
    {
        free(pParams->pwszPreviousWord);
        pParams->pwszPreviousWord = NULL;
    }

    return retValue;
}

int LoadFirstBlock(Params *pParams, int objNum, const char *pszFunctionName)
{
	pParams->pMyBlockSrc = NULL; // myBlock will be overwritten
	int retValue = 1;

	unsigned long int nBlockSize = pParams->nMyBlockSize;   // actual size of the buffer pParams->myBlock
	unsigned long int x = 0;

	unsigned char c = 0;

	char szTemp1[1024];
	size_t lenTemp1;

	char szTemp2[1024];
	size_t lenTemp2;

	uint32_t newStreamLength = 0;
	uint32_t blockOffset = 0;

	pParams->nCurrentParsingObj = (uint32_t)objNum;
	pParams->nCurrentObjNum = objNum;

	if ( pParams->bParsingFontObj )
	{
		if ( NULL != pParams->myObjsTable[objNum]->pszDirectFontResourceString )
		{
			pParams->pReadNextChar = ReadNextCharFromStmObjStream;

			if ( pParams->myObjsTable[objNum]->lenDirectFontResourceString >= nBlockSize )
			{
				for ( x = 2; nBlockSize <= pParams->myObjsTable[objNum]->lenDirectFontResourceString; x++ )
					nBlockSize += BLOCK_SIZE;

				if ( NULL != pParams->myBlock )
					free(pParams->myBlock);

				pParams->myBlock = (unsigned char *)malloc(sizeof(unsigned char) * nBlockSize);
				pParams->nMyBlockSize = ( NULL != pParams->myBlock ) ? nBlockSize : 0;
				if ( !(pParams->myBlock) )
				{
					snprintf(pParams->szError, 8192, "ERROR LoadFirstBlock(%s): malloc failed for pParams->myBlock.\n\n", pszFunctionName);
					myShowErrorMessage(pParams, pParams->szError, 1);
					retValue = 0;
					goto uscita;
				}
			}

			memcpy(pParams->myBlock, pParams->myObjsTable[objNum]->pszDirectFontResourceString, pParams->myObjsTable[objNum]->lenDirectFontResourceString + sizeof(unsigned char));

			pParams->blockLen = pParams->myObjsTable[objNum]->lenDirectFontResourceString;

			pParams->blockCurPos = 0;

			retValue = 1;
			goto uscita;
		}
	}
	else if ( pParams->bParsingGsObj )
	{
		if ( NULL != pParams->myObjsTable[objNum]->pszDirectGsResourceString )
		{
			pParams->pReadNextChar = ReadNextCharFromStmObjStream;

			if ( pParams->myObjsTable[objNum]->lenDirectGsResourceString >= nBlockSize )
			{
				for ( x = 2; nBlockSize <= pParams->myObjsTable[objNum]->lenDirectGsResourceString; x++ )
					nBlockSize += BLOCK_SIZE;

				if ( NULL != pParams->myBlock )
					free(pParams->myBlock);

				pParams->myBlock = (unsigned char *)malloc(sizeof(unsigned char) * nBlockSize);
				pParams->nMyBlockSize = ( NULL != pParams->myBlock ) ? nBlockSize : 0;
				if ( !(pParams->myBlock) )
				{
					snprintf(pParams->szError, 8192, "ERROR LoadFirstBlock(%s): malloc failed for pParams->myBlock.\n\n", pszFunctionName);
					myShowErrorMessage(pParams, pParams->szError, 1);
					retValue = 0;
					goto uscita;
				}
			}

			memcpy(pParams->myBlock, pParams->myObjsTable[objNum]->pszDirectGsResourceString, pParams->myObjsTable[objNum]->lenDirectGsResourceString + sizeof(unsigned char));

			pParams->blockLen = pParams->myObjsTable[objNum]->lenDirectGsResourceString;

			pParams->blockCurPos = 0;

			retValue = 1;
			goto uscita;
		}
	}

	if ( OBJ_TYPE_IN_USE == pParams->myObjsTable[objNum]->Obj.Type )
	{
		pParams->pReadNextChar = ReadNextChar;

		if ( fseek(pParams->fp, pParams->myObjsTable[objNum]->Obj.Offset - 1, SEEK_SET) )
		{
			snprintf(pParams->szError, 8192, "Error LoadFirstBlock(%s) fseek\n", pszFunctionName);
			myShowErrorMessage(pParams, pParams->szError, 1);
			retValue = 0;
			goto uscita;
		}

		pParams->blockLen = (pParams->pMyBlockSrc = NULL, fread(pParams->myBlock, 1, BLOCK_SIZE, pParams->fp));

		if ( pParams->blockLen < 3 )
		{
			snprintf(pParams->szError, 8192, "Error LoadFirstBlock(%s): wrong offset of object no. %d -> %d\n", pszFunctionName, objNum, pParams->myObjsTable[objNum]->Obj.Offset);
			myShowErrorMessage(pParams, pParams->szError, 1);
			retValue = 0;
			goto uscita;
		}

		pParams->blockCurPos = 0;

		c = pParams->myBlock[pParams->blockCurPos++];
		if ( (c != '\n' && c != '\r' && c != ' ' && c != '\t' && c != '\f' && c != '\b' && c != '\0') )
		{
			snprintf(pParams->szError, 8192, "Error LoadFirstBlock(%s): object no. %d; expected space, found '%c'\n", pszFunctionName, objNum, c);
			myShowErrorMessage(pParams, pParams->szError, 1);
			retValue = 0;
			goto uscita;
		}
	}
	else if ( OBJ_TYPE_STREAM == pParams->myObjsTable[objNum]->Obj.Type )
	{
		if ( NULL == pParams->myObjsTable[objNum]->Obj.pszDecodedStream )
		{
			snprintf(pParams->szError, 8192, "LoadFirstBlock(%s): obj n. %d ha pszDecodedStream NULL.\n", pszFunctionName, objNum);
			myShowErrorMessage(pParams, pParams->szError, 1);
			retValue = 0;
			goto uscita;
		}

		pParams->pReadNextChar = ReadNextCharFromStmObjStream;

		newStreamLength = 0;

		snprintf(szTemp1, 1024, "%d 0 obj\n", pParams->myObjsTable[objNum]->Obj.Number);
		lenTemp1 = strnlen(szTemp1, 1024);

		newStreamLength += lenTemp1;

		newStreamLength += pParams->myObjsTable[objNum]->Obj.StreamLength;

		snprintf(szTemp2, 1024, "\nendobj\n");
		lenTemp2 = strnlen(szTemp2, 1024);

		newStreamLength += lenTemp2;

		if ( newStreamLength >= nBlockSize )
		{
			for ( x = 2; nBlockSize <= newStreamLength; x++ )
				nBlockSize += BLOCK_SIZE;

			if ( NULL != pParams->myBlock )
				free(pParams->myBlock);

			pParams->myBlock = (unsigned char *)malloc(sizeof(unsigned char) * nBlockSize);
			pParams->nMyBlockSize = ( NULL != pParams->myBlock ) ? nBlockSize : 0;
			if ( !(pParams->myBlock) )
			{
				snprintf(pParams->szError, 8192, "ERROR LoadFirstBlock(%s): malloc failed for pParams->myBlock.\n\n", pszFunctionName);
				myShowErrorMessage(pParams, pParams->szError, 1);
				retValue = 0;
				goto uscita;
			}
		}

		blockOffset = 0;

		memcpy(pParams->myBlock, szTemp1, lenTemp1);
		blockOffset += lenTemp1;

		memcpy(pParams->myBlock + blockOffset, pParams->myObjsTable[objNum]->Obj.pszDecodedStream, pParams->myObjsTable[objNum]->Obj.StreamLength);
		blockOffset += pParams->myObjsTable[objNum]->Obj.StreamLength;

		memcpy(pParams->myBlock + blockOffset, szTemp2, lenTemp2);
		blockOffset += lenTemp2;

		pParams->blockLen = blockOffset;

		pParams->blockCurPos = 0;
	}
	else
	{
		pParams->pReadNextChar = ReadNextChar;

		snprintf(pParams->szError, 8192, "ERROR LoadFirstBlock(%s): INVALID OBJ TYPE.\n\n", pszFunctionName);
		myShowErrorMessage(pParams, pParams->szError, 1);
		retValue = 0;
		goto uscita;
	}

uscita:

	return retValue;
}

void myTreeTraversePostOrderLeafOnly(Tree *head, Params *pParams)
{
	Tree *pCurrNode = head;
	int x;

	if ( NULL != head->firstchild )
	{
		pCurrNode = head->firstchild;
		while ( NULL != pCurrNode )
		{
			myTreeTraversePostOrderLeafOnly(pCurrNode, pParams);
			pCurrNode = pCurrNode->sibling;
		}
	}
	else
	{
		pParams->nCurrentPageNum++;

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseObject_FN) || defined(MYDEBUG_PRINT_ON_myTreeTraversePostOrderLeafOnly_FN)
		wprintf(L"pParams->nCurrentPageNum = %d <> numObjNumber = %d <> numObjParent = %d; ", pParams->nCurrentPageNum, head->numObjNumber, head->numObjParent);
		#endif

		pParams->pPagesArray[pParams->nCurrentPageNum].numObjContent = head->nCurrentNumPageObjContent;
		pParams->pPagesArray[pParams->nCurrentPageNum].bContentIsPresent = head->bCurrentContentIsPresent;

		while ( myintqueuelist_Dequeue(&(pParams->myObjsTable[head->numObjNumber]->queueContentsObjRefs), &(pParams->nTemp)) )
		{
			myintqueuelist_Enqueue(&(pParams->pPagesArray[pParams->nCurrentPageNum].queueContentsObjRefs), pParams->nTemp);
		}

		if ( !(head->bCurrentPageHasDirectResources) && (-1 == head->nCurrentPageResources)  )   // The page inherits Resources from one of its relatives.
		{
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseObject_FN) || defined(MYDEBUG_PRINT_ON_myTreeTraversePostOrderLeafOnly_FN)
			wprintf(L"Page %d inherits Resources from one of its parents.\n", pParams->nCurrentPageNum);
			#endif
			x = head->numObjParent;
			while ( x > 0 )
			{
				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseObject_FN)
				wprintf(L"\tParent -> %d\n", x);
				#endif

				while ( myobjreflist_Dequeue(&(pParams->myObjsTable[x]->myXObjRefList), pParams->szTemp, &(pParams->nTemp)) )
				{
					scopeInsert(&(pParams->pPagesArray[pParams->nCurrentPageNum].myScopeHT_XObjRef), (void*)(pParams->szTemp), strnlen(pParams->szTemp, 4096) + sizeof(char), (void*)&(pParams->nTemp), sizeof(pParams->nTemp), 0);

					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseObject_FN)
					if ( pParams->myObjsTable[x]->myXObjRefList.count <= 0 )
						scopeTraverse(&(pParams->pPagesArray[pParams->nCurrentPageNum].myScopeHT_XObjRef), myOnScopeTraverse, 0);
					#endif
				}

				while ( myobjreflist_Dequeue(&(pParams->myObjsTable[x]->myFontsRefList), pParams->szTemp, &(pParams->nTemp)) )
				{
					scopeInsert(&(pParams->pPagesArray[pParams->nCurrentPageNum].myScopeHT_FontsRef), (void*)(pParams->szTemp), strnlen(pParams->szTemp, 4096) + sizeof(char), (void*)&(pParams->nTemp), sizeof(pParams->nTemp), 0);

					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseObject_FN)
					if ( pParams->myObjsTable[x]->myFontsRefList.count <= 0 )
						scopeTraverse(&(pParams->pPagesArray[pParams->nCurrentPageNum].myScopeHT_FontsRef), myOnScopeTraverse, 0);
					#endif
				}

				while ( myobjreflist_Dequeue(&(pParams->myObjsTable[x]->myGsRefList), pParams->szTemp, &(pParams->nTemp)) )
				{
					scopeInsert(&(pParams->pPagesArray[pParams->nCurrentPageNum].myScopeHT_GsRef), (void*)(pParams->szTemp), strnlen(pParams->szTemp, 4096) + sizeof(char), (void*)&(pParams->nTemp), sizeof(pParams->nTemp), 0);

					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseObject_FN)
					if ( pParams->myObjsTable[x]->myGsRefList.count <= 0 )
						scopeTraverse(&(pParams->pPagesArray[pParams->nCurrentPageNum].myScopeHT_GsRef), myOnScopeTraverse, 0);
					#endif
				}

				x = pParams->myObjsTable[x]->Obj.numObjParent;
				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseObject_FN)
				wprintf(L"\n");
				#endif
			}
		}
		else if ( !(head->bCurrentPageHasDirectResources) && (0 == head->nCurrentPageResources)  ) // The page has no references to Resources.
		{
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseObject_FN) || defined(MYDEBUG_PRINT_ON_myTreeTraversePostOrderLeafOnly_FN)
			wprintf(L"Page %d has no references to Resources.\n", pParams->nCurrentPageNum);
			#endif
		}
		else if ( !(head->bCurrentPageHasDirectResources) && head->nCurrentPageResources > 0 )   // An entire > 0 refers to the number of Resources object.
		{
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseObject_FN) || defined(MYDEBUG_PRINT_ON_myTreeTraversePostOrderLeafOnly_FN)
			wprintf(L"Page %d has an indirect Resources object.\n", pParams->nCurrentPageNum);
			#endif

			while ( myobjreflist_Dequeue(&(pParams->myObjsTable[head->numObjNumber]->myXObjRefList), pParams->szTemp, &(pParams->nTemp)) )
			{
				scopeInsert(&(pParams->pPagesArray[pParams->nCurrentPageNum].myScopeHT_XObjRef), (void*)(pParams->szTemp), strnlen(pParams->szTemp, 4096)  + sizeof(char), (void*)&(pParams->nTemp), sizeof(pParams->nTemp), 0);
			}

			while ( myobjreflist_Dequeue(&(pParams->myObjsTable[head->numObjNumber]->myFontsRefList), pParams->szTemp, &(pParams->nTemp)) )
			{
				scopeInsert(&(pParams->pPagesArray[pParams->nCurrentPageNum].myScopeHT_FontsRef), (void*)(pParams->szTemp), strnlen(pParams->szTemp, 4096)  + sizeof(char), (void*)&(pParams->nTemp), sizeof(pParams->nTemp), 0);
			}

			while ( myobjreflist_Dequeue(&(pParams->myObjsTable[head->numObjNumber]->myGsRefList), pParams->szTemp, &(pParams->nTemp)) )
			{
				scopeInsert(&(pParams->pPagesArray[pParams->nCurrentPageNum].myScopeHT_GsRef), (void*)(pParams->szTemp), strnlen(pParams->szTemp, 4096)  + sizeof(char), (void*)&(pParams->nTemp), sizeof(pParams->nTemp), 0);
			}

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseObject_FN) || defined(MYDEBUG_PRINT_ON_myTreeTraversePostOrderLeafOnly_FN)
			scopeTraverse(&(pParams->pPagesArray[pParams->nCurrentPageNum].myScopeHT_XObjRef), myOnScopeTraverse, 0);
			scopeTraverse(&(pParams->pPagesArray[pParams->nCurrentPageNum].myScopeHT_FontsRef), myOnScopeTraverse, 0);
			scopeTraverse(&(pParams->pPagesArray[pParams->nCurrentPageNum].myScopeHT_GsRef), myOnScopeTraverse, 0);
			#endif
		}

		if ( head->bCurrentPageHasDirectResources  )   // The page has a direct Resources object.
		{
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseObject_FN) || defined(MYDEBUG_PRINT_ON_myTreeTraversePostOrderLeafOnly_FN)
			wprintf(L"Page %d has a direct Resources object.\n", pParams->nCurrentPageNum);
			#endif

			while ( myobjreflist_Dequeue(&(pParams->myObjsTable[head->numObjNumber]->myXObjRefList), pParams->szTemp, &(pParams->nTemp)) )
			{
				scopeInsert(&(pParams->pPagesArray[pParams->nCurrentPageNum].myScopeHT_XObjRef), (void*)(pParams->szTemp), strnlen(pParams->szTemp, 4096) + sizeof(char), (void*)&(pParams->nTemp), sizeof(pParams->nTemp), 0);
			}

			while ( myobjreflist_Dequeue(&(pParams->myObjsTable[head->numObjNumber]->myFontsRefList), pParams->szTemp, &(pParams->nTemp)) )
			{
				scopeInsert(&(pParams->pPagesArray[pParams->nCurrentPageNum].myScopeHT_FontsRef), (void*)(pParams->szTemp), strnlen(pParams->szTemp, 4096) + sizeof(char), (void*)&(pParams->nTemp), sizeof(pParams->nTemp), 0);
			}

			while ( myobjreflist_Dequeue(&(pParams->myObjsTable[head->numObjNumber]->myGsRefList), pParams->szTemp, &(pParams->nTemp)) )
			{
				scopeInsert(&(pParams->pPagesArray[pParams->nCurrentPageNum].myScopeHT_GsRef), (void*)(pParams->szTemp), strnlen(pParams->szTemp, 4096) + sizeof(char), (void*)&(pParams->nTemp), sizeof(pParams->nTemp), 0);
			}

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseObject_FN) || defined(MYDEBUG_PRINT_ON_myTreeTraversePostOrderLeafOnly_FN)
			scopeTraverse(&(pParams->pPagesArray[pParams->nCurrentPageNum].myScopeHT_XObjRef), myOnScopeTraverse, 0);
			scopeTraverse(&(pParams->pPagesArray[pParams->nCurrentPageNum].myScopeHT_FontsRef), myOnScopeTraverse, 0);
			scopeTraverse(&(pParams->pPagesArray[pParams->nCurrentPageNum].myScopeHT_GsRef), myOnScopeTraverse, 0);
			#endif
		}

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseObject_FN) || defined(MYDEBUG_PRINT_ON_myTreeTraversePostOrderLeafOnly_FN)
		wprintf(L"\n");
		#endif
	}
}

// Reads the object objNum (either in plain text or compressed within an object stream) and, if it is an array
// of indirect references ("N G obj [ a 0 R b 0 R ... ] endobj"), copies them into *ppRefs (which must be freed using free()).
// Returns 1 if the object is an array, 0 if it is not (for example, a stream), and -1 if it is a
// malformed array or one that is too large for the initial block read.
static int GetIndirectArrayRefs(Params *pParams, int objNum, int **ppRefs, int *pnRefs)
{
	const unsigned char *p;
	const unsigned char *pEnd;
	int nCap;
	int *pRefs;
	int nRefs = 0;
	int nNum;
	int nGen;

	*ppRefs = NULL;
	*pnRefs = 0;

	if ( objNum < 1 || (uint32_t)objNum >= pParams->nObjsTableSizeFromPrescanFile )
		return 0;

	pParams->nObjToParse = objNum;

	if ( !LoadFirstBlock(pParams, objNum, "GetIndirectArrayRefs") )
		return 0;

	p = pParams->myBlock;
	pEnd = pParams->myBlock + pParams->blockLen;

	#define SKIP_WS() while ( p < pEnd && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t' || *p == '\f' || *p == '\b' || *p == '\0') ) p++
	#define SKIP_INT(n) { if ( p >= pEnd || *p < '0' || *p > '9' ) return -1; n = 0; while ( p < pEnd && *p >= '0' && *p <= '9' ) { if ( n < 100000000 ) n = n * 10 + (*p - '0'); p++; } }

	// "N G obj"
	SKIP_WS();
	if ( p >= pEnd || *p < '0' || *p > '9' )
		return 0;
	SKIP_INT(nNum);
	SKIP_WS();
	if ( p >= pEnd || *p < '0' || *p > '9' )
		return 0;
	SKIP_INT(nGen);
	SKIP_WS();
	if ( pEnd - p < 3 || p[0] != 'o' || p[1] != 'b' || p[2] != 'j' )
		return 0;
	p += 3;
	SKIP_WS();

	if ( p >= pEnd || *p != '[' )
		return 0;
	p++;

	nCap = (int)(pEnd - p) / 4 + 1;
	pRefs = (int*)malloc(sizeof(int) * (size_t)nCap);
	if ( NULL == pRefs )
		return -1;

	for ( ;; )
	{
		SKIP_WS();
		if ( p >= pEnd )
		{
			free(pRefs);
			return -1;
		}
		if ( ']' == *p )
			break;

		if ( nRefs >= nCap )
		{
			free(pRefs);
			return -1;
		}

		if ( *p < '0' || *p > '9' )
		{
			free(pRefs);
			return -1;
		}
		SKIP_INT(nNum);   // The first figure has already been verified above: the macro's 'return' does not trigger.
		SKIP_WS();
		if ( p >= pEnd || *p < '0' || *p > '9' )
		{
			free(pRefs);
			return -1;
		}
		SKIP_INT(nGen);
		SKIP_WS();
		if ( p >= pEnd || 'R' != *p )
		{
			free(pRefs);
			return -1;
		}
		p++;

		pRefs[nRefs++] = nNum;
	}

	#undef SKIP_WS
	#undef SKIP_INT

	*ppRefs = pRefs;
	*pnRefs = nRefs;

	return 1;
}

// Processes an entry from /Contents: either a content stream or an indirect array of streams
// (including nested arrays), which are expanded in the order in which they appear.
// Returns 1 if successful; otherwise, returns 0, with *pnFailedObj set to the object that caused the failure.
static int ParseContentsEntry(Params *pParams, int objNum, int nDepth, int *pnFailedObj)
{
	int *pRefs = NULL;
	int nRefs = 0;
	int nRet;
	int i;

	if ( nDepth < 8 )
	{
		nRet = GetIndirectArrayRefs(pParams, objNum, &pRefs, &nRefs);
		if ( 1 == nRet )
		{
			for ( i = 0; i < nRefs; i++ )
			{
				if ( !ParseContentsEntry(pParams, pRefs[i], nDepth + 1, pnFailedObj) )
				{
					free(pRefs);
					return 0;
				}
			}
			free(pRefs);
			return 1;
		}
		else if ( nRet < 0 )
		{
			*pnFailedObj = objNum;
			return 0;
		}
	}

	if ( !ParseStreamObject(pParams, objNum) )
	{
		*pnFailedObj = objNum;
		return 0;
	}

	return 1;
}

// ---------------------------------------------------------------------------------------------
// Searches for the requested words within the index (TST) of the current page and provides notification via pfnWordFound.
//   - Whole word (default): the callback receives the searched word.
//   - Prefix / Suffix / Contained: the callback receives each matching word found in the text (only once
//     per page, even if multiple searched words match the same word). Index entries are
//     in lowercase and NFC-normalized, just like the searched words.
//   - Searched words containing CJK characters are always treated as "whole words"; the CJK index
//     is already composed of individual characters and character pairs.
// ---------------------------------------------------------------------------------------------
static int OnPartialMatchWord(const wchar_t *pwszWord, void *pUser)
{
	PartialMatchCtx *m = (PartialMatchCtx*)pUser;
	size_t wordLen = wcslen(pwszWord);
	int bMatch = 0;
	char *pUtf8Word;

	switch ( m->nMode )
	{
		case VLCPDF_MATCH_PREFIX:
			bMatch = ( wordLen >= m->patLen && 0 == wcsncmp(pwszWord, m->pwszPattern, m->patLen) );
			break;
		case VLCPDF_MATCH_SUFFIX:
			bMatch = ( wordLen >= m->patLen && 0 == wcscmp(pwszWord + (wordLen - m->patLen), m->pwszPattern) );
			break;
		case VLCPDF_MATCH_CONTAINS:
			bMatch = ( NULL != wcsstr(pwszWord, m->pwszPattern) );
			break;
		default:
			break;
	}

	if ( !bMatch )
		return 0;

	// Already notified for this page (searched for via another term)?
	if ( tstSearchRecursive(m->pReported->pRoot, pwszWord, NULL, NULL) )
		return 0;
	{
		tnode_t *pNewRoot = tstInsertRecursive(m->pReported->pRoot, pwszWord, NULL, 0, NULL);
		if ( NULL != pNewRoot )
			m->pReported->pRoot = pNewRoot;
	}

	pUtf8Word = myWideToUtf8(pwszWord, wordLen, NULL);
	if ( NULL == pUtf8Word )
		return 0;

	if ( m->pParams->pfnWordFound(m->pParams->pWordFoundUser, m->pParams->szFileName, m->nPage, pUtf8Word) )
		m->pParams->bCancelRequested = 1;

	free(pUtf8Word);

	return m->pParams->bCancelRequested ? 1 : 0;
}

static int HasAsianChar(const wchar_t *pwsz)
{
	for ( ; L'\0' != *pwsz; pwsz++ )
	{
		if ( IS_ASIAN_SCRIPT(towlower(*pwsz)) )
			return 1;
	}
	return 0;
}

static void ReportFoundWords(Params *pParams, int nPage)
{
	int idxWord;
	TernarySearchTree_t reported;

	if ( NULL == pParams->pfnWordFound || pParams->countWordsToSearch <= 0 )
		return;

	tstInit(&reported);

	for ( idxWord = 0; idxWord < pParams->countWordsToSearch && !pParams->bCancelRequested; idxWord++ )
	{
		const wchar_t *pwszPattern = pParams->pWordsToSearchArray[idxWord];

		if ( VLCPDF_MATCH_WORD == pParams->nMatchMode || HasAsianChar(pwszPattern) )
		{
			if ( tstSearchRecursive(pParams->myTST.pRoot, pwszPattern, NULL, NULL) )
			{
				char *pUtf8Word = myWideToUtf8(pwszPattern, wcslen(pwszPattern), NULL);

				if ( NULL != pUtf8Word )
				{
					if ( pParams->pfnWordFound(pParams->pWordFoundUser, pParams->szFileName, nPage, pUtf8Word) )
						pParams->bCancelRequested = 1;
					free(pUtf8Word);
				}
			}
		}
		else
		{
			PartialMatchCtx ctx;

			ctx.pParams = pParams;
			ctx.nPage = nPage;
			ctx.pwszPattern = pwszPattern;
			ctx.patLen = wcslen(pwszPattern);
			ctx.nMode = pParams->nMatchMode;
			ctx.pReported = &reported;

			if ( VLCPDF_MATCH_PREFIX == pParams->nMatchMode )
				tstEnumPrefixWords(pParams->myTST.pRoot, pwszPattern, OnPartialMatchWord, &ctx);
			else
				tstEnumWords(pParams->myTST.pRoot, OnPartialMatchWord, &ctx);
		}
	}

	if ( NULL != reported.pRoot )
		tstFreeRecursive(&reported, reported.pRoot);
}


int ParseObject(Params *pParams, int objNum)
{
	int retValue = 1;
	int nInt;
	int numObjQueueContent;

	int nFromPage;
	int nToPage;
	int nMiddlePage;
	int nCountPagesToParse;
	int nCountHalfPages;

	int count;

	#if !defined(MYDEBUG_PRINT_ALL) && !defined(MYDEBUG_PRINT_TST)
	UNUSED(count);
	#endif

	if ( objNum < 1 || objNum >= pParams->myPdfTrailer.Size )
	{
		retValue = 0;
		snprintf(pParams->szError, 8192, "Error ParseObject: invalid objNum -> %d\n", objNum);
		myShowErrorMessage(pParams, pParams->szError, 1);
		goto uscita;
	}

	pParams->bPrePageTreeExit = 0;

	pParams->nCurrentParsingLengthObj = 0;
	pParams->nCurrentParsingObj = (uint32_t)objNum;
	pParams->nCurrentObjNum = objNum;

	pParams->nObjToParse = objNum;
	pParams->nCurrentObjNum = 0;

	pParams->nCountPageFound = 0;

	pParams->pReadNextChar = ReadNextChar;

	if ( !LoadFirstBlock(pParams, objNum, "ParseObject") )
	{
		retValue = 0;
		goto uscita;
	}

	mynumstacklist_Init( &(pParams->myNumStack) );
	pParams->ObjPageTreeRoot.Number = 0;
	pParams->ObjPageTreeRoot.Generation = 0;

	myintqueuelist_Init( &(pParams->myPagesQueue) );
	myintqueuelist_Init(&(pParams->myPageLeafQueue));

	GetNextToken(pParams);

	pParams->nDictionaryType = DICTIONARY_TYPE_GENERIC;

	if ( !obj(pParams) )
	{
		retValue = 0;
		goto uscita;
	}

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseObject_FN)
	wprintf(L"PDF VERSION FROM CATALOG = %s\n", pParams->szPdfVersionFromCatalog);
	wprintf(L"\nHERE IS THE PAGE TREE ROOT: Number -> %d, Generation -> %d\n", pParams->ObjPageTreeRoot.Number, pParams->ObjPageTreeRoot.Generation);
	#endif

	mynumstacklist_Free( &(pParams->myNumStack) );

	myobjreflist_Free(&(pParams->myXObjRefList));
	myobjreflist_Free(&(pParams->myFontsRefList));
	myobjreflist_Free(&(pParams->myGsRefList));

	pParams->eCurrentObjType = OBJ_TYPE_GENERIC;

	pParams->nDictionaryType = DICTIONARY_TYPE_GENERIC;

	if ( !ParseNextObject(pParams, pParams->ObjPageTreeRoot.Number) )
	{
		snprintf(pParams->szError, 8192, "ERROR!!! ParseNextObject\n");
		myShowErrorMessage(pParams, pParams->szError, 1);
		retValue = 0;
		goto uscita;
	}

	pParams->pPagesTree = treeNewNode(pParams->ObjPageTreeRoot.Number, 0); // ROOT
	if ( NULL == pParams->pPagesTree )
	{
		retValue = 0;
		snprintf(pParams->szError, 8192, "Error ParseObject: treeNewNode failed for pParams->pPagesTree ROOT NODE.\n");
		myShowErrorMessage(pParams, pParams->szError, 1);
		goto uscita;
	}
	pParams->myObjsTable[pParams->ObjPageTreeRoot.Number]->Obj.pTreeNode = pParams->pPagesTree;

	pParams->myObjsTable[pParams->nCurrentObjNum]->Obj.numObjParent = pParams->nCurrentPageParent;
	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseObject_FN)
	wprintf(L"ROOT PAGES PARSING -> pParams->myObjsTable[%d]->numObjParent = %d\n", pParams->nCurrentObjNum, pParams->myObjsTable[pParams->nCurrentObjNum]->Obj.genObjParent);
	#endif

	if ( -1 == pParams->nCurrentPageResources  )   // The page inherits Resources from one of its relatives.
	{
		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseObject_FN)
		wprintf(L"ROOT node(obj num: %d) has no references to Resources.\n", pParams->nCurrentObjNum);
		#endif
	}
	else if ( 0 == pParams->nCurrentPageResources  ) // The page has no references to Resources.
	{
		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseObject_FN)
		wprintf(L"ROOT node(obj num: %d) has no references to Resources\n", pParams->nCurrentObjNum);
		#endif
	}
	else if ( pParams->nCurrentPageResources > 0 )   // An entire > 0 indicating reference to the number of Resources object.
	{
		if ( !ParseDictionaryObject(pParams, pParams->nCurrentPageResources) )
		{
			snprintf(pParams->szError, 8192, "ERROR ParseObject ROOT -> ParseDictionaryObject\n");
			myShowErrorMessage(pParams, pParams->szError, 1);
		}

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseObject_FN)
		wprintf(L"ROOT node(obj num: %d) has an indirect Resources object.\n", pParams->nCurrentObjNum);
		wprintf(L"PAGETREE PAGES(ROOT NODE %d) PARSING -> pParams->nCurrentPageResources = %d 0 R\n", pParams->nCurrentObjNum, pParams->nCurrentPageResources);
		#endif

		while ( myobjreflist_Dequeue(&(pParams->myXObjRefList), pParams->szTemp, &(pParams->nTemp)) )
		{
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseObject_FN)
			wprintf(L"\tKey = '%s' -> XObjectRef = %d 0 R\n", pParams->szTemp, pParams->nTemp);
			#endif
			myobjreflist_Enqueue( &(pParams->myObjsTable[1]->myXObjRefList), pParams->szTemp, pParams->nTemp );
		}

		while ( myobjreflist_Dequeue(&(pParams->myFontsRefList), pParams->szTemp, &(pParams->nTemp)) )
		{
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseObject_FN)
			wprintf(L"\tKey = '%s' -> FontsObjectRef = %d 0 R\n", pParams->szTemp, pParams->nTemp);
			#endif
			myobjreflist_Enqueue( &(pParams->myObjsTable[1]->myFontsRefList), pParams->szTemp, pParams->nTemp );
		}

		while ( myobjreflist_Dequeue(&(pParams->myGsRefList), pParams->szTemp, &(pParams->nTemp)) )
		{
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseObject_FN)
			wprintf(L"\tKey = '%s' -> GsObjectRef = %d 0 R\n", pParams->szTemp, pParams->nTemp);
			#endif
			myobjreflist_Enqueue( &(pParams->myObjsTable[1]->myGsRefList), pParams->szTemp, pParams->nTemp );
		}
	}

	if ( pParams->bCurrentPageHasDirectResources  )   // The page has a direct Resources object.
	{
		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseObject_FN)
		wprintf(L"ROOT node(obj num: %d) has a direct Resources object.\n", pParams->nCurrentObjNum);
		#endif
		while ( myobjreflist_Dequeue(&(pParams->myXObjRefList), pParams->szTemp, &(pParams->nTemp)) )
		{
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseObject_FN)
			wprintf(L"\tKey = '%s' -> XObjectRef = %d 0 R\n", pParams->szTemp, pParams->nTemp);
			#endif
			myobjreflist_Enqueue( &(pParams->myObjsTable[1]->myXObjRefList), pParams->szTemp, pParams->nTemp );
		}

		while ( myobjreflist_Dequeue(&(pParams->myFontsRefList), pParams->szTemp, &(pParams->nTemp)) )
		{
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseObject_FN)
			wprintf(L"\tKey = '%s' -> FontsObjectRef = %d 0 R\n", pParams->szTemp, pParams->nTemp);
			#endif
			myobjreflist_Enqueue( &(pParams->myObjsTable[1]->myFontsRefList), pParams->szTemp, pParams->nTemp );
		}

		while ( myobjreflist_Dequeue(&(pParams->myGsRefList), pParams->szTemp, &(pParams->nTemp)) )
		{
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseObject_FN)
			wprintf(L"\tKey = '%s' -> GsObjectRef = %d 0 R\n", pParams->szTemp, pParams->nTemp);
			#endif
			myobjreflist_Enqueue( &(pParams->myObjsTable[1]->myGsRefList), pParams->szTemp, pParams->nTemp );
		}
	}

	myobjreflist_Free(&(pParams->myXObjRefList));
	myobjreflist_Free(&(pParams->myFontsRefList));
	myobjreflist_Free(&(pParams->myGsRefList));

	if ( pParams->nCountPagesFromPdf > 0 )
	{
		Tree *pParentNode = NULL;
		Tree *pFirstChildNode = NULL;
		Tree *pSiblingNode = NULL;

		pParams->pPagesArray = (Page*)malloc(sizeof(Page) * (pParams->nCountPagesFromPdf + 1));
		if ( NULL == pParams->pPagesArray )
		{
			snprintf(pParams->szError, 8192, "ERROR!!! ParseObject. Unable to allocate memory for the pages array for %d pages\n", pParams->nCountPagesFromPdf);
			myShowErrorMessage(pParams, pParams->szError, 1);
			retValue = 0;
			goto uscita;
		}

		pParams->pPagesArray[0].numObjNumber = 0;
		pParams->pPagesArray[0].numObjContent = 0;

		myintqueuelist_Init(&(pParams->pPagesArray[0].queueContentsObjRefs));
		mycontentqueuelist_Init(&(pParams->pPagesArray[0].queueContens));

		for ( nInt = 1; nInt <= pParams->nCountPagesFromPdf; nInt++ )
		{
			pParams->pPagesArray[nInt].numObjNumber = 0;
			pParams->pPagesArray[nInt].numObjContent = 0;
			myintqueuelist_Init(&(pParams->pPagesArray[nInt].queueContentsObjRefs));
			mycontentqueuelist_Init(&(pParams->pPagesArray[nInt].queueContens));
			scopeInit(&(pParams->pPagesArray[nInt].myScopeHT_XObjRef));
			scopeInit(&(pParams->pPagesArray[nInt].myScopeHT_FontsRef));
			scopeInit(&(pParams->pPagesArray[nInt].myScopeHT_GsRef));
		}

		while ( myintqueuelist_Dequeue(&(pParams->myPagesQueue), &nInt) )
		{
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseObject_FN)
			wprintf(L"\n\nDEQUEUE Here ---> '%d'\n", nInt);
			#endif

			myobjreflist_Free(&(pParams->myXObjRefList));
			myobjreflist_Free(&(pParams->myFontsRefList));
			myobjreflist_Free(&(pParams->myGsRefList));

			pParams->pReadNextChar = ReadNextChar;

			pParams->eCurrentObjType = OBJ_TYPE_GENERIC;
			if ( !ParseNextObject(pParams, nInt) )
			{
				snprintf(pParams->szError, 8192, "ERROR!!! ParseNextObject 2\n");
				myShowErrorMessage(pParams, pParams->szError, 1);
				retValue = 0;
				goto uscita;
			}



			pParentNode = pParams->myObjsTable[pParams->nCurrentPageParent]->Obj.pTreeNode;
			if ( NULL == pParentNode )
			{
				snprintf(pParams->szError, 8192, "ERROR!!! ParseObject: pParentNode is NULL! -> pParams->nCurrentPageParent = %d\n", pParams->nCurrentPageParent);
				myShowErrorMessage(pParams, pParams->szError, 1);
				retValue = 0;
				goto uscita;
			}
			pFirstChildNode = pParentNode->firstchild;
			if ( NULL == pFirstChildNode )
			{
				pParentNode->firstchild = treeNewNode(nInt, pParams->nCurrentPageParent);
				if ( NULL == pParentNode->firstchild )
				{
					retValue = 0;
					snprintf(pParams->szError, 8192, "Error ParseObject: treeNewNode failed for pParentNode->firstchild NODE FIRST CHILD %d.\n", nInt);
					myShowErrorMessage(pParams, pParams->szError, 1);
					goto uscita;
				}

				pParentNode->firstchild->bCurrentPageHasDirectResources = pParams->bCurrentPageHasDirectResources;
				pParentNode->firstchild->nCurrentPageResources = pParams->nCurrentPageResources;

				pParentNode->firstchild->nCurrentNumPageObjContent = pParams->nCurrentNumPageObjContent;
				pParentNode->firstchild->bCurrentContentIsPresent = pParams->bCurrentContentIsPresent;

				pParams->myObjsTable[pParams->nCurrentObjNum]->Obj.pTreeNode = pParentNode->firstchild;
			}
			else
			{
				pSiblingNode = pFirstChildNode->sibling;
				if ( NULL != pSiblingNode )
				{
					while ( pSiblingNode->sibling )
						pSiblingNode = pSiblingNode->sibling;

					pSiblingNode->sibling = treeNewNode(nInt, pParams->nCurrentPageParent);
					if ( NULL == pSiblingNode->sibling )
					{
						retValue = 0;
						snprintf(pParams->szError, 8192, "Error ParseObject: treeNewNode failed for pSiblingNode->sibling NODE SIBLING %d.\n", nInt);
						myShowErrorMessage(pParams, pParams->szError, 1);
						goto uscita;
					}

					pSiblingNode->sibling->bCurrentPageHasDirectResources = pParams->bCurrentPageHasDirectResources;
					pSiblingNode->sibling->nCurrentPageResources = pParams->nCurrentPageResources;

					pSiblingNode->sibling->nCurrentNumPageObjContent = pParams->nCurrentNumPageObjContent;
					pSiblingNode->sibling->bCurrentContentIsPresent = pParams->bCurrentContentIsPresent;

					pParams->myObjsTable[pParams->nCurrentObjNum]->Obj.pTreeNode = pSiblingNode->sibling;
				}
				else
				{
					pFirstChildNode->sibling = treeNewNode(nInt, pParams->nCurrentPageParent);
					if ( NULL == pFirstChildNode->sibling )
					{
						retValue = 0;
						snprintf(pParams->szError, 8192, "Error ParseObject: treeNewNode failed for pFirstChildNode->sibling NODE SIBLING %d.\n", nInt);
						myShowErrorMessage(pParams, pParams->szError, 1);
						goto uscita;
					}

					pFirstChildNode->sibling->bCurrentPageHasDirectResources = pParams->bCurrentPageHasDirectResources;
					pFirstChildNode->sibling->nCurrentPageResources = pParams->nCurrentPageResources;

					pFirstChildNode->sibling->nCurrentNumPageObjContent = pParams->nCurrentNumPageObjContent;
					pFirstChildNode->sibling->bCurrentContentIsPresent = pParams->bCurrentContentIsPresent;

					pParams->myObjsTable[pParams->nCurrentObjNum]->Obj.pTreeNode = pFirstChildNode->sibling;
				}
			}



			pParams->myObjsTable[pParams->nCurrentObjNum]->Obj.numObjParent = pParams->nCurrentPageParent;
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseObject_FN)
			wprintf(L"PAGETREE PAGES PARSING -> (obj num: %d) pParams->nCurrentPageParent = %d\n", pParams->nCurrentObjNum, pParams->nCurrentPageParent);
			#endif

			if ( !(pParams->bCurrentPageHasDirectResources) && (-1 == pParams->nCurrentPageResources)  )   // The page(or the inner node) inherits Resources from one of its relatives.
			{
				if ( OBJ_TYPE_PAGES == pParams->eCurrentObjType )
				{
					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseObject_FN)
					wprintf(L"Node(obj num: %d) inherits Resources from one of its parents.\n", pParams->nCurrentObjNum);
					#endif
				}
			}
			else if ( !(pParams->bCurrentPageHasDirectResources) && (0 == pParams->nCurrentPageResources)  ) // The page(or the internal node) has no references to Resources.
			{
				if ( OBJ_TYPE_PAGES == pParams->eCurrentObjType )
				{
					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseObject_FN)
					wprintf(L"Node(obj num: %d) has no references to Resources\n", pParams->nCurrentObjNum);
					#endif
				}
			}
			else if ( !(pParams->bCurrentPageHasDirectResources) && pParams->nCurrentPageResources > 0 )   // An entire > 0 refers to the number of Resources object.
			{
				if ( OBJ_TYPE_PAGES == pParams->eCurrentObjType )
				{
					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseObject_FN)
					wprintf(L"Node(obj num: %d) has an indirect Resources object.\n", pParams->nCurrentObjNum);
					wprintf(L"PAGETREE PAGES(NODE %d) PARSING -> pParams->nCurrentPageResources = %d 0 R\n", pParams->nCurrentObjNum, pParams->nCurrentPageResources);
					#endif

					while ( myobjreflist_Dequeue(&(pParams->myXObjRefList), pParams->szTemp, &(pParams->nTemp)) )
					{
						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseObject_FN)
						wprintf(L"\tKey = '%s' -> XObjectRef = %d 0 R\n", pParams->szTemp, pParams->nTemp);
						#endif
						myobjreflist_Enqueue( &(pParams->myObjsTable[pParams->nCurrentObjNum]->myXObjRefList), pParams->szTemp, pParams->nTemp );
					}

					while ( myobjreflist_Dequeue(&(pParams->myFontsRefList), pParams->szTemp, &(pParams->nTemp)) )
					{
						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseObject_FN)
						wprintf(L"\tKey = '%s' -> FontsObjectRef = %d 0 R\n", pParams->szTemp, pParams->nTemp);
						#endif
						myobjreflist_Enqueue( &(pParams->myObjsTable[pParams->nCurrentObjNum]->myFontsRefList), pParams->szTemp, pParams->nTemp );
					}

					while ( myobjreflist_Dequeue(&(pParams->myGsRefList), pParams->szTemp, &(pParams->nTemp)) )
					{
						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseObject_FN)
						wprintf(L"\tKey = '%s' -> GsObjectRef = %d 0 R\n", pParams->szTemp, pParams->nTemp);
						#endif
						myobjreflist_Enqueue( &(pParams->myObjsTable[pParams->nCurrentObjNum]->myGsRefList), pParams->szTemp, pParams->nTemp );
					}
				}
			}

			if ( pParams->bCurrentPageHasDirectResources  )   // The page(or the inner node) has a direct Resources object.
			{
				if ( OBJ_TYPE_PAGES == pParams->eCurrentObjType )
				{
					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseObject_FN)
					wprintf(L"Node(obj num: %d) has a direct Resources object.\n", pParams->nCurrentObjNum);
					#endif
					while ( myobjreflist_Dequeue(&(pParams->myXObjRefList), pParams->szTemp, &(pParams->nTemp)) )
					{
						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseObject_FN)
						wprintf(L"\tKey = '%s' -> XObjectRef = %d 0 R\n", pParams->szTemp, pParams->nTemp);
						#endif
						myobjreflist_Enqueue( &(pParams->myObjsTable[pParams->nCurrentObjNum]->myXObjRefList), pParams->szTemp, pParams->nTemp );
					}

					while ( myobjreflist_Dequeue(&(pParams->myFontsRefList), pParams->szTemp, &(pParams->nTemp)) )
					{
						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseObject_FN)
						wprintf(L"\tKey = '%s' -> FontsObjectRef = %d 0 R\n", pParams->szTemp, pParams->nTemp);
						#endif
						myobjreflist_Enqueue( &(pParams->myObjsTable[pParams->nCurrentObjNum]->myFontsRefList), pParams->szTemp, pParams->nTemp );
					}

					while ( myobjreflist_Dequeue(&(pParams->myGsRefList), pParams->szTemp, &(pParams->nTemp)) )
					{
						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseObject_FN)
						wprintf(L"\tKey = '%s' -> GsObjectRef = %d 0 R\n", pParams->szTemp, pParams->nTemp);
						#endif
						myobjreflist_Enqueue( &(pParams->myObjsTable[pParams->nCurrentObjNum]->myGsRefList), pParams->szTemp, pParams->nTemp );
					}
				}
			}

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseObject_FN)
			wprintf(L"\n");
			#endif

			myobjreflist_Free(&(pParams->myXObjRefList));
			myobjreflist_Free(&(pParams->myFontsRefList));
			myobjreflist_Free(&(pParams->myGsRefList));
		}

		pParams->nCurrentPageNum = 0;

		myTreeTraversePostOrderLeafOnly(pParams->pPagesTree, pParams);

		pParams->nCountPageFound = pParams->nCurrentPageNum;

		myobjreflist_Free(&(pParams->myXObjRefList));
		myobjreflist_Free(&(pParams->myFontsRefList));
		myobjreflist_Free(&(pParams->myGsRefList));
	}



	nMiddlePage = 0;

	if ( pParams->fromPage <= 0 )
		nFromPage = 1;
	else
		nFromPage = pParams->fromPage;

	if ( pParams->toPage <= 0 )
		nToPage = pParams->nCountPageFound;
	else
		nToPage = pParams->toPage;

	if ( nToPage > pParams->nCountPageFound )
		nToPage = pParams->nCountPageFound;

	nCountPagesToParse = nToPage - nFromPage;

	// Half of the requested range (absolute page numbers). Previously, this was only calculated if nToPage
	// coincided with the last page of the file, and it did not take nFromPage into account;
	// consequently, if -t=N was less than the last page, the value remained 0, and the loop
	// would stop immediately at the first page where no text had yet been found (resulting in no output).
	
	nMiddlePage = nFromPage + (nCountPagesToParse / 2);

	nCountHalfPages = pParams->nCountPageFound / 2;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ReadTrailer_FN) || defined(MYDEBUG_PRINT_COUNT_CONTENT_TYPE)
	wprintf(L"\n");
	#endif
	for ( nInt = nFromPage; nInt <= nToPage; nInt++ )
	{
		if ( pParams->bCancelRequested )
			break;

		pParams->nCurrentPageNum = nInt;

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ReadTrailer_FN) || defined(MYDEBUG_PRINT_COUNT_CONTENT_TYPE)
		wprintf(L"ParseObject: pParams->nCurrentPageNum = %d; nMiddlePage = %d\n", pParams->nCurrentPageNum, nMiddlePage);
		#endif

		if ( !(pParams->bPdfHasText) && (nCountPagesToParse > nCountHalfPages) && (nInt > nMiddlePage) )
		{
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ReadTrailer_FN) || defined(MYDEBUG_PRINT_COUNT_CONTENT_TYPE)
			wprintf(L"\n\nParseObject: The first %d pages in the range %d-%d do not contain text. Stop parsing file.\n\n", ((nToPage - nFromPage) / 2) + 1, nFromPage, nToPage);
			#endif

			goto uscita;
		}

		pParams->pCurrentEncodingArray = &(pParams->aSTD_CharSet[0]);

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseObject_FN)
		wprintf(L"PAGE %d -> Obj Number = %d\n", nInt, pParams->pPagesArray[nInt].numObjNumber);
		#endif

		if ( pParams->pPagesArray[nInt].queueContentsObjRefs.count <= 0 )
		{
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseObject_FN)
			wprintf(L"\t****************************\n");
			wprintf(L"\tBLANK PAGE\n");
			wprintf(L"\t****************************\n\n");
			#endif
			continue;
		}

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseObject_FN)
		wprintf(L"\tContents -> { ");
		#endif

		while ( myintqueuelist_Dequeue(&(pParams->pPagesArray[nInt].queueContentsObjRefs), &numObjQueueContent) )
		{
			int nFailedContentObj = numObjQueueContent;

			if ( !ParseContentsEntry(pParams, numObjQueueContent, 0, &nFailedContentObj) )
			{
				numObjQueueContent = nFailedContentObj;

				snprintf(pParams->szError, 8192, "ERROR ParseStreamObject streamobj number %d\n", numObjQueueContent);
				myShowErrorMessage(pParams, pParams->szError, 1);

				snprintf(pParams->szError, 8192, "START OF DUMP OF THE FAILED OBJECT:\n");
				myShowErrorMessage(pParams, pParams->szError, 1);

				{ if ( NULL != pParams->fpErrors ) PrintThisObject(pParams, numObjQueueContent, 0, 0, pParams->fpErrors); }
				snprintf(pParams->szError, 8192, "END OF DUMP OF THE FAILED OBJECT.\n");
				myShowErrorMessage(pParams, pParams->szError, 1);

				retValue = 0;
				goto uscita;
			}
		}

		if ( NULL != pParams->myTST.pRoot )
			tstFreeRecursive(&(pParams->myTST), pParams->myTST.pRoot);
		tstInit(&(pParams->myTST));

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseObject_FN) || defined(MYDEBUG_PRINT_ON_ManageContent_FN) || defined(MYDEBUG_PRINT_ON_ManageContent_PrintPageNum)
		wprintf(L"\nPAGINA %d ------------------------------------------------------------------------------------------------------------------\n", nInt);
		#endif

		pParams->nCurrentPage = nInt;
		pParams->bPageTextEmitted = 0;

		if ( NULL != pParams->pfnPageStart )
			pParams->pfnPageStart(pParams->pPageStartUser, pParams->szFileName, nInt);

		ManageContent(pParams, nInt);

		// Page with no text: the callback is still called (with empty text).
		if ( NULL != pParams->pfnPageText && !pParams->bPageTextEmitted )
		{
			pParams->bPageTextEmitted = 1;
			if ( pParams->pfnPageText(pParams->pPageTextUser, pParams->szFileName, nInt, "", 0) )
				pParams->bCancelRequested = 1;
		}

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseObject_FN)
		wprintf(L"}\n\n");
		#endif

		myintqueuelist_Free(&(pParams->pPagesArray[nInt].queueContentsObjRefs));
		mycontentqueuelist_Free(&(pParams->pPagesArray[nInt].queueContens));
		scopeFree(&(pParams->pPagesArray[nInt].myScopeHT_XObjRef));
		scopeFree(&(pParams->pPagesArray[nInt].myScopeHT_FontsRef));
		scopeFree(&(pParams->pPagesArray[nInt].myScopeHT_GsRef));


		#if defined(MYDEBUG_PRINT_ALL) || ( defined(MYDEBUG_PRINT_TST) && defined(VLCPDFTOOLS_USE_TST) )
		wprintf(L"\nTERNARY SEARCH TREE (Page %d) -> TRAVERSE START\n", nInt);
		count = tstTraverseRecursive(pParams->myTST.pRoot, OnTraverseTST, 0);
		wprintf(L"\nTERNARY SEARCH TREE (Page %d) -> TRAVERSE END\n", nInt);
		wprintf(L"TERNARY SEARCH TREE (Page %d) -> TRAVERSE COUNT = %u\n", nInt, count);
		#endif

		ReportFoundWords(pParams, nInt);
	}

uscita:

	mynumstacklist_Free( &(pParams->myNumStack) );

	for ( nInt = 1; nInt <= pParams->nCountPagesFromPdf; nInt++ )
	{
		myintqueuelist_Free(&(pParams->pPagesArray[nInt].queueContentsObjRefs));
		mycontentqueuelist_Free(&(pParams->pPagesArray[nInt].queueContens));
		scopeFree(&(pParams->pPagesArray[nInt].myScopeHT_XObjRef));
		scopeFree(&(pParams->pPagesArray[nInt].myScopeHT_FontsRef));
		scopeFree(&(pParams->pPagesArray[nInt].myScopeHT_GsRef));
	}

	myintqueuelist_Free(&(pParams->myPagesQueue));

	myintqueuelist_Free(&(pParams->myPageLeafQueue));

	myobjreflist_Free(&(pParams->myXObjRefList));
	myobjreflist_Free(&(pParams->myFontsRefList));
	myobjreflist_Free(&(pParams->myGsRefList));

	return retValue;
}

int ParseInfoObject(Params *pParams, int objNum)
{
    int retValue = 1;
    uint32_t generationNumber = 0;
    int saved_bOnParseInfoObject = 0;

    if (pParams == NULL || objNum < 1 || objNum >= pParams->myPdfTrailer.Size)
        return 0;

    saved_bOnParseInfoObject = pParams->bOnParseInfoObject;
    pParams->bOnParseInfoObject = 1;

    if (pParams->isEncrypted && pParams->pCryptoParams != NULL &&
        !pParams->pCryptoParams->bUseProvidedFileKey)
    {
        pParams->pCryptoParams->bPasswordSet = 1;
        pParams->pCryptoParams->pPassword = NULL;
        pParams->pCryptoParams->lenPassword = 0;

        if (!PdfCryptoParams_Authenticate(pParams->pCryptoParams))
        {
            snprintf(pParams->szError, 8192,
                     "[ParseInfoObject] WARNING: authentication failed: %s\n",
                     pParams->pCryptoParams->szError);
            myShowErrorMessage(pParams, pParams->szError, 1);
            #if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseInfoObject_FN)
            wprintf(L"[ParseInfoObject] WARNING: authentication failed: %s\n",
                    pParams->pCryptoParams->szError);
            #endif
        }

        pParams->pCryptoParams->bPasswordSet = 0;
    }

    pParams->pReadNextChar = ReadNextChar;
    pParams->nCurrentParsingLengthObj = 0;
    pParams->nCurrentParsingObj = (uint32_t)objNum;
    pParams->nCurrentObjNum = objNum;
    pParams->blockLen = 0;
    pParams->blockCurPos = 0;
    pParams->nObjToParse = objNum;

    if (!LoadFirstBlock(pParams, objNum, "ParseInfoObject"))
    {
        retValue = 0;
        goto uscita;
    }

    mynumstacklist_Init(&(pParams->myNumStack));

    GetNextToken(pParams);
    if (pParams->myToken.Type != T_INT_LITERAL || pParams->myToken.vInt != objNum)
    {
        retValue = 0;
        goto uscita;
    }

    GetNextToken(pParams);
    if (pParams->myToken.Type != T_INT_LITERAL || pParams->myToken.vInt < 0)
    {
        retValue = 0;
        goto uscita;
    }
    generationNumber = (uint32_t)pParams->myToken.vInt;

    GetNextToken(pParams);
    if (pParams->myToken.Type != T_KW_OBJ)
    {
        retValue = 0;
        goto uscita;
    }

    GetNextToken(pParams);
    if (pParams->myToken.Type != T_DICT_BEGIN)
    {
        retValue = 0;
        goto uscita;
    }

    GetNextToken(pParams);

    #if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseInfoObject_FN)
    wprintf(L"\n========================================\n");
    wprintf(L"  METADATI PDF (Info Dictionary - Obj %d)\n", objNum);
    wprintf(L"========================================\n");
    #endif

    while (pParams->myToken.Type != T_DICT_END && pParams->myToken.Type != T_EOF)
    {
        if (pParams->myToken.Type == T_NAME)
        {
            char szKey[256];
            strncpy(szKey, (const char *)pParams->myToken.vString, sizeof(szKey) - 1);
            szKey[sizeof(szKey) - 1] = '\0';

            GetNextToken(pParams);

            if (pParams->myToken.Type == T_STRING_LITERAL ||
                pParams->myToken.Type == T_STRING_HEXADECIMAL)
            {
                unsigned char *pBytes = NULL;
                size_t bytesLen = 0;

                if (CopyEncryptTokenToBytes(&(pParams->myToken), &pBytes, &bytesLen))
                {
                    const unsigned char *pTextBytes = pBytes;
                    size_t textBytesLen = bytesLen;
                    PdfCryptoParams *cp = NULL;
                    int bTextBytesReady = 1;

                    if (pParams->isEncrypted)
                    {
                        cp = pParams->pCryptoParams;

                        if (cp == NULL)
                        {
                            snprintf(pParams->szError, 8192,
                                     "[ParseInfoObject]   /%-12s : (error: cryptographic parameters missing)\n",
                                     szKey);
                            myShowErrorMessage(pParams, pParams->szError, 1);
                            #if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseInfoObject_FN)
                            wprintf(L"  /%-12s : (error: cryptographic parameters missing)\n", szKey);
                            #endif
                            bTextBytesReady = 0;
                        }
                        else
                        {
                            cp->method = PDF_CRYPT_AUTO;
                            cp->target = PDF_CRYPT_TARGET_STRING;
                            cp->objectNumber = (uint32_t)objNum;
                            cp->generationNumber = generationNumber;

                            cp->pInput = pBytes;
                            cp->lenInput = bytesLen;

                            int bDecryptOK = Decrypt(pParams);

                            cp->pInput = NULL;
                            cp->lenInput = 0;

                            if (!bDecryptOK)
                            {
                                snprintf(pParams->szError, 8192,
                                         "[ParseInfoObject]   /%-12s : (decryption error: %s)\n",
                                         szKey,
                                         (cp != NULL && cp->szError[0] != '\0')
                                             ? cp->szError : "ignoto");
                                myShowErrorMessage(pParams, pParams->szError, 1);
                                #if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseInfoObject_FN)
                                wprintf(L"  /%-12s : (decryption error: %s)\n",
                                        szKey,
                                        (cp != NULL && cp->szError[0] != '\0')
                                            ? cp->szError : "ignoto");
                                #endif
                                bTextBytesReady = 0;
                            }
                            else
                            {
                                pTextBytes = (const unsigned char *)cp->pszStream;
                                textBytesLen = (size_t)cp->lenStreamValue;
                            }
                        }
                    }

					if (bTextBytesReady && pTextBytes != NULL)
					{
						if (textBytesLen == 0)
						{
							// Empty string: legitimate case, it's not a mistake. H21 monodukuri report.pdf ha /Author () e /Title ().
							#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseInfoObject_FN)
							wprintf(L"  /%-12s : (empty string)\n", szKey);
							#endif
						}
						else
						{
							wchar_t *pWideStr = DecodePdfTextString(pTextBytes, textBytesLen);

							if (pWideStr != NULL)
							{
								#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseInfoObject_FN)
								wprintf(L"  /%-12s : %ls\n", szKey, pWideStr);
								#endif
								free(pWideStr);
							}
							else
							{
								snprintf(pParams->szError, 8192, "[ParseInfoObject]   /%-12s : (string decoding error)\n", szKey);
								myShowErrorMessage(pParams, pParams->szError, 1);
								#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseInfoObject_FN)
								wprintf(L"  /%-12s : (string decoding error)\n", szKey);
								#endif
							}
						}
					}

                    if (cp != NULL && pParams->isEncrypted)
                        PdfCryptoParams_FreeOutput(cp);

                    free(pBytes);
                }
                GetNextToken(pParams);
            }
            else
            {
                GetNextToken(pParams);
            }
        }
        else
        {
            GetNextToken(pParams);
        }
    }

    #if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseInfoObject_FN)
    wprintf(L"========================================\n\n");
    #endif

uscita:
    pParams->bOnParseInfoObject = saved_bOnParseInfoObject;
    return retValue;
}

int OnTraverseHT(const void* key, uint32_t keySize, void* data, uint32_t dataSize)
{
	if ( NULL != data )
	{
		#if defined(_WIN64) || defined(_WIN32)
		wchar_t *pWideCharString = NULL;
		wprintf(L"KEY = '%ls' keySize = %u <-> DATA = '%ls' dataSize = %d\n", (wchar_t*)key, keySize, (wchar_t*)pWideCharString, dataSize);
		#else
		wprintf(L"KEY = '%ls' keySize = %u <->  DATA = '%s' dataSize = %d\n", (wchar_t*)key, keySize, (char*)data, dataSize);
		#endif
	}
	else
	{
		#if defined(_WIN64) || defined(_WIN32)
		wprintf(L"KEY = '%ls' keySize = %u <-> DATA = NULL\n", (wchar_t*)key, keySize);
		#else
		wprintf(L"KEY = '%ls' keySize = %u <-> DATA = NULL\n", (wchar_t*)key, keySize);
		#endif
	}

	return 1;
}

int OnTraverseTST(const wchar_t* key, void* data, uint32_t dataSize)
{
	if ( NULL != data )
	{
		#if defined(_WIN64) || defined(_WIN32)
		wchar_t *pWideCharString = NULL;
		wprintf(L"KEY = '%ls' <-> DATA = '%ls' dataSize = %d\n", (wchar_t*)key, (wchar_t*)pWideCharString, dataSize);
		#else
		wprintf(L"KEY = '%ls' <->  DATA = '%s' dataSize = %d\n", (wchar_t*)key, (char*)data, dataSize);
		#endif
	}
	else
	{
		#if defined(_WIN64) || defined(_WIN32)
		wprintf(L"KEY = '%ls' <-> DATA = NULL\n", (wchar_t*)key);
		#else
		wprintf(L"KEY = '%ls' <-> DATA = NULL\n", (wchar_t*)key);
		#endif
	}

	return 1;
}

int PrintThisObject(Params *pParams, int objNum, int bDecodeStream, int nPageNumber, FILE* fpOutput)
{
	int retValue = 1;
	unsigned char c;
	int k;
	int j;
	int y;

	uint32_t uStreamOffset;
	uint32_t uStreamLength;
	int bStreamState;
	int bStreamAlreadyHandled;

	unsigned char *pszDecodedStream = NULL;
	size_t DecodedStreamSize = 0;

	UNUSED(nPageNumber);

	unsigned char szTemp[21];
	unsigned char szTempStream[21];

	if ( objNum < 1 || (uint32_t)objNum >= pParams->nObjsTableSizeFromPrescanFile )
	{
		retValue = 0;
		if ( NULL == fpOutput )
		{
			wprintf(L"Error PrintThisObject: invalid objNum -> %d; \n", objNum);
		}
		else
		{
			snprintf(pParams->szError, 8192, "Error PrintThisObject: invalid objNum -> %d\n", objNum);
			myShowErrorMessage(pParams, pParams->szError, 1);
		}
		goto uscita;
	}

	// A dump is only possible for objects that are in use or compressed within an object stream. For other types
	// (free, reserved, or as-yet unknown), LoadFirstBlock would merely produce a second, useless error.
	if ( NULL == pParams->myObjsTable[objNum] ||
	     ( OBJ_TYPE_IN_USE != pParams->myObjsTable[objNum]->Obj.Type && OBJ_TYPE_STREAM != pParams->myObjsTable[objNum]->Obj.Type ) )
	{
		retValue = 0;
		goto uscita;
	}

	pParams->nObjToParse = objNum;

	if ( !LoadFirstBlock(pParams, objNum, "PrintThisObject") )
	{
		retValue = 0;
		goto uscita;
	}

	pParams->blockCurPos = 0;

	uStreamOffset = pParams->myObjsTable[objNum]->Obj.StreamOffset;
	uStreamLength = pParams->myObjsTable[objNum]->Obj.StreamLength;

	if ( NULL == fpOutput )
	{
		wprintf(L"\n***** START OBJ(%d) = \n", objNum);
		wprintf(L"\tOffset = %lu, StreamOffset = %lu, StreamLength = %lu\n", pParams->myObjsTable[objNum]->Obj.Offset, uStreamOffset, uStreamLength);
	}
	else
	{
		fwprintf(fpOutput, L"\n***** START OBJ(%d) = \n", objNum);
		fwprintf(fpOutput, L"\tOffset = %lu, StreamOffset = %lu, StreamLength = %lu\n", pParams->myObjsTable[objNum]->Obj.Offset, uStreamOffset, uStreamLength);
	}

	k = 0;
	szTempStream[0] = '\0';
	y = 0;
	szTemp[0] = '\0';
	j = 0;
	bStreamState = 0;
	bStreamAlreadyHandled = 0;
	while ( pParams->blockLen > 0 )
	{
		if ( OBJ_TYPE_STREAM == pParams->myObjsTable[objNum]->Obj.Type && k >= pParams->blockLen )
			goto uscita;

		c = pParams->myBlock[k];

		if ( y > 0 && !bStreamAlreadyHandled )
		{
			if ( y < 6 )
			{
				szTempStream[y++] = c;
			}
			else
			{
				if ( 's' == szTempStream[0] && 't' == szTempStream[1] && 'r' == szTempStream[2] && 'e' == szTempStream[3] && 'a' == szTempStream[4] && 'm' == szTempStream[5] )
				{
					bStreamState = 1;
					y = 0;
					szTempStream[0] = '\0';

					k++;
					if ( k >= pParams->blockLen )
					{
						pParams->blockLen = (pParams->pMyBlockSrc = NULL, fread(pParams->myBlock, 1, BLOCK_SIZE, pParams->fp));
						k = 0;
					}
					continue;
				}
				else
				{
					y = 0;
					szTempStream[0] = '\0';
				}
			}
		}

		if ( j > 0 )
		{
			if ( j < 6 )
			{
				szTemp[j++] = c;
			}
			else
			{
				if ( 'e' == szTemp[0] && 'n' == szTemp[1] && 'd' == szTemp[2] && 'o' == szTemp[3] && 'b' == szTemp[4] && 'j' == szTemp[5] )
				{
					break;
				}
				else
				{
					j = 0;
					szTemp[0] = '\0';
				}
			}
		}

		if ( c == '\0' )
		{
			if ( NULL == fpOutput )
				wprintf(L"\\0");
			else
				fwprintf(fpOutput, L"\\0");
		}
		else if ( bStreamState && (c != '\n' && c != '\r') )
		{
			if ( fseek(pParams->fp, uStreamOffset + uStreamLength, SEEK_SET) != 0 )
			{
				snprintf(pParams->szError, 8192, "ERROR PrintThisObject: fseek\n");
				myShowErrorMessage(pParams, pParams->szError, 1);
				retValue = 0;
				goto uscita;
			}

			pParams->blockLen = (pParams->pMyBlockSrc = NULL, fread(pParams->myBlock, 1, BLOCK_SIZE, pParams->fp));
			if ( pParams->blockLen == 0 )
			{
				retValue = 0;
				goto uscita;
			}
			k = 0;
			pParams->blockCurPos = 0;

			bStreamState = 0;

			bStreamAlreadyHandled = 1;

			continue;
		}
		else if ( 's' == c )
		{
			y = 0;
			szTempStream[y++] = 's';

			if ( NULL == fpOutput )
				wprintf(L"s");
			else
				fwprintf(fpOutput, L"s");
		}
		else if ( 'e' == c )
		{
			j = 0;
			szTemp[j++] = 'e';
			if ( NULL == fpOutput )
				wprintf(L"e");
			else
				fwprintf(fpOutput, L"e");
		}
		else
		{
			if ( NULL == fpOutput )
				wprintf(L"%c", c);
			else
				fwprintf(fpOutput, L"%c", c);
		}

		k++;
		if ( k >= pParams->blockLen )
		{
			pParams->blockLen = (pParams->pMyBlockSrc = NULL, fread(pParams->myBlock, 1, BLOCK_SIZE, pParams->fp));
			k = 0;
		}
	}

	if ( bDecodeStream )
	{
		if ( NULL == fpOutput )
			wprintf(L"\nPRINTING STREAM *********************:\n");
		else
			fwprintf(fpOutput, L"\nPRINTING STREAM *********************:\n");

		if ( fseek(pParams->fp, pParams->myObjsTable[objNum]->Obj.Offset, SEEK_SET) != 0 )
		{
			snprintf(pParams->szError, 8192, "ERROR PrintThisObject: fseek\n");
			myShowErrorMessage(pParams, pParams->szError, 1);
			retValue = 0;
			goto uscita;
		}

		pParams->blockLen = (pParams->pMyBlockSrc = NULL, fread(pParams->myBlock, 1, BLOCK_SIZE, pParams->fp));

		pParams->blockCurPos = 0;

		pParams->nNumBytesReadFromCurrentStream = pParams->myObjsTable[objNum]->Obj.Offset;

		mynumstacklist_Init( &(pParams->myNumStack) );

		GetNextToken(pParams);

		pParams->bStreamStateToUnicode = 1;

		if ( !contentobj(pParams) )
		{
			snprintf(pParams->szError, 8192, "\n\nERRORE PrintThisObject -> contentobj: objNum = %d; pParams->myObjsTable[%d]->Obj.Offset = %d\n\n", objNum, objNum, pParams->myObjsTable[objNum]->Obj.Offset);
			myShowErrorMessage(pParams, pParams->szError, 1);
			retValue = 0;
			goto uscita;
		}

		uStreamOffset = pParams->myObjsTable[objNum]->Obj.StreamOffset;
		uStreamLength = pParams->myObjsTable[objNum]->Obj.StreamLength;

		mynumstacklist_Free( &(pParams->myNumStack) );

		pszDecodedStream = getDecodedStream(pParams, &DecodedStreamSize, NULL);
		if ( NULL == pszDecodedStream )
		{
			snprintf(pParams->szError, 8192, "ERROR PrintThisObject: getDecodedStream\n");
			myShowErrorMessage(pParams, pParams->szError, 1);
			retValue = 0;
			goto uscita;
		}



		if ( NULL == fpOutput )
			wprintf(L"\nSTART OF DECODED STREAM AFTER myInflate:\n");
		else
			fwprintf(fpOutput, L"\nSTART OF DECODED STREAM AFTER myInflate:\n");

		for ( unsigned long int k = 0; k < DecodedStreamSize; k++ )
		{
			if ( pszDecodedStream[k] == '\0' )
			{
				if ( NULL == fpOutput )
					wprintf(L"<00>");
				else
					fwprintf(fpOutput, L"<00>");
			}
			else if( pszDecodedStream[k] < 32 || pszDecodedStream[k] >= 127 )
			{
				if ( '\n' == pszDecodedStream[k] || '\r' == pszDecodedStream[k] )
				{
					if ( NULL == fpOutput )
						wprintf(L"%c", pszDecodedStream[k]);
					else
						fwprintf(fpOutput, L"%c", pszDecodedStream[k]);
				}
				else
				{
					if ( NULL == fpOutput )
						wprintf(L"<%2X>", pszDecodedStream[k]);
					else
						fwprintf(fpOutput, L"<%2X>", pszDecodedStream[k]);
				}
			}
			else
			{
				if ( NULL == fpOutput )
					wprintf(L"%c", pszDecodedStream[k]);
				else
					fwprintf(fpOutput, L"%c", pszDecodedStream[k]);
			}
		}

		if ( NULL == fpOutput )
			wprintf(L"\nEND OF DECODED STREAM AFTER myInflate.\n\n");
		else
			fwprintf(fpOutput, L"\nEND OF DECODED STREAM AFTER myInflate.\n\n");



		wprintf(L"\nEND OF STREAM *********************:\n");
	}

	if ( NULL == fpOutput )
		wprintf(L"\n***** END OBJ(%d)\n\n", objNum);
	else
		fwprintf(fpOutput, L"\n***** END OBJ(%d)\n\n", objNum);

uscita:

	if ( NULL != pszDecodedStream )
	{
		free(pszDecodedStream);
		pszDecodedStream = NULL;
	}

	return retValue;
}

int PrintThisObjectFontFile(Params *pParams, int objNum, FILE* fpOutput)
{
	int retValue = 1;
	unsigned char c;
	int k;
	int j;
	int y;

	uint32_t uStreamOffset;
	uint32_t uStreamLength;
	int bStreamState;
	int bStreamAlreadyHandled;

	unsigned char szTemp[21];
	unsigned char szTempStream[21];

	unsigned char *myStreamBlock = NULL;
	
	if ( objNum < 1 || (uint32_t)objNum >= pParams->nObjsTableSizeFromPrescanFile )
	{
		retValue = 0;
		if ( NULL == fpOutput )
		{
			wprintf(L"Error PrintThisObject: invalid objNum -> %d; \n", objNum);
		}
		else
		{
			snprintf(pParams->szError, 8192, "Error PrintThisObjectFontFile: invalid objNum -> %d\n", objNum);
			myShowErrorMessage(pParams, pParams->szError, 1);
		}
		goto uscita;
	}

	pParams->nObjToParse = objNum;

	if ( !LoadFirstBlock(pParams, objNum, "PrintThisObjectFontFile") )
	{
		retValue = 0;
		goto uscita;
	}

	pParams->blockCurPos = 0;

	uStreamOffset = pParams->myObjsTable[objNum]->Obj.StreamOffset;
	uStreamLength = pParams->myObjsTable[objNum]->Obj.StreamLength;
	
	k = 0;
	szTempStream[0] = '\0';
	y = 0;
	szTemp[0] = '\0';
	j = 0;
	bStreamState = 0;
	bStreamAlreadyHandled = 0;
	while ( pParams->blockLen > 0 )
	{
		c = pParams->myBlock[k];

		if ( y > 0 && !bStreamAlreadyHandled )
		{
			if ( y < 6 )
			{
				szTempStream[y++] = c;
			}
			else
			{
				if ( 's' == szTempStream[0] && 't' == szTempStream[1] && 'r' == szTempStream[2] && 'e' == szTempStream[3] && 'a' == szTempStream[4] && 'm' == szTempStream[5] )
				{
					size_t bytesRead;
					size_t bytesWrite;

					if ( NULL != fpOutput )
						fprintf(fpOutput, "\n");
					else
						fwprintf(stdout, L"\n");

					wprintf(L"\n\nFOUND KEYWORD 'stream'. ");

					if ( fseek(pParams->fp, uStreamOffset, SEEK_SET) != 0 )
					{
						snprintf(pParams->szError, 8192, "ERROR PrintThisObjectFontFile: fseek\n");
						myShowErrorMessage(pParams, pParams->szError, 1);
						retValue = 0;
						goto uscita;
					}

					wprintf(L"\n\nFILE POINTER SUCCESSFULLY POSITIONED AT OFFSET %d. ABOUT TO READ %d BYTES.\n", uStreamOffset, sizeof(unsigned char) * uStreamLength);

					myStreamBlock = (unsigned char*)malloc(sizeof(unsigned char) * uStreamLength);
					if ( NULL == myStreamBlock )
					{
						snprintf(pParams->szError, 8192, "ERROR PrintThisObjectFontFile: malloc failed for myStreamBlock.\n");
						myShowErrorMessage(pParams, pParams->szError, 1);
						retValue = 0;
						goto uscita;
					}

					bytesRead = fread(myStreamBlock, 1, sizeof(unsigned char) * uStreamLength, pParams->fp);
					if ( bytesRead != sizeof(unsigned char) * uStreamLength )
					{
						retValue = 0;
						wprintf(L"\n\nDAMN!!! ONLY %d BYTES READ OUT OF %d. ", bytesRead, sizeof(unsigned char) * uStreamLength);
						goto uscita;
					}

					wprintf(L"\n\nSUCCESSFULLY READ %d BYTES. ", bytesRead);

					if ( NULL == fpOutput )
					{
						bytesWrite = fwrite((void*)myStreamBlock, 1, bytesRead, stdout);
						fwprintf(stdout, L"endstream\nendobj\n\n");
					}
					else
					{
						bytesWrite = fwrite((void*)myStreamBlock, 1, bytesRead, fpOutput);
						fprintf(fpOutput, "endstream\nendobj\n\n");
					}

					if ( bytesWrite == bytesRead )
					//if (bytesWrite == DecodedStreamSize )
					{
						wprintf(L"\n\nSUCCESSFULLY WRITTEN %d BYTES.\n\n", bytesWrite);
					}
					else
					{
						int nError;
						nError = ferror(fpOutput);
						wprintf(L"\n\nDAMN!!! ONLY %d BYTES WRITTEN OUT OF %d. nError = %d\n\n", bytesWrite, bytesRead, nError);
						perror("ERROR FILE: ");
					}

					goto uscita;
				}
				else
				{
					y = 0;
					szTempStream[0] = '\0';
				}
			}
		}

		if ( j > 0 )
		{
			if ( j < 6 )
			{
				szTemp[j++] = c;
			}
			else
			{
				if ( 'e' == szTemp[0] && 'n' == szTemp[1] && 'd' == szTemp[2] && 'o' == szTemp[3] && 'b' == szTemp[4] && 'j' == szTemp[5] )
				{
					break;
				}
				else
				{
					j = 0;
					szTemp[0] = '\0';
				}
			}
		}



		if ( c == '\0' )
		{
			if ( NULL == fpOutput )
				wprintf(L"\\0");
			else
				fprintf(fpOutput, "\\0");
		}
		else if ( bStreamState && (c != '\n' && c != '\r') )
		{
			if ( fseek(pParams->fp, uStreamOffset + uStreamLength, SEEK_SET) != 0 )
			{
				snprintf(pParams->szError, 8192, "ERROR PrintThisObjectFontFile: fseek\n");
				myShowErrorMessage(pParams, pParams->szError, 1);
				retValue = 0;
				goto uscita;
			}

			pParams->blockLen = fread(myStreamBlock, 1, uStreamLength, pParams->fp);
			if ( pParams->blockLen == 0 )
			{
				retValue = 0;
				goto uscita;
			}
			k = 0;
			pParams->blockCurPos = 0;

			bStreamState = 0;

			bStreamAlreadyHandled = 1;

			if ( NULL == fpOutput )
				fwrite(pParams->myBlock, 1, pParams->blockLen, stdout);
			else
				fwrite(pParams->myBlock, 1, pParams->blockLen, fpOutput);

			continue;
		}
		else if ( 's' == c )
		{
			y = 0;
			szTempStream[y++] = 's';

			if ( NULL == fpOutput )
				wprintf(L"s");
			else
				fprintf(fpOutput, "s");
		}
		else if ( 'e' == c )
		{
			j = 0;
			szTemp[j++] = 'e';
			if ( NULL == fpOutput )
				wprintf(L"e");
			else
				fprintf(fpOutput, "e");
		}
		else
		{
			if ( NULL == fpOutput )
				wprintf(L"%c", c);
			else
				fprintf(fpOutput, "%c", c);
		}

		k++;
		if ( k >= pParams->blockLen )
		{
			pParams->blockLen = (pParams->pMyBlockSrc = NULL, fread(pParams->myBlock, 1, BLOCK_SIZE, pParams->fp));
			k = 0;
		}
	}

uscita:

	if ( NULL != myStreamBlock )
	{
		free(myStreamBlock);
		myStreamBlock = NULL;
	}

	return retValue;
}

int ParseNextObject(Params *pParams, int objNum)
{
	int retValue = 1;

	if ( objNum < 1 || objNum >= pParams->myPdfTrailer.Size )
	{
		retValue = 0;
		snprintf(pParams->szError, 8192, "Error ParseNextObject: invalid objNum -> %d\n", objNum);
		myShowErrorMessage(pParams, pParams->szError, 1);
		goto uscita;
	}

	pParams->nCurrentParsingLengthObj = 0;
	pParams->nCurrentParsingObj = (uint32_t)objNum;
	pParams->nCurrentObjNum = objNum;

	pParams->nObjToParse = objNum;

	pParams->pReadNextChar = ReadNextChar;
	

	mynumstacklist_Init( &(pParams->myNumStack) );

	if ( !LoadFirstBlock(pParams, objNum, "ParseNextObject") )
	{
		retValue = 0;
		goto uscita;
	}

	GetNextToken(pParams);

	if ( !pagetree(pParams) )
	{
		retValue = 0;

		goto uscita;
	}

uscita:
	pParams->bPrePageTreeExit = 0;

	mynumstacklist_Free( &(pParams->myNumStack) );

	return retValue;
}

unsigned char * getDecodedStream(Params *pParams, size_t *pDecodedStreamSize, MyContent_t *pContent)
{
	unsigned char *pszEncodedStream = NULL;
	size_t EncodedStreamSize = 0;

	unsigned char *pszDecodedStream = NULL;

	size_t bytesRead = 0;


	// Buffer and actual length to go to DecodeStream().
	unsigned char *pszStreamForDecode = NULL;
	unsigned long int StreamForDecodeSize = 0;

	// Indicates if the decryption buffer belongs to PdfCryptoParams.
	int bCryptoOutputUsed = 0;
	int bCanDecryptStream = 0;


	if ( NULL == pContent )
		pContent = &(pParams->CurrentContent);

	if ( 0 == pContent->Offset )
	{
		snprintf(pParams->szError, 8192, "ERROR getDecodedStream: pContent->Offset = 0\n");
		myShowErrorMessage(pParams, pParams->szError, 1);
		goto uscita;
	}

	// The actual length does not include the termination byte.
	EncodedStreamSize = pContent->LengthFromPdf;

	// Place an additional byte, keeping the actual length separate.
	pszEncodedStream = (unsigned char *)malloc((size_t)EncodedStreamSize + sizeof(unsigned char));

	if (pszEncodedStream == NULL)
	{
		snprintf(pParams->szError, 8192, "ERROR getDecodedStream: unable to allocate %lu bytes to read the stream.\n", (unsigned long)EncodedStreamSize + 1UL);

		myShowErrorMessage(pParams, pParams->szError, 1);
		goto uscita;
	}

	fseek(pParams->fp, pContent->Offset, SEEK_SET);

	bytesRead = fread(pszEncodedStream, 1, pContent->LengthFromPdf, pParams->fp);
	if ( bytesRead < pContent->LengthFromPdf )
	{
		snprintf(pParams->szError, 8192, "\nERROR getDecodedStream: fread read %lu bytes while the pdf specifies %lu\n", bytesRead, pContent->LengthFromPdf);
		myShowErrorMessage(pParams, pParams->szError, 1);
		goto uscita;
	}
	pszEncodedStream[bytesRead] = '\0';

	// By default, DecodeStream() receives bytes read from PDF.
	pszStreamForDecode = pszEncodedStream;
	StreamForDecodeSize = EncodedStreamSize;

    // Check if the stream encryption method is supported.
    if (pParams->pCryptoParams != NULL)
    {
        PdfCryptoParams *cp = pParams->pCryptoParams;

        // I PDF prior to V=4 use the legacy path.
        // For V>=4 you need an explicit method selected by /CFM.
        bCanDecryptStream =
            (cp->V < 4 && cp->streamMethod != PDF_CRYPT_NONE) ||
            cp->streamMethod == PDF_CRYPT_RC4 ||
            cp->streamMethod == PDF_CRYPT_AESV2 ||
            cp->streamMethod == PDF_CRYPT_AESV3;
    }

    // XRef streams and /Encrypt object should not be decrypted.
    if (pParams->isEncrypted &&
        pParams->pCryptoParams != NULL &&
        pParams->pCryptoParams->R >= 2 &&
        bCanDecryptStream &&
        pContent->ObjectNumber != 0 &&
        pContent->ObjectNumber != (uint32_t)pParams->nXRefStreamObjNum &&
        pContent->ObjectNumber != (uint32_t)pParams->myPdfTrailer.Encrypt.Number)
	{
		PdfCryptoParams *cp = pParams->pCryptoParams;
		int bDecryptOK;

		// Select the method and identity of the current PDF object.
		        // I Legacy PDF lets you choose the method to the cryptographic module.
        // From V=4 onwards we use the selected filter method.
        cp->method = (cp->V < 4)
            ? PDF_CRYPT_AUTO
            : cp->streamMethod;
		cp->target = PDF_CRYPT_TARGET_STREAM;
		cp->objectNumber = pContent->ObjectNumber;
		cp->generationNumber = pContent->GenerationNumber;

		// Decrypt() borrows the input buffer.
		cp->pInput = pszEncodedStream;
		cp->lenInput = (size_t)EncodedStreamSize;

		bDecryptOK = Decrypt(pParams);

		// The original buffer still belongs to getDecodedStream().
		cp->pInput = NULL;
		cp->lenInput = 0;

		if (!bDecryptOK)
		{
			snprintf(
				pParams->szError,
				8192,
				"ERROR getDecodedStream: Decrypt failed for object "
				"%u %u R: %s\n",
				(unsigned int)pContent->ObjectNumber,
				(unsigned int)pContent->GenerationNumber,
				cp->szError);

			myShowErrorMessage(pParams, pParams->szError, 1);
			goto uscita;
		}

		// The output is owned by PdfCryptoParams.
		pszStreamForDecode = cp->pszStream;
		StreamForDecodeSize = (unsigned long int)cp->lenStreamValue;
		bCryptoOutputUsed = 1;
	}

	// PDF filters must receive data after decryption.
	pszDecodedStream = DecodeStream(
		pszStreamForDecode,
		StreamForDecodeSize,
		pContent,
		pParams,
		pszDecodedStream,
		pDecodedStreamSize);

	if (pszDecodedStream == NULL)
	{
		snprintf(
			pParams->szError,
			8192,
			"ERROR getDecodedStream: DecodeStream failed.\n");

		myShowErrorMessage(pParams, pParams->szError, 1);
		goto uscita;
	}

uscita:

	// The input pointer should not survive at the end of the function.
	if (pParams->pCryptoParams != NULL)
	{
		pParams->pCryptoParams->pInput = NULL;
		pParams->pCryptoParams->lenInput = 0;

		// Release output only if this call used it.
		if (bCryptoOutputUsed)
			PdfCryptoParams_FreeOutput(pParams->pCryptoParams);
	}

	if (pszEncodedStream != NULL)
	{
		free(pszEncodedStream);
		pszEncodedStream = NULL;
	}

	return pszDecodedStream;
}

int CheckObjectType(Params *pParams, int objNum)
{
	int retValue = 1;

	if ( objNum < 1 || (uint32_t)objNum >= pParams->nObjsTableSizeFromPrescanFile )
	{
		retValue = 0;
		snprintf(pParams->szError, 8192, "Error CheckObjectType: invalid objNum -> %d\n", objNum);
		myShowErrorMessage(pParams, pParams->szError, 1);
		goto uscita;
	}

	// CheckObjectType reads object syntax from PDF file,
	// not from a already decoded stream.
	// You should not inherit the stream status of the previous object.
	pParams->pReadNextChar = ReadNextChar;
	pParams->bStreamState = 0;

	pParams->nCurrentParsingLengthObj = 0;
	pParams->nCurrentParsingObj = (uint32_t)objNum;
	pParams->nCurrentObjNum = objNum;

	pParams->nNumBytesReadFromCurrentStream = pParams->myObjsTable[objNum]->Obj.Offset;

	pParams->nObjToParse = objNum;

	if ( fseek(pParams->fp, pParams->myObjsTable[objNum]->Obj.Offset, SEEK_SET) )
	{
		snprintf(pParams->szError, 8192, "Error CheckObjectType fseek\n");
		myShowErrorMessage(pParams, pParams->szError, 1);
		retValue = 0;
		goto uscita;
	}

	pParams->blockLen = (pParams->pMyBlockSrc = NULL, fread(pParams->myBlock, 1, BLOCK_SIZE, pParams->fp));

	pParams->blockCurPos = 0;

	mynumstacklist_Init( &(pParams->myNumStack) );

	GetNextToken(pParams);

	if ( !cot(pParams) )
	{
		retValue = 0;
		goto uscita;
	}

uscita:

	mynumstacklist_Free( &(pParams->myNumStack) );

	return retValue;
}

int ParseStmObj(Params *pParams, int objNum)
{
	int retValue = 1;

	if ( objNum < 1 || (uint32_t)objNum >= pParams->nObjsTableSizeFromPrescanFile )
	{
		retValue = 0;
		snprintf(pParams->szError, 8192, "Error ParseStmObj: invalid objNum -> %d\n", objNum);
		myShowErrorMessage(pParams, pParams->szError, 1);
		goto uscita;
	}

	pParams->pReadNextChar = ReadNextChar;

	pParams->nCurrentParsingLengthObj = 0;
	pParams->nCurrentParsingObj = (uint32_t)objNum;
	pParams->nCurrentObjNum = objNum;

	pParams->nNumBytesReadFromCurrentStream = pParams->myObjsTable[objNum]->Obj.Offset;

	pParams->nObjToParse = objNum;

	if ( fseek(pParams->fp, pParams->myObjsTable[objNum]->Obj.Offset, SEEK_SET) )
	{
		snprintf(pParams->szError, 8192, "Error ParseStmObj fseek\n");
		myShowErrorMessage(pParams, pParams->szError, 1);
		retValue = 0;
		goto uscita;
	}

	pParams->blockLen = (pParams->pMyBlockSrc = NULL, fread(pParams->myBlock, 1, BLOCK_SIZE, pParams->fp));

	pParams->blockCurPos = 0;

	mynumstacklist_Init( &(pParams->myNumStack) );

	GetNextToken(pParams);

	if ( !stmobj(pParams) )
	{
		retValue = 0;
		goto uscita;
	}

uscita:

	mynumstacklist_Free( &(pParams->myNumStack) );

	return retValue;
}

int ParseTrailerXRefStreamObject(Params *pParams)
{
	int retValue = 1;

	unsigned char *pszDecodedStream = NULL;
	size_t DecodedStreamSize = 0;

	int nObjNum;
	int nNumberOfEntries;
	int nSubSectionNum;
	int nCountEntries;

	unsigned long int y;
	//unsigned long int x;

	uint32_t myDecimalValue1 = 0x00000000;
	uint32_t myDecimalValue2 = 0x00000000;
	uint32_t myDecimalValue3 = 0x00000000;

	pParams->myPdfTrailer.Prev = 0;
	pParams->myPdfTrailer.Root.Number = 0;
	pParams->myPdfTrailer.Root.Generation = 0;
	pParams->myPdfTrailer.Size = 0;
	pParams->myPdfTrailer.Info.Number = 0;
	pParams->myPdfTrailer.Info.Generation = 0;

	pParams->nNumBytesReadFromCurrentStream = pParams->offsetXRefObjStream;

	pParams->nObjToParse = pParams->nXRefStreamObjNum;

	pParams->pReadNextChar = ReadNextChar;

	pParams->nCurrentParsingLengthObj = 0;
	pParams->nCurrentParsingObj = (uint32_t)pParams->nXRefStreamObjNum;

	if ( fseek(pParams->fp, pParams->offsetXRefObjStream, SEEK_SET) )
	{
		snprintf(pParams->szError, 8192, "Error ParseTrailerXRefStreamObject fseek\n");
		myShowErrorMessage(pParams, pParams->szError, 1);
		retValue = 0;
		goto uscita;
	}

	pParams->blockLen = (pParams->pMyBlockSrc = NULL, fread(pParams->myBlock, 1, BLOCK_SIZE, pParams->fp));
	pParams->blockCurPos = 0;

	if ( pParams->blockLen < 3 )
	{
		snprintf(pParams->szError, 8192, "Error ParseTrailerXRefStreamObject: wrong offset of object no. %d -> %d\n", pParams->nXRefStreamObjNum, pParams->offsetXRefObjStream);
		myShowErrorMessage(pParams, pParams->szError, 1);
		retValue = 0;
		goto uscita;
	}

	myintqueuelist_Init( &(pParams->queueTrailerIndex) );
	myintqueuelist_Init( &(pParams->queueTrailerW) );

	pParams->myPdfTrailer.pIndexArray = NULL;
	pParams->myPdfTrailer.indexArraySize = 0;
	pParams->trailerW1 = -1;
	pParams->trailerW2 = -1;
	pParams->trailerW3 = -1;

	GetNextToken(pParams);

	pParams->bIsLastTrailer = 1;

	if ( !xrefstream_obj(pParams) )
	{
		snprintf(pParams->szError, 8192, "Error ParseTrailerXRefStreamObject: xrefstream_obj failed\n");
		myShowErrorMessage(pParams, pParams->szError, 1);
		retValue = 0;
		goto uscita;
	}

	pszDecodedStream = getDecodedStream(pParams, &DecodedStreamSize, NULL);
	if ( NULL ==  pszDecodedStream )
	{
		snprintf(pParams->szError, 8192, "Error ParseTrailerXRefStreamObject: getDecodedStream failed\n");
		myShowErrorMessage(pParams, pParams->szError, 1);
		retValue = 0;
		goto uscita;
	}

	nCountEntries = 0;
	nSubSectionNum = 0;
	nObjNum = pParams->myPdfTrailer.pIndexArray[nSubSectionNum]->FirstObjNumber;
	nNumberOfEntries = pParams->myPdfTrailer.pIndexArray[nSubSectionNum]->NumberOfEntries;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseTrailerXRefStreamObject_FN) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
	wprintf(L"\nParseTrailerXRefStreamObject: START OF DECODED STREAM:\n");
	wprintf(L"SubSection %d -> NumberOfEntries = %d, FirstObjNumber = %d\n", nSubSectionNum, nNumberOfEntries, nObjNum);
	#endif

	for ( y = 0; y < DecodedStreamSize; y++ )
	{
		myDecimalValue1 = getDecimalValue(pParams->nThisMachineEndianness, &(pszDecodedStream[y]), pParams->trailerW1);

		for ( int z = 0; z < pParams->trailerW1; z++ )
		{
			if ( y >= DecodedStreamSize )
				break;
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseTrailerXRefStreamObject_FN) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
			if ( pszDecodedStream[y] <= 0xF )
			{
				wprintf(L"0");
				wprintf(L"%X", pszDecodedStream[y]);
			}
			else
			{
				wprintf(L"%X", pszDecodedStream[y]);
			}
			#endif
			y++;
		}
		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseTrailerXRefStreamObject_FN) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
		wprintf(L" ");
		#endif

		myDecimalValue2 = getDecimalValue(pParams->nThisMachineEndianness, &(pszDecodedStream[y]), pParams->trailerW2);

		for ( int z = 0; z < pParams->trailerW2; z++ )
		{
			if ( y >= DecodedStreamSize )
				break;
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseTrailerXRefStreamObject_FN) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
			if ( pszDecodedStream[y] <= 0xF )
			{
				wprintf(L"0");
				wprintf(L"%X", pszDecodedStream[y]);
			}
			else
			{
				wprintf(L"%X", pszDecodedStream[y]);
			}
			#endif
			y++;
		}
		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseTrailerXRefStreamObject_FN) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
		wprintf(L" ");
		#endif

		myDecimalValue3 = getDecimalValue(pParams->nThisMachineEndianness, &(pszDecodedStream[y]), pParams->trailerW3);

		// bounds check on nObjNum to avoid SIGSEGV
		if ( nObjNum < 0 || nObjNum >= (int)pParams->nObjsTableSizeFromPrescanFile )
		{
			snprintf(pParams->szError, 8192,
					"ParseTrailerXRefStreamObject: nObjNum = %d fuori dai limiti [0..%u]. "
					"Probable wrong /Index or /Size. Skipping the entry.\n",
					nObjNum, pParams->nObjsTableSizeFromPrescanFile - 1);
			myShowErrorMessage(pParams, pParams->szError, 1);

			// Consume the W3 bytes lacking (the cycle for outdoor only makes y++)
			y += pParams->trailerW3 - 1;
			continue;
		}

		if ( OBJ_TYPE_UNKNOWN == pParams->myObjsTable[nObjNum]->Obj.Type )
		{
			if ( 1 == myDecimalValue1 )
				pParams->myObjsTable[nObjNum]->Obj.Type = OBJ_TYPE_IN_USE;
			else if ( 2 == myDecimalValue1 )
				pParams->myObjsTable[nObjNum]->Obj.Type = OBJ_TYPE_STREAM;
			else if ( 0 == myDecimalValue1 )
				pParams->myObjsTable[nObjNum]->Obj.Type = OBJ_TYPE_FREE;
			else
				pParams->myObjsTable[nObjNum]->Obj.Type = OBJ_TYPE_RESERVED;
			pParams->myObjsTable[nObjNum]->Obj.Number = nObjNum;
			pParams->myObjsTable[nObjNum]->Obj.Generation = myDecimalValue3;
			if ( (OBJ_TYPE_IN_USE == pParams->myObjsTable[nObjNum]->Obj.Type) && (myDecimalValue2 != pParams->myObjsTable[nObjNum]->Obj.Offset) )
			{
				;
			}
			else
			{
				pParams->myObjsTable[nObjNum]->Obj.Offset = myDecimalValue2;
			}
			pParams->myObjsTable[nObjNum]->Obj.numObjParent = -1;
			myobjreflist_Init(&(pParams->myObjsTable[nObjNum]->myXObjRefList));
			myobjreflist_Init(&(pParams->myObjsTable[nObjNum]->myFontsRefList));
		}

		// consumes the W3 bytes of the last field
		for ( int z = 0; z < pParams->trailerW3; z++ )
		{
			if ( y >= DecodedStreamSize ) break;
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseTrailerXRefStreamObject_FN) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
			if ( pszDecodedStream[y] <= 0xF )      // * <-- y, not x 
			{
				wprintf(L"0");
				wprintf(L"%X", pszDecodedStream[y]);   // <-- y, not x 
			}
			else
			{
				wprintf(L"%X", pszDecodedStream[y]);   // <-- y, not x 
			}
			#endif
			y++;
		}
		y--;  // compensates for the increase of the external for

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseTrailerXRefStreamObject_FN) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
		wprintf(L"   (ObjNum = %5d) -> valori decimali -> ", nObjNum);
		if ( nObjNum < 10 )
			wprintf(L" ");
		wprintf(L"{[%10lu] [%10lu] [%10lu]}\n", myDecimalValue1, myDecimalValue2, myDecimalValue3);
		#endif

		nCountEntries++;
		if ( nCountEntries >= nNumberOfEntries )
		{
			nSubSectionNum++;
			if ( nSubSectionNum < pParams->myPdfTrailer.indexArraySize )
			{
				nObjNum = pParams->myPdfTrailer.pIndexArray[nSubSectionNum]->FirstObjNumber;
				nNumberOfEntries = pParams->myPdfTrailer.pIndexArray[nSubSectionNum]->NumberOfEntries;
			}

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseTrailerXRefStreamObject_FN) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
			wprintf(L"SubSection %d -> NumberOfEntries = %d, FirstObjNumber = %d\n", nSubSectionNum, nNumberOfEntries, nObjNum);
			#endif
		}
		else
		{
			nObjNum++;
		}
	}

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseTrailerXRefStreamObject_FN) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
	wprintf(L"ParseTrailerXRefStreamObject: END OF DECODED STREAM(DecodedStremSizeTemp = %lu).\n\n", (unsigned long)DecodedStreamSize);
	wprintf(L"\n\npParams->myPdfTrailer.Prev = %d\n\n", pParams->myPdfTrailer.Prev);
	#endif

	pParams->bIsLastTrailer = 0;
	
	while ( pParams->myPdfTrailer.Prev > 0 )
	{
		if ( NULL != pszDecodedStream )
		{
			free(pszDecodedStream);
			pszDecodedStream = NULL;
		}

		myintqueuelist_Free( &(pParams->queueTrailerIndex) );
		myintqueuelist_Free( &(pParams->queueTrailerW) );

		mystringqueuelist_Free(&(pParams->CurrentContent.queueFilters));
		mydictionaryqueuelist_Free(&(pParams->CurrentContent.decodeParms));

		if ( NULL != pParams->myPdfTrailer.pIndexArray )
		{
			for ( int i = 0; i < pParams->myPdfTrailer.indexArraySize; i++ )
			{
				if ( NULL != pParams->myPdfTrailer.pIndexArray[i] )
				{
					free(pParams->myPdfTrailer.pIndexArray[i]);
					pParams->myPdfTrailer.pIndexArray[i] = NULL;
				}
			}
			free(pParams->myPdfTrailer.pIndexArray);
			pParams->myPdfTrailer.pIndexArray = NULL;
			pParams->myPdfTrailer.indexArraySize = 0;
		}
		pParams->trailerW1 = -1;
		pParams->trailerW2 = -1;
		pParams->trailerW3 = -1;

		pParams->nNumBytesReadFromCurrentStream = pParams->myPdfTrailer.Prev;

		if ( fseek(pParams->fp, pParams->myPdfTrailer.Prev, SEEK_SET) )
		{
			snprintf(pParams->szError, 8192, "Error ParseTrailerXRefStreamObject fseek\n");
			myShowErrorMessage(pParams, pParams->szError, 1);
			retValue = 0;
			goto uscita;
		}

		pParams->blockLen = (pParams->pMyBlockSrc = NULL, fread(pParams->myBlock, 1, BLOCK_SIZE, pParams->fp));
		pParams->blockCurPos = 0;

		GetNextToken(pParams);

		if ( !xrefstream_obj(pParams) )
		{
			snprintf(pParams->szError, 8192, "Error ParseTrailerXRefStreamObject: xrefstream_obj failed\n");
			myShowErrorMessage(pParams, pParams->szError, 1);
			retValue = 0;
			goto uscita;
		}

		pszDecodedStream = getDecodedStream(pParams, &DecodedStreamSize, NULL);
		if ( NULL ==  pszDecodedStream )
		{
			snprintf(pParams->szError, 8192, "Error ParseTrailerXRefStreamObject: getDecodedStream failed\n");
			myShowErrorMessage(pParams, pParams->szError, 1);
			retValue = 0;
			goto uscita;
		}

		nCountEntries = 0;
		nSubSectionNum = 0;
		nObjNum = pParams->myPdfTrailer.pIndexArray[nSubSectionNum]->FirstObjNumber;
		nNumberOfEntries = pParams->myPdfTrailer.pIndexArray[nSubSectionNum]->NumberOfEntries;

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseTrailerXRefStreamObject_FN) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
		wprintf(L"\nParseTrailerXRefStreamObject: START OF DECODED STREAM:\n");
		wprintf(L"SubSection %d -> NumberOfEntries = %d, FirstObjNumber = %d\n", nSubSectionNum, nNumberOfEntries, nObjNum);
		#endif

		for ( y = 0; y < DecodedStreamSize; y++ )
		{
			myDecimalValue1 = getDecimalValue(pParams->nThisMachineEndianness, &(pszDecodedStream[y]), pParams->trailerW1);

			for ( int z = 0; z < pParams->trailerW1; z++ )
			{
				if ( y >= DecodedStreamSize )
					break;
				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseTrailerXRefStreamObject_FN) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
				if ( pszDecodedStream[y] <= 0xF )
				{
					wprintf(L"0");
					wprintf(L"%X", pszDecodedStream[y]);
				}
				else
				{
					wprintf(L"%X", pszDecodedStream[y]);
				}
				#endif
				y++;
			}
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseTrailerXRefStreamObject_FN) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
			wprintf(L" ");
			#endif

			myDecimalValue2 = getDecimalValue(pParams->nThisMachineEndianness, &(pszDecodedStream[y]), pParams->trailerW2);

			for ( int z = 0; z < pParams->trailerW2; z++ )
			{
				if ( y >= DecodedStreamSize )
					break;
				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseTrailerXRefStreamObject_FN) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
				if ( pszDecodedStream[y] <= 0xF )
				{
					wprintf(L"0");
					wprintf(L"%X", pszDecodedStream[y]);
				}
				else
				{
					wprintf(L"%X", pszDecodedStream[y]);
				}
				#endif
				y++;
			}
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseTrailerXRefStreamObject_FN) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
			wprintf(L" ");
			#endif

			myDecimalValue3 = getDecimalValue(pParams->nThisMachineEndianness, &(pszDecodedStream[y]), pParams->trailerW3);

			// bounds check on nObjNum to avoid SIGSEGV
			if ( nObjNum < 0 || nObjNum >= (int)pParams->nObjsTableSizeFromPrescanFile )
			{
				snprintf(pParams->szError, 8192,
						"ParseTrailerXRefStreamObject: nObjNum = %d fuori dai limiti [0..%u]. "
						"Probable wrong /Index or /Size. Skipping the entry.\n",
						nObjNum, pParams->nObjsTableSizeFromPrescanFile - 1);
				myShowErrorMessage(pParams, pParams->szError, 1);

				// Consume the W3 bytes lacking (the cycle for outdoor only makes y++)
				y += pParams->trailerW3 - 1;
				continue;
			}

			if ( OBJ_TYPE_UNKNOWN == pParams->myObjsTable[nObjNum]->Obj.Type )
			{
				if ( 1 == myDecimalValue1 )
					pParams->myObjsTable[nObjNum]->Obj.Type = OBJ_TYPE_IN_USE;
				else if ( 2 == myDecimalValue1 )
					pParams->myObjsTable[nObjNum]->Obj.Type = OBJ_TYPE_STREAM;
				else if ( 0 == myDecimalValue1 )
					pParams->myObjsTable[nObjNum]->Obj.Type = OBJ_TYPE_FREE;
				else
					pParams->myObjsTable[nObjNum]->Obj.Type = OBJ_TYPE_RESERVED;
				pParams->myObjsTable[nObjNum]->Obj.Number = nObjNum;
				pParams->myObjsTable[nObjNum]->Obj.Generation = myDecimalValue3;
				if ( (OBJ_TYPE_IN_USE == pParams->myObjsTable[nObjNum]->Obj.Type) && (myDecimalValue2 != pParams->myObjsTable[nObjNum]->Obj.Offset) )
				{
					;
				}
				else
				{
					pParams->myObjsTable[nObjNum]->Obj.Offset = myDecimalValue2;
				}
				pParams->myObjsTable[nObjNum]->Obj.numObjParent = -1;
				myobjreflist_Init(&(pParams->myObjsTable[nObjNum]->myXObjRefList));
				myobjreflist_Init(&(pParams->myObjsTable[nObjNum]->myFontsRefList));
			}

			// consumes the W3 bytes of the last field
			for ( int z = 0; z < pParams->trailerW3; z++ )
			{
				if ( y >= DecodedStreamSize ) break;
				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseTrailerXRefStreamObject_FN) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
				if ( pszDecodedStream[y] <= 0xF )      // <-- y, not x 
				{
					wprintf(L"0");
					wprintf(L"%X", pszDecodedStream[y]);   // <-- y, not x 
				}
				else
				{
					wprintf(L"%X", pszDecodedStream[y]);   // <-- y, not x
				}
				#endif
				y++;
			}
			y--;  // compensates for the increase of the external for

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseTrailerXRefStreamObject_FN) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
			wprintf(L"   (ObjNum = %5d) -> valori decimali -> ", nObjNum);
			wprintf(L"{[%10lu] [%10lu] [%10lu]}\n", myDecimalValue1, myDecimalValue2, myDecimalValue3);
			#endif

			nCountEntries++;
			if ( nCountEntries >= nNumberOfEntries )
			{
				nSubSectionNum++;
				if ( nSubSectionNum < pParams->myPdfTrailer.indexArraySize )
				{
					nObjNum = pParams->myPdfTrailer.pIndexArray[nSubSectionNum]->FirstObjNumber;
					nNumberOfEntries = pParams->myPdfTrailer.pIndexArray[nSubSectionNum]->NumberOfEntries;
				}

				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseTrailerXRefStreamObject_FN) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
				wprintf(L"SubSection %d -> NumberOfEntries = %d, FirstObjNumber = %d\n", nSubSectionNum, nNumberOfEntries, nObjNum);
				#endif
			}
			else
			{
				nObjNum++;
			}
		}
		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseTrailerXRefStreamObject_FN) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
		wprintf(L"ParseTrailerXRefStreamObject: END OF DECODED STREAM(DecodedStremSizeTemp = %lu).\n\n", (unsigned long)DecodedStreamSize);
		#endif
	}

uscita:

	if ( NULL != pszDecodedStream )
	{
		free(pszDecodedStream);
		pszDecodedStream = NULL;
	}

	myintqueuelist_Free( &(pParams->queueTrailerIndex) );
	myintqueuelist_Free( &(pParams->queueTrailerW) );

	mystringqueuelist_Free(&(pParams->CurrentContent.queueFilters));
	mydictionaryqueuelist_Free(&(pParams->CurrentContent.decodeParms));

	if ( NULL != pParams->myPdfTrailer.pIndexArray )
	{
		for ( int i = 0; i < pParams->myPdfTrailer.indexArraySize; i++ )
		{
			if ( NULL != pParams->myPdfTrailer.pIndexArray[i] )
			{
				free(pParams->myPdfTrailer.pIndexArray[i]);
				pParams->myPdfTrailer.pIndexArray[i] = NULL;
			}
		}
		free(pParams->myPdfTrailer.pIndexArray);
		pParams->myPdfTrailer.pIndexArray = NULL;
	}
	pParams->myPdfTrailer.indexArraySize = 0;

	return retValue;
}

int ParseStreamObject(Params *pParams, int objNum)
{
	int retValue = 1;
	unsigned char c;

	if ( objNum < 1 || objNum >= pParams->myPdfTrailer.Size )
	{
		retValue = 0;
		snprintf(pParams->szError, 8192, "Error ParseStreamObject: invalid objNum -> %d\n", objNum);
		myShowErrorMessage(pParams, pParams->szError, 1);
		goto uscita;
	}

	pParams->pReadNextChar = ReadNextChar;

	pParams->nCurrentParsingLengthObj = 0;
	pParams->nCurrentParsingObj = (uint32_t)objNum;
	pParams->nCurrentObjNum = objNum;

	pParams->nNumBytesReadFromCurrentStream = pParams->myObjsTable[objNum]->Obj.Offset;

	pParams->nObjToParse = objNum;

	if ( fseek(pParams->fp, pParams->myObjsTable[objNum]->Obj.Offset - 1, SEEK_SET) )
	{
		snprintf(pParams->szError, 8192, "Error ParseStreamObject: fseek\n");
		myShowErrorMessage(pParams, pParams->szError, 1);
		retValue = 0;
		goto uscita;
	}

	pParams->blockLen = (pParams->pMyBlockSrc = NULL, fread(pParams->myBlock, 1, BLOCK_SIZE, pParams->fp));

	if ( pParams->blockLen < 3 )
	{
		snprintf(pParams->szError, 8192, "Error ParseStreamObject: wrong offset of object no. %d -> %d\n", objNum, pParams->myObjsTable[objNum]->Obj.Offset);
		myShowErrorMessage(pParams, pParams->szError, 1);
		retValue = 0;
		goto uscita;
	}

	pParams->blockCurPos = 0;

	c = pParams->myBlock[pParams->blockCurPos++];
	if ( (c != '\n' && c != '\r' && c != ' ' && c != '\t' && c != '\f' && c != '\b' && c != '\0') )
	{
		snprintf(pParams->szError, 8192, "Error ParseStreamObject: object no. %d; expected space, found '%c'\n", objNum, c);
		myShowErrorMessage(pParams, pParams->szError, 1);
		retValue = 0;
		goto uscita;
	}

	mynumstacklist_Init( &(pParams->myNumStack) );

	GetNextToken(pParams);

	pParams->bStreamStateToUnicode = 0;
	if ( !contentobj(pParams) )
	{
		retValue = 0;
		goto uscita;
	}

uscita:

	mynumstacklist_Free( &(pParams->myNumStack) );

	return retValue;
}

int ParseStreamXObject(Params *pParams, int objNum)
{
	int retValue = 1;
	unsigned char c;

	if ( objNum < 1 || objNum >= pParams->myPdfTrailer.Size )
	{
		retValue = 0;
		snprintf(pParams->szError, 8192, "Error ParseStreamXObject: invalid objNum -> %d\n", objNum);
		myShowErrorMessage(pParams, pParams->szError, 1);
		goto uscita;
	}

	pParams->pReadNextChar = ReadNextChar;

	pParams->nCurrentParsingLengthObj = 0;
	pParams->nCurrentParsingObj = (uint32_t)objNum;
	pParams->nCurrentObjNum = objNum;

	pParams->nNumBytesReadFromCurrentStream = pParams->myObjsTable[objNum]->Obj.Offset;

	pParams->nObjToParse = objNum;

	if ( fseek(pParams->fp, pParams->myObjsTable[objNum]->Obj.Offset - 1, SEEK_SET) )
	{
		snprintf(pParams->szError, 8192, "Error ParseStreamXObject fseek\n");
		myShowErrorMessage(pParams, pParams->szError, 1);
		retValue = 0;
		goto uscita;
	}

	pParams->blockLen = (pParams->pMyBlockSrc = NULL, fread(pParams->myBlock, 1, BLOCK_SIZE, pParams->fp));

	if ( pParams->blockLen < 3 )
	{
		snprintf(pParams->szError, 8192, "Error ParseStreamXObject: wrong offset of object no. %d -> %d\n", objNum, pParams->myObjsTable[objNum]->Obj.Offset);
		myShowErrorMessage(pParams, pParams->szError, 1);
		retValue = 0;
		goto uscita;
	}

	pParams->blockCurPos = 0;

	c = pParams->myBlock[pParams->blockCurPos++];
	if ( (c != '\n' && c != '\r' && c != ' ' && c != '\t' && c != '\f' && c != '\b' && c != '\0') )
	{
		snprintf(pParams->szError, 8192, "Error ParseStreamXObject: object no. %d; expected space, found '%c'\n", objNum, c);
		myShowErrorMessage(pParams, pParams->szError, 1);
		retValue = 0;
		goto uscita;
	}

	mynumstacklist_Init( &(pParams->myNumStack) );

	GetNextToken(pParams);

	if ( !contentxobj(pParams) )
	{
		retValue = 0;
		goto uscita;
	}

uscita:

	mynumstacklist_Free( &(pParams->myNumStack) );

	return retValue;
}

int ParseCMapStream(Params *pParams, int objNum, unsigned char *pszDecodedStream, size_t DecodedStreamSize)
{
	int retValue = 1;

	uint32_t myValue;

	uint32_t base;
	int len;
	int i;
	char c;

	int bCodeSpaceRangeState;
	uint32_t codeSpaceRange1 = -1;
	uint32_t codeSpaceRange2 = -1;
	int nCountCodeSpaceRangeValues = 0;

	int bCidRangeState;
	uint32_t cidRange1 = -1;
	uint32_t cidRange2 = -1;
	uint32_t cidRange3 = -1;
	int nCountCidRangeValues = 0;

	int bCidCharState;
	uint32_t cidChar1 = -1;
	uint32_t cidChar2 = -1;
	int nCountCidCharValues;

	int bNotdefRangeState;
	uint32_t notdefRange1 = -1;
	uint32_t notdefRange2 = -1;
	uint32_t notdefRange3 = -1;
	int nCountNotDefRangeValues = 0;

	int bNotdefCharState;
	uint32_t notdefChar1 = -1;
	uint32_t notdefChar2 = -1;
	int nCountNotDefCharValues = 0;

	int bBfCharState;
	uint32_t bfChar1 = 0;
	uint32_t bfChar2 = 0;
	int nCountBfCharValues = 0;

	int bBfRangeState;
	uint32_t bfRange1 = 0;
	uint32_t bfRange2 = 0;
	uint32_t bfRange3 = 0;
	int nCountBfRangeValues = 0;

	int lastInteger = 0;
	int idxCodeSpace = 0;

	int nRes;
	size_t tnameLen;
	uint32_t nDataSize;
	uint32_t bContentAlreadyProcessed;

	uint32_t codepoint;
	uint16_t lead;
	uint16_t trail;

	pParams->nCurrentParsingLengthObj = 0;
	pParams->nCurrentParsingObj = (uint32_t)objNum;
	pParams->nCurrentObjNum = objNum;

	pParams->myBlockToUnicode = pszDecodedStream;
	pParams->blockLenToUnicode = DecodedStreamSize;
	pParams->blockCurPosToUnicode = 0;

	pParams->bStringIsDecoded = 1;

	pParams->pReadNextChar = ReadNextChar;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_CMAP_STREAM)
	wprintf(L"\n\nParseCMapStream(OBJ %d) -> START OF DECODED STREAM AFTER myInflate:\n", objNum);
	for ( unsigned long int k = 0; k < DecodedStreamSize; k++ )
	{
		if ( pszDecodedStream[k] == '\0' )
			wprintf(L"\\0");
		else
			wprintf(L"%c", pszDecodedStream[k]);
	}
	wprintf(L"\nParseCMapStream(OBJ %d) -> END OF DECODED STREAM AFTER myInflate.\n\n", objNum);
	#endif

	bCodeSpaceRangeState = 0;
	bCidRangeState = 0;
	bCidCharState = 0;
	bNotdefRangeState = 0;
	bNotdefCharState = 0;

	bBfCharState = 0;
	bBfRangeState = 0;

	codepoint = lead = trail = 0;

	pParams->bHasCodeSpaceOneByte = pParams->bHasCodeSpaceTwoByte = 0;

	GetNextTokenFromToUnicodeStream(pParams);
	while ( T_EOF != pParams->myToken.Type )
	{
		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_CMAP_STREAM)
		PrintToken(&(pParams->myToken), '\t', '\0', 1);
		#endif

		switch ( pParams->myToken.Type )
		{
			case T_INT_LITERAL:
				lastInteger = pParams->myToken.vInt;
				break;
			case T_CONTENT_OP_begincodespacerange:
				if ( NULL != pParams->pCodeSpaceRangeArray )
				{
					free(pParams->pCodeSpaceRangeArray);
					pParams->pCodeSpaceRangeArray = NULL;
				}
				pParams->pCodeSpaceRangeArray = (CodeSpaceRange_t*)malloc(sizeof(CodeSpaceRange_t) * lastInteger);
				if ( NULL == pParams->pCodeSpaceRangeArray )
				{
					snprintf(pParams->szError, 8192, "ParseCMapStream: unable to allocate memory for pParams->pCodeSpaceRangeArray\n");
					myShowErrorMessage(pParams, pParams->szError, 1);
					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_CMAP_STREAM)
					wprintf(L"ParseCMapStream: unable to allocate memory for pParams->pCodeSpaceRangeArray\n");
					#endif
					retValue = 0;
					goto uscita;
				}
				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_CMAP_STREAM)
				else
				{
					wprintf(L"\tParseCMapStream 1: SUCCESSFULLY ALLOCATED %lu BYTES for pParams->pCodeSpaceRangeArray. lastInteger = %d\n", sizeof(CodeSpaceRange_t) * lastInteger, lastInteger);
				}
				#endif
				for ( int j = 0; j < lastInteger; j++ )
				{
					pParams->pCodeSpaceRangeArray[j].nFrom = 0;
					pParams->pCodeSpaceRangeArray[j].nTo = 0;
				}
				pParams->nCurrentFontCodeSpacesNum = lastInteger;
				idxCodeSpace = 0;

				bCodeSpaceRangeState = 1;
				codeSpaceRange1 = 0;
				codeSpaceRange2 = 0;
				nCountCodeSpaceRangeValues = 0;
				break;
			case T_CONTENT_OP_endcodespacerange:
				bCodeSpaceRangeState = 0;
				codeSpaceRange1 = 0;
				codeSpaceRange2 = 0;
				nCountCodeSpaceRangeValues = 0;
				break;
			case T_CONTENT_OP_begincidrange:
				bCidRangeState = 1;
				cidRange1 = 0;
				cidRange2 = 0;
				cidRange3 = 0;
				nCountCidRangeValues = 0;
				break;
			case T_CONTENT_OP_endcidrange:
				bCidRangeState = 0;
				cidRange1 = 0;
				cidRange2 = 0;
				cidRange3 = 0;
				nCountCidRangeValues = 0;
				break;
			case T_CONTENT_OP_begincidchar:
				bCidCharState = 1;
				cidChar1 = 0;
				cidChar2 = 0;
				nCountCidCharValues = 0;
				break;
			case T_CONTENT_OP_endcidchar:
				bCidCharState = 0;
				cidChar1 = 0;
				cidChar2 = 0;
				nCountCidCharValues = 0;
				break;
			case T_CONTENT_OP_beginnotdefrange:
				bNotdefRangeState = 1;
				notdefRange1 = 0;
				notdefRange2 = 0;
				notdefRange3 = 0;
				nCountNotDefRangeValues = 0;
				break;
			case T_CONTENT_OP_endnotdefrange:
				bNotdefRangeState = 0;
				notdefRange1 = 0;
				notdefRange2 = 0;
				notdefRange3 = 0;
				nCountNotDefRangeValues = 0;
				break;
			case T_CONTENT_OP_beginnotdefchar:
				bNotdefCharState = 1;
				notdefChar1 = 0;
				notdefChar2 = 0;
				nCountNotDefCharValues = 0;
				break;
			case T_CONTENT_OP_endnotdefchar:
				bNotdefCharState = 0;
				notdefChar1 = 0;
				notdefChar2 = 0;
				nCountNotDefCharValues = 0;
				break;
			case T_CONTENT_OP_beginbfchar:
				bBfCharState = 1;
				bfChar1 = 0;
				bfChar2 = 0;
				nCountBfCharValues = 0;
				codepoint = lead = trail = 0;
				break;
			case T_CONTENT_OP_endbfchar:
				bBfCharState = 0;
				bfChar1 = 0;
				bfChar2 = 0;
				nCountBfCharValues = 0;
				codepoint = lead = trail = 0;
				break;
			case T_CONTENT_OP_beginbfrange:
				bBfRangeState = 1;
				bfRange1 = 0;
				bfRange2 = 0;
				bfRange3 = 0;
				nCountBfRangeValues = 0;
				codepoint = lead = trail = 0;
				break;
			case T_CONTENT_OP_endbfrange:
				bBfRangeState = 0;
				bfRange1 = 0;
				bfRange2 = 0;
				bfRange3 = 0;
				nCountBfRangeValues = 0;
				codepoint = lead = trail = 0;
				break;
			case T_STRING_HEXADECIMAL:
				myValue = 0;
				base = 1;
				len = strnlen(pParams->myToken.vString, 1024);
				for ( i = len - 1; i >= 0; i-- )
				{
					if ( pParams->myToken.vString[i] >= '0' && pParams->myToken.vString[i] <= '9' )
					{
						myValue += (pParams->myToken.vString[i] - 48) * base;
						base = base * 16;
					}
					else
					{
						c = toupper(pParams->myToken.vString[i]);
						if ( c >= 'A' && c <= 'F' )
						{
							myValue += (c - 55) * base;
							base = base * 16;
						}
					}
				}

				lead = 0;
				trail = 0;
				codepoint = 0;

				if ( 8 == len )
				{
					c = pParams->myToken.vString[0];
					if ( toupper(c) == 'D' )
					{
						c = pParams->myToken.vString[4];
						if ( toupper(c) == 'D' )
						{
							for ( i = 0; i < 4; i++ )
							{
								if ( pParams->myToken.vString[i] >= '0' && pParams->myToken.vString[i] <= '9' )
								{
									lead += (pParams->myToken.vString[i] - 48) * base;
									base = base * 16;
								}
								else
								{
									c = toupper(pParams->myToken.vString[i]);
									if ( c >= 'A' && c <= 'F' )
									{
										lead += (c - 55) * base;
										base = base * 16;
									}
								}
							}

							for ( i = 4; i < 8; i++ )
							{
								if ( pParams->myToken.vString[i] >= '0' && pParams->myToken.vString[i] <= '9' )
								{
									trail += (pParams->myToken.vString[i] - 48) * base;
									base = base * 16;
								}
								else
								{
									c = toupper(pParams->myToken.vString[i]);
									if ( c >= 'A' && c <= 'F' )
									{
										trail += (c - 55) * base;
										base = base * 16;
									}
								}
							}

							codepoint = getSurrogateCodePoint(lead, trail);
						}
					}
				}

				if ( bBfRangeState && nCountBfRangeValues >= 2 )
				{
					if ( codepoint > 0 )
						myValue = codepoint;
				}

				if ( bCodeSpaceRangeState )
				{
					if ( nCountCodeSpaceRangeValues < 1 )
					{
						codeSpaceRange1 = myValue;
						nCountCodeSpaceRangeValues++;
					}
					else
					{
						codeSpaceRange2 = myValue;

						if ( codeSpaceRange2 <= 0xFF )
						{
							pParams->bHasCodeSpaceOneByte = 1;
							pParams->pCodeSpaceRangeArray[idxCodeSpace].nNumBytes = 1;
						}
						else if ( codeSpaceRange2 <= 0xFFFF )
						{
							pParams->bHasCodeSpaceTwoByte = 1;
							pParams->pCodeSpaceRangeArray[idxCodeSpace].nNumBytes = 2;
						}
						else // Management of extended ranges > 0xFFFF (4 bytes / Surrogates UTF-16)
						{
							pParams->pCodeSpaceRangeArray[idxCodeSpace].nNumBytes = 4;

							#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_CMAP_STREAM)
							wprintf(L"ParseCMapStream: Detected 4-byte CodeSpace range (Unicode extension) -> 0x%08X - 0x%08X\n", codeSpaceRange1, codeSpaceRange2);
							#endif
						}

						pParams->pCodeSpaceRangeArray[idxCodeSpace].nFrom = codeSpaceRange1;
						pParams->pCodeSpaceRangeArray[idxCodeSpace].nTo = codeSpaceRange2;
						idxCodeSpace++;

						codeSpaceRange1 = 0;
						codeSpaceRange2 = 0;
						nCountCodeSpaceRangeValues = 0;
					}
				}
				else if ( bCidRangeState )
				{
					if ( nCountCidRangeValues < 1 )
					{
						cidRange1 = myValue;
						nCountCidRangeValues++;
					}
					else if ( nCountCidRangeValues < 2 )
					{
						cidRange2 = myValue;

						GetNextTokenFromToUnicodeStream(pParams);

						if ( T_INT_LITERAL == pParams->myToken.Type )
						{
							cidRange3 = pParams->myToken.vInt;
						}
						else
						{
							#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_CMAP_STREAM)
							wprintf(L"ERROR ParseCMapStream 1: expected T_INT_LITERAL\n");
							#endif
							snprintf(pParams->szError, 8192, "ERROR ParseCMapStream 1: expected T_INT_LITERAL\n");
							myShowErrorMessage(pParams, pParams->szError, 1);
							retValue = 0;
							goto uscita;
						}

						if ( cidRange1 <= 0xFFFF && cidRange2 <= 0xFFFF )
						{
							for ( uint32_t i = cidRange1; i <= cidRange2; i++ )
							{
								pParams->paCustomizedFont_CharSet[i] = cidRange3;

								#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_CMAP_STREAM)
								wprintf(L"ParseCMapStream: OK!!! ARRAY UNICODE -> pParams->paCustomizedFont_CharSet[%lu] = %u\n", i, cidRange3);
								#endif

								cidRange3++;
							}
						}
						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_CMAP_STREAM)
						else
						{
							wprintf(L"ParseCMapStream: CIDRANGE VALUES > 0xFFFF ARE NOT SUPPORTED FOR NOW -> cidRange1 = %u, cidRange2 = %u, cidRange3 = %u\n", cidRange1, cidRange2, cidRange3);
						}
						#endif

						cidRange1 = 0;
						cidRange2 = 0;
						cidRange3 = 0;
						nCountCidRangeValues = 0;
					}
				}
				else if ( bCidCharState )
				{
					if ( nCountCidCharValues < 1 )
					{
						cidChar1 = myValue;
						nCountCidCharValues++;

						GetNextTokenFromToUnicodeStream(pParams);

						if ( T_INT_LITERAL == pParams->myToken.Type )
						{
							cidChar2 = pParams->myToken.vInt;
						}
						else
						{
							#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_CMAP_STREAM)
							wprintf(L"ERROR ParseCMapStream 2: expected T_INT_LITERAL\n");
							#endif
							snprintf(pParams->szError, 8192, "ERROR ParseCMapStream 2: expected T_INT_LITERAL\n");
							myShowErrorMessage(pParams, pParams->szError, 1);
							retValue = 0;
							goto uscita;
						}

						if ( cidChar1 <= 0xFFFF )
						{
							pParams->paCustomizedFont_CharSet[cidChar1] = cidChar2;

							#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_CMAP_STREAM)
							wprintf(L"ParseCMapStream: OK!!! ARRAY UNICODE -> pParams->paCustomizedFont_CharSet[%lu] = %lu\n", cidChar1, cidChar2);
							#endif
						}
						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_CMAP_STREAM)
						else
						{
							wprintf(L"ParseCMapStream: CIDCHAR VALUES > 0xFFFF ARE NOT SUPPORTED FOR NOW -> cidChar1 = %lu, cidChar2 = %lu\n", cidChar1, cidChar2);
						}
						#endif

						cidChar1 = 0;
						cidChar2 = 0;
						nCountCidCharValues = 0;
					}
				}
				else if ( bNotdefRangeState )
				{
					if ( nCountNotDefRangeValues < 1 )
					{
						notdefRange1 = myValue;
						nCountNotDefRangeValues++;
					}
					else if ( nCountNotDefRangeValues < 2 )
					{
						notdefRange2 = myValue;

						GetNextTokenFromToUnicodeStream(pParams);

						if ( T_INT_LITERAL == pParams->myToken.Type )
						{
							notdefRange3 = pParams->myToken.vInt;
						}
						else
						{
							#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_CMAP_STREAM)
							wprintf(L"ERROR ParseCMapStream 3: expected T_INT_LITERAL\n");
							#endif
							snprintf(pParams->szError, 8192, "ERROR ParseCMapStream 3: expected T_INT_LITERAL\n");
							myShowErrorMessage(pParams, pParams->szError, 1);
							retValue = 0;
							goto uscita;
						}

						if ( notdefRange1 <= 0xFFFF && notdefRange2 <= 0xFFFF )
						{
							for ( uint32_t i = notdefRange1; i <= notdefRange2; i++ )
							{
								pParams->paCustomizedFont_CharSet[i] = notdefRange3;

								#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_CMAP_STREAM)
								wprintf(L"ParseCMapStream: OK!!! NOTDEFRANGE -> pParams->paCustomizedFont_CharSet[%lu] = %lu\n", i, notdefRange3);
								#endif

								notdefRange3++;
							}
						}
						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_CMAP_STREAM)
						else
						{
							wprintf(L"ParseCMapStream: NOTDEFRANGE VALUES > 0xFFFF ARE NOT SUPPORTED FOR NOW -> notdefRange1 = %lu, notdefRange2 = %lu, notdefRange3 = %lu\n", notdefRange1, notdefRange2, notdefRange3);
						}
						#endif

						notdefRange1 = 0;
						notdefRange2 = 0;
						notdefRange3 = 0;
						nCountNotDefRangeValues = 0;
					}
				}
				else if ( bNotdefCharState )
				{
					if ( nCountNotDefCharValues < 1 )
					{
						notdefChar1 = myValue;
						nCountNotDefCharValues++;

						GetNextTokenFromToUnicodeStream(pParams);

						if ( T_INT_LITERAL == pParams->myToken.Type )
						{
							notdefChar2 = pParams->myToken.vInt;
						}
						else
						{
							#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_CMAP_STREAM)
							wprintf(L"ERROR ParseCMapStream 4: expected T_INT_LITERAL\n");
							#endif
							snprintf(pParams->szError, 8192, "ERROR ParseCMapStream 4: expected T_INT_LITERAL\n");
							myShowErrorMessage(pParams, pParams->szError, 1);
							retValue = 0;
							goto uscita;
						}

						if ( notdefChar1 <= 0xFFFF )
						{
							pParams->paCustomizedFont_CharSet[cidChar1] = notdefChar2;

							#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_CMAP_STREAM)
							wprintf(L"ParseCMapStream: OK!!! NOTDEFCHAR -> pParams->paCustomizedFont_CharSet[%lu] = %lu\n", notdefChar1, notdefChar2);
							#endif
						}
						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_CMAP_STREAM)
						else
						{
							wprintf(L"ParseCMapStream: NOTDEFCHAR VALUES > 0xFFFF ARE NOT SUPPORTED FOR NOW -> notdefChar1 = %lu, notdefChar2 = %lu\n", notdefChar1, notdefChar2);
						}
						#endif

						notdefChar1 = 0;
						notdefChar2 = 0;
						nCountNotDefCharValues = 0;
					}
				}
				else if ( bBfCharState )
				{
					if ( nCountBfCharValues < 1 )
					{
						bfChar1 = myValue;
						nCountBfCharValues++;

						GetNextTokenFromToUnicodeStream(pParams);

						if ( T_STRING_HEXADECIMAL == pParams->myToken.Type )
						{
							myValue = 0;
							base = 1;
							len = strnlen(pParams->myToken.vString, 1024);
							for ( i = len - 1; i >= 0; i-- )
							{
								if ( pParams->myToken.vString[i] >= '0' && pParams->myToken.vString[i] <= '9' )
								{
									myValue += (pParams->myToken.vString[i] - 48) * base;
									base = base * 16;
								}
								else
								{
									c = toupper(pParams->myToken.vString[i]);
									if ( c >= 'A' && c <= 'F' )
									{
										myValue += (c - 55) * base;
										base = base * 16;
									}
								}
							}

							if ( codepoint > 0 )
								myValue = codepoint;

							bfChar2 = myValue;

							if ( bfChar1 <= 0xFFFF )
							{
								pParams->paCustomizedFont_CharSet[bfChar1] = bfChar2;

								#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_CMAP_STREAM)
								wprintf(L"ParseCMapStream: OK!!! BFCHAR -> pParams->paCustomizedFont_CharSet[%lu] = %lu\n", bfChar1, bfChar2);
								#endif
							}
							#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_CMAP_STREAM)
							else
							{
								wprintf(L"ParseCMapStream: BFCHAR VALUES > 0xFFFF ARE NOT SUPPORTED FOR NOW -> bfChar1 = %lu, bfChar2 = %lu\n", bfChar1, bfChar2);
							}
							#endif

							bfChar1 = 0;
							bfChar2 = 0;
							nCountBfCharValues = 0;
						}
						else if ( T_NAME == pParams->myToken.Type )
						{
							tnameLen = strnlen(pParams->myToken.vString, 4096);
							nRes = htFind(&(pParams->myCharSetHashTable), pParams->myToken.vString, tnameLen + sizeof(char), (void*)&bfChar2, &nDataSize, &bContentAlreadyProcessed);
							if ( nRes >= 0 ) // TROVATO
							{
								pParams->paCustomizedFont_CharSet[bfChar1] = bfChar2;

								#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_CMAP_STREAM)
								wprintf(L"ParseCMapStream: OK!!! BFCHAR -> pParams->paCustomizedFont_CharSet[%lu] = %d -> (%s)\n", bfChar1, bfChar2, pParams->myToken.vString);
								#endif
							}
							#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_TOUNICODE_STREAM)
							else
							{
								wprintf(L"ParseCMapStream: BFCHAR -> KEY(%s) NOT FOUND\n", pParams->myToken.vString);
							}
							#endif
						}
						else
						{
							#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_CMAP_STREAM)
							wprintf(L"ERROR ParseCMapStream: expected T_STRING_HEXADECIMAL or T_NAME\n");
							#endif
							snprintf(pParams->szError, 8192, "ERROR ParseCMapStream: expected T_STRING_HEXADECIMAL or T_NAME\n");
							myShowErrorMessage(pParams, pParams->szError, 1);
							retValue = 0;
							goto uscita;
						}
					}
				}
				else if ( bBfRangeState )
				{
					if ( nCountBfRangeValues < 1 )
					{
						bfRange1 = myValue;
						nCountBfRangeValues++;
					}
					else if ( nCountBfRangeValues < 2 )
					{
						bfRange2 = myValue;
						nCountBfRangeValues++;
					}
					else
					{
						bfRange3 = myValue;

						if ( bfRange1 <= 0xFFFF && bfRange2 <= 0xFFFF )
						{
							for ( uint32_t i = bfRange1; i <= bfRange2; i++ )
							{
								pParams->paCustomizedFont_CharSet[i] = bfRange3;

								#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_CMAP_STREAM)
								wprintf(L"ParseCMapStream: OK!!! BFRANGE -> pParams->paCustomizedFont_CharSet[%lu] = %lu\n", i, bfRange3);
								#endif

								bfRange3++;
							}
						}
						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_CMAP_STREAM)
						else
						{
							wprintf(L"ParseCMapStream: BFRANGE VALUES > 0xFFFF ARE NOT SUPPORTED FOR NOW -> bfRange1 = %lu, bfRange2 = %lu, bfRange3 = %lu\n", bfRange1, bfRange2, bfRange3);
						}
						#endif

						bfRange1 = 0;
						bfRange2 = 0;
						bfRange3 = 0;
						nCountBfRangeValues = 0;
					}
				}

				break;
			case T_QOPAREN:
				if ( bCidRangeState )
				{
					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_CMAP_STREAM)
					wprintf(L"ParseCMapStream: CIDFRANGE VALUES INSIDE AN ARRAY ARE NOT SUPPORTED FOR NOW.\n");
					#endif

					cidRange1 = 0;
					cidRange2 = 0;
					cidRange3 = 0;
					bCidRangeState = 0;
				}
				break;
			case T_ERROR:
			case T_VOID_STRING:
				retValue = 0;
				goto uscita;
				break;
			default:
				break;
		}

		GetNextTokenFromToUnicodeStream(pParams);
	}

uscita:
	pParams->bStringIsDecoded = 1;
	return retValue;
}

// Converts a hexadecimal string (e.g. "0915094D0915") into a sequence
// of wchar t decoding UTF-16BE (1, 2 or N units, managing surrogates).
// Returns a attached string with calloc(n+1) and writes the length
// in *outLen. Returns NULL in case of error.
// The caller must free() the result.
//
static wchar_t *ParseUTF16BEHexToWcharSeq(const char *hex, size_t hexLen, size_t *outLen)
{
    if (outLen) *outLen = 0;
    if (hex == NULL || hexLen == 0) return NULL;
    if (hexLen % 4 != 0) return NULL; /* must be multiple of 4 digits */

    size_t nUnits = hexLen / 4;
    wchar_t *seq = (wchar_t *)calloc(nUnits + 1, sizeof(wchar_t));
    if (seq == NULL) return NULL;

    size_t i = 0, out = 0;
    while (i + 3 < hexLen)
    {
        // Deciding 4 digits hex -> uint16 
        unsigned int v = 0;
        int ok = 1;
        for (size_t j = 0; j < 4; j++)
        {
            char ch = hex[i + j];
            v <<= 4;
            if      (ch >= '0' && ch <= '9') v |= (unsigned int)(ch - '0');
            else if (ch >= 'A' && ch <= 'F') v |= (unsigned int)(ch - 'A' + 10);
            else if (ch >= 'a' && ch <= 'f') v |= (unsigned int)(ch - 'a' + 10);
            else { ok = 0; break; }
        }
        if (!ok) { free(seq); return NULL; }
        i += 4;

        // Surrogate high? Try reading the bass. 
        if (v >= 0xD800u && v <= 0xDBFFu && i + 3 < hexLen)
        {
            unsigned int v2 = 0;
            int ok2 = 1;
            for (size_t j = 0; j < 4; j++)
            {
                char ch = hex[i + j];
                v2 <<= 4;
                if      (ch >= '0' && ch <= '9') v2 |= (unsigned int)(ch - '0');
                else if (ch >= 'A' && ch <= 'F') v2 |= (unsigned int)(ch - 'A' + 10);
                else if (ch >= 'a' && ch <= 'f') v2 |= (unsigned int)(ch - 'a' + 10);
                else { ok2 = 0; break; }
            }
            if (ok2 && v2 >= 0xDC00u && v2 <= 0xDFFFu)
            {
                unsigned int cp = 0x10000u
                    + (((unsigned int)(v  - 0xD800u)) << 10)
                    +  ((unsigned int)(v2 - 0xDC00u));
                seq[out++] = (wchar_t)cp;
                i += 4;
                continue;
            }
        }

        seq[out++] = (wchar_t)v;
    }
    seq[out] = 0;
    if (outLen) *outLen = out;
    return seq;
}

int ParseToUnicodeStream(Params *pParams, int objNum, unsigned char *pszDecodedStream, size_t DecodedStreamSize)
{
	int retValue = 1;

	int nRes;
	size_t tnameLen;
	uint32_t nDataSize;
	uint32_t bContentAlreadyProcessed;

	uint32_t myValue;
	uint32_t base;
	int len;
	int i;
	char c;

	uint32_t codepoint;
	uint16_t lead;
	uint16_t trail;

	int bCodeSpaceRangeState;
	uint32_t codeSpaceRange1 = -1;
	uint32_t codeSpaceRange2 = -1;
	int nCountCodeSpaceRangeValues = 0;

	int bBfCharState;
	uint32_t bfChar1 = 0;
	uint32_t bfChar2 = 0;
	int nCountBfCharValues = 0;

	int bBfRangeState;
	uint32_t bfRange1 = 0;
	uint32_t bfRange2 = 0;
	uint32_t bfRange3 = 0;
	int nCountBfRangeValues = 0;

	int lastInteger = 0;
	int idxCodeSpace = 0;

	pParams->nCurrentParsingLengthObj = 0;
	pParams->nCurrentParsingObj = (uint32_t)objNum;
	pParams->nCurrentObjNum = objNum;

	pParams->myBlockToUnicode = pszDecodedStream;
	pParams->blockLenToUnicode = DecodedStreamSize;
	pParams->blockCurPosToUnicode = 0;

	pParams->bStringIsDecoded = 1;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_TOUNICODE_STREAM)
	wprintf(L"\n\nParseToUnicodeStream(OBJ %d) -> START OF DECODED STREAM AFTER myInflate:\n", objNum);
	for ( unsigned long int k = 0; k < DecodedStreamSize; k++ )
	{
		if ( pszDecodedStream[k] == '\0' )
			wprintf(L"\\0");
		else
			wprintf(L"%c", pszDecodedStream[k]);
	}
	wprintf(L"\nParseToUnicodeStream(OBJ %d) -> END OF DECODED STREAM AFTER myInflate.\n\n", objNum);
	#endif

	pParams->pReadNextChar = ReadNextChar;

	bCodeSpaceRangeState = 0;
	bBfCharState = 0;
	bBfRangeState = 0;

	codepoint = lead = trail = 0;

	pParams->bHasCodeSpaceOneByte = pParams->bHasCodeSpaceTwoByte = 0;

	GetNextTokenFromToUnicodeStream(pParams);
	while ( T_EOF != pParams->myToken.Type )
	{
		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_TOUNICODE_STREAM)
		PrintToken(&(pParams->myToken), '\t', '\0', 1);
		#endif

		switch ( pParams->myToken.Type )
		{
			case T_INT_LITERAL:
				lastInteger = pParams->myToken.vInt;
				break;
			case T_CONTENT_OP_begincodespacerange:
				if ( NULL != pParams->pCodeSpaceRangeArray )
				{
					free(pParams->pCodeSpaceRangeArray);
					pParams->pCodeSpaceRangeArray = NULL;
				}
				pParams->pCodeSpaceRangeArray = (CodeSpaceRange_t*)malloc(sizeof(CodeSpaceRange_t) * lastInteger);
				if ( NULL == pParams->pCodeSpaceRangeArray )
				{
					snprintf(pParams->szError, 8192, "ParseToUnicodeStream: unable to allocate memory for pParams->pCodeSpaceRangeArray\n");
					myShowErrorMessage(pParams, pParams->szError, 1);
					//fwprintf(pParams->fpErrors, L"ParseToUnicodeStream: impossible to allocate memory for pParams->pCodeSpaceRangeArray\n");
					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_TOUNICODE_STREAM)
					wprintf(L"ParseToUnicodeStream: unable to allocate memory for pParams->pCodeSpaceRangeArray\n");
					#endif
					retValue = 0;
					goto uscita;
				}
				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_TOUNICODE_STREAM)
				else
				{
					wprintf(L"\tParseToUnicodeStream 1: SUCCESSFULLY ALLOCATED %lu BYTES for pParams->pCodeSpaceRangeArray. lastInteger = %d\n", sizeof(CodeSpaceRange_t) * lastInteger, lastInteger);
				}
				#endif
				for ( int j = 0; j < lastInteger; j++ )
				{
					pParams->pCodeSpaceRangeArray[j].nFrom = 0;
					pParams->pCodeSpaceRangeArray[j].nTo = 0;
				}
				pParams->nCurrentFontCodeSpacesNum = lastInteger;
				idxCodeSpace = 0;

				bCodeSpaceRangeState = 1;
				codeSpaceRange1 = 0;
				codeSpaceRange2 = 0;
				nCountCodeSpaceRangeValues = 0;
				break;
			case T_CONTENT_OP_endcodespacerange:
				bCodeSpaceRangeState = 0;
				codeSpaceRange1 = 0;
				codeSpaceRange2 = 0;
				nCountCodeSpaceRangeValues = 0;
				break;
			case T_CONTENT_OP_beginbfchar:
				bBfCharState = 1;
				bfChar1 = 0;
				bfChar2 = 0;
				nCountBfCharValues = 0;
				codepoint = lead = trail = 0;
				break;
			case T_CONTENT_OP_endbfchar:
				bBfCharState = 0;
				bfChar1 = 0;
				bfChar2 = 0;
				nCountBfCharValues = 0;
				codepoint = lead = trail = 0;
				break;
			case T_CONTENT_OP_beginbfrange:
				bBfRangeState = 1;
				bfRange1 = 0;
				bfRange2 = 0;
				bfRange3 = 0;
				nCountBfRangeValues = 0;
				codepoint = lead = trail = 0;
				break;
			case T_CONTENT_OP_endbfrange:
				bBfRangeState = 0;
				bfRange1 = 0;
				bfRange2 = 0;
				bfRange3 = 0;
				nCountBfRangeValues = 0;
				codepoint = lead = trail = 0;
				break;
			case T_STRING_HEXADECIMAL:
				myValue = 0;
				base = 1;
				len = strnlen(pParams->myToken.vString, 1024);
				for ( i = len - 1; i >= 0; i-- )
				{
					if ( pParams->myToken.vString[i] >= '0' && pParams->myToken.vString[i] <= '9' )
					{
						myValue += (pParams->myToken.vString[i] - 48) * base;
						base = base * 16;
					}
					else
					{
						c = toupper(pParams->myToken.vString[i]);
						if ( c >= 'A' && c <= 'F' )
						{
							myValue += (c - 55) * base;
							base = base * 16;
						}
					}
				}

				if ( bBfRangeState && nCountBfRangeValues >= 2 )
				{
					lead = 0;
					trail = 0;
					codepoint = 0;

					if ( 8 == len )
					{
						c = pParams->myToken.vString[0];
						if ( toupper(c) == 'D' )
						{
							c = pParams->myToken.vString[4];
							if ( toupper(c) == 'D' )
							{
								for ( i = 0; i < 4; i++ )
								{
									if ( pParams->myToken.vString[i] >= '0' && pParams->myToken.vString[i] <= '9' )
									{
										lead += (pParams->myToken.vString[i] - 48) * base;
										base = base * 16;
									}
									else
									{
										c = toupper(pParams->myToken.vString[i]);
										if ( c >= 'A' && c <= 'F' )
										{
											lead += (c - 55) * base;
											base = base * 16;
										}
									}
								}

								for ( i = 4; i < 8; i++ )
								{
									if ( pParams->myToken.vString[i] >= '0' && pParams->myToken.vString[i] <= '9' )
									{
										trail += (pParams->myToken.vString[i] - 48) * base;
										base = base * 16;
									}
									else
									{
										c = toupper(pParams->myToken.vString[i]);
										if ( c >= 'A' && c <= 'F' )
										{
											trail += (c - 55) * base;
											base = base * 16;
										}
									}
								}

								codepoint = getSurrogateCodePoint(lead, trail);
							}
						}
					}

					if ( codepoint > 0 )
						myValue = codepoint;

					lead = 0;
					trail = 0;
					codepoint = 0;
				}

				if ( bCodeSpaceRangeState )
				{
					if ( nCountCodeSpaceRangeValues < 1 )
					{
						codeSpaceRange1 = myValue;
						nCountCodeSpaceRangeValues++;
					}
					else
					{
						codeSpaceRange2 = myValue;

						if ( codeSpaceRange2 <= 0xFF )
						{
							pParams->bHasCodeSpaceOneByte = 1;
							pParams->pCodeSpaceRangeArray[idxCodeSpace].nNumBytes = 1;
						}
						else if ( codeSpaceRange2 <= 0xFFFF )
						{
							pParams->bHasCodeSpaceTwoByte = 1;
							pParams->pCodeSpaceRangeArray[idxCodeSpace].nNumBytes = 2;
						}
						else // Recognition extended to 4 bytes for the eastern Unicode extension
						{
							pParams->pCodeSpaceRangeArray[idxCodeSpace].nNumBytes = 4;
						}

						pParams->pCodeSpaceRangeArray[idxCodeSpace].nFrom = codeSpaceRange1;
						pParams->pCodeSpaceRangeArray[idxCodeSpace].nTo = codeSpaceRange2;
						idxCodeSpace++;

						codeSpaceRange1 = 0;
						codeSpaceRange2 = 0;
						nCountCodeSpaceRangeValues = 0;
					}
				}
				else if ( bBfCharState )
				{
					if ( nCountBfCharValues < 1 )
					{
						bfChar1 = myValue;
						nCountBfCharValues++;

						GetNextTokenFromToUnicodeStream(pParams);

					if ( T_STRING_HEXADECIMAL == pParams->myToken.Type )
					{
						size_t seqLen = 0;
						wchar_t *seq = ParseUTF16BEHexToWcharSeq(pParams->myToken.vString, strnlen(pParams->myToken.vString, 1024), &seqLen);

						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_TOUNICODE_STREAM)
						if ( bfChar1 <= 0xFFFF && seq != NULL && seqLen > 0 )
							wprintf(L"[ToUnicode] CID %u -> U+%04X (seqLen=%zu)\n", (unsigned)bfChar1, (unsigned)seq[0], seqLen);
						#endif

						if ( bfChar1 <= 0xFFFF )
						{
							// Clear any previous sequence
							if ( pParams->sequences != NULL && pParams->sequences[bfChar1] != NULL )
							{
								free(pParams->sequences[bfChar1]);
								pParams->sequences[bfChar1] = NULL;
							}

							if ( seq != NULL && seqLen > 0 )
							{
								// Noncharacter filter on the PRIMO code point
								if ( seqLen == 1 && (seq[0] == 0xFFFF || seq[0] == 0xFFFE) )
									seq[0] = L' ';

								pParams->paCustomizedFont_CharSet[bfChar1] = seq[0];

								if ( seqLen > 1 )
								{
									if ( NULL == pParams->sequences )
										pParams->sequences = (wchar_t**)calloc(0x10000, sizeof(wchar_t*));
									if ( NULL != pParams->sequences )
										pParams->sequences[bfChar1] = seq;  // saves the entire sequence
									else
										free(seq);
								}
								else
								{
									free(seq);
									seq = NULL;
								}

								#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_TOUNICODE_STREAM)
								wprintf(L"ParseToUnicodeStream: BFCHAR -> CharSet[%u] = U+%04X (seqLen=%zu)\n", bfChar1, (unsigned)pParams->paCustomizedFont_CharSet[bfChar1], seqLen);
								#endif
							}
							else
							{
								pParams->paCustomizedFont_CharSet[bfChar1] = 0xFFFD;
								if ( seq ) { free(seq); seq = NULL; }
								#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_TOUNICODE_STREAM)
								wprintf(L"ParseToUnicodeStream: BFCHAR -> CharSet[%u] = 0xFFFD (parse failed)\n", bfChar1);
								#endif
							}
						}
						else
						{
							if ( seq ) { free(seq); seq = NULL; }
						}

						bfChar1 = 0; bfChar2 = 0; nCountBfCharValues = 0;
					}
					else if ( T_NAME == pParams->myToken.Type )
						{
							tnameLen = strnlen(pParams->myToken.vString, 4096);
							nRes = htFind(&(pParams->myCharSetHashTable), pParams->myToken.vString, tnameLen + sizeof(char), (void*)&bfChar2, &nDataSize, &bContentAlreadyProcessed);
							if ( nRes >= 0 ) // TROVATO - FOUND
							{
								pParams->paCustomizedFont_CharSet[bfChar1] = bfChar2;

								#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_TOUNICODE_STREAM)
								wprintf(L"ParseToUnicodeStream: OK!!! BFCHAR -> pParams->paCustomizedFont_CharSet[%lu] = %u -> (%s)\n", bfChar1, bfChar2, pParams->myToken.vString);
								#endif
							}
							#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_TOUNICODE_STREAM)
							else
							{
								wprintf(L"ParseToUnicodeStream: BFCHAR -> KEY(%s) NOT FOUND\n", pParams->myToken.vString);
							}
							#endif
						}
						else
						{
							#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_TOUNICODE_STREAM)
							wprintf(L"ERROR ParseToUnicodeStream: expected T_STRING_HEXADECIMAL or T_NAME\n");
							#endif
							snprintf(pParams->szError, 8192, "ERROR ParseToUnicodeStream: expected T_STRING_HEXADECIMAL or T_NAME\n");
							myShowErrorMessage(pParams, pParams->szError, 1);
							retValue = 0;
							goto uscita;
						}
					}
				}
				else if ( bBfRangeState )
				{
					if ( nCountBfRangeValues < 1 )
					{
						bfRange1 = myValue;
						nCountBfRangeValues++;
					}
					else if ( nCountBfRangeValues < 2 )
					{
						bfRange2 = myValue;
						nCountBfRangeValues++;
					}
					else
					{
						bfRange3 = myValue;

						// Destination with more than 4 hexadecimal digits (e.g., <00660069> = "fi"): these are multiple UTF-16 units,
						// not a single number. It should be treated as a sequence of characters (ligatures such as ff, fi, fl...).
						{
							size_t destLen = strnlen(pParams->myToken.vString, 1024);
							size_t seqLen = 0;
							wchar_t *seqDest = NULL;

							if ( destLen > 4 && bfRange1 <= 0xFFFF && bfRange2 <= 0xFFFF && bfRange2 >= bfRange1 && pParams->sequences != NULL )
								seqDest = ParseUTF16BEHexToWcharSeq(pParams->myToken.vString, destLen, &seqLen);

							if ( seqDest != NULL && seqLen > 1 )
							{
								for ( uint32_t idx = bfRange1; idx <= bfRange2; idx++ )
								{
									wchar_t *pCopy = (wchar_t*)calloc(seqLen + 1, sizeof(wchar_t));

									if ( NULL == pCopy )
										break;

									memcpy(pCopy, seqDest, seqLen * sizeof(wchar_t));
									pCopy[seqLen - 1] += (wchar_t)(idx - bfRange1);   // as per specification: the last unit is incremented

									if ( pParams->sequences[idx] != NULL )
										free(pParams->sequences[idx]);

									pParams->paCustomizedFont_CharSet[idx] = pCopy[0];
									pParams->sequences[idx] = pCopy;
								}

								free(seqDest);
								seqDest = NULL;

								bfRange1 = 0;
								bfRange2 = 0;
								bfRange3 = 0;
								nCountBfRangeValues = 0;
								break;
							}

							if ( seqDest != NULL )
								free(seqDest);
						}

						if ( bfRange1 <= 0xFFFF && bfRange2 <= 0xFFFF )
						{
							for ( uint32_t i = bfRange1; i <= bfRange2; i++ )
							{
								pParams->paCustomizedFont_CharSet[i] = bfRange3;

								#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_TOUNICODE_STREAM)
								wprintf(L"ParseToUnicodeStream: OK!!! BFRANGE -> pParams->paCustomizedFont_CharSet[%lu] = %u\n", i, bfRange3);
								#endif

								bfRange3++;
							}
						}
						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_TOUNICODE_STREAM)
						else
						{
							wprintf(L"ParseToUnicodeStream: BFRANGE VALUES > 0xFFFF ARE NOT SUPPORTED FOR NOW -> bfRange1 = %u, bfRange2 = %u, bfRange3 = %lu\n", bfRange1, bfRange2, bfRange3);
						}
						#endif

						bfRange1 = 0;
						bfRange2 = 0;
						bfRange3 = 0;
						nCountBfRangeValues = 0;
					}
				}
				break;
			case T_QOPAREN:
				if ( bBfRangeState )
				{
					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_TOUNICODE_STREAM)
					fprintf(stderr, "\n[BFRANGE-ARRAY-BEGIN] OBJ=%d RANGE=%04X..%04X\n", objNum, (unsigned)bfRange1, (unsigned)bfRange2);
					#endif

					if ( bfRange1 <= 0xFFFF && bfRange2 <= 0xFFFF && bfRange2 >= bfRange1 )
					{
						uint32_t curCid = bfRange1;

						GetNextTokenFromToUnicodeStream(pParams);   // first array element 

						while ( T_STRING_HEXADECIMAL == pParams->myToken.Type && curCid <= bfRange2 )
						{
							size_t seqLen = 0;
							wchar_t *seq = ParseUTF16BEHexToWcharSeq(pParams->myToken.vString, strnlen(pParams->myToken.vString, 1024), &seqLen);

							if ( seq != NULL && seqLen > 0 )
							{
								if ( seqLen == 1 && (seq[0] == 0xFFFF || seq[0] == 0xFFFE) )
									seq[0] = L' ';

								if ( pParams->sequences != NULL && pParams->sequences[curCid] != NULL )
								{
									free(pParams->sequences[curCid]);
									pParams->sequences[curCid] = NULL;
								}

								pParams->paCustomizedFont_CharSet[curCid] = seq[0];

								if ( seqLen > 1 )
								{
									if ( NULL == pParams->sequences )
										pParams->sequences = (wchar_t**)calloc(0x10000, sizeof(wchar_t*));
									if ( NULL != pParams->sequences )
										pParams->sequences[curCid] = seq;
									else
										free(seq);
								}
								else
								{
									free(seq);
									seq = NULL;
								}
							}
							else
							{
								pParams->paCustomizedFont_CharSet[curCid] = 0xFFFD;
								if (seq) { free(seq); seq = NULL; }
							}

							curCid++;
							GetNextTokenFromToUnicodeStream(pParams);
						}

						bfRange1 = 0; bfRange2 = 0; bfRange3 = 0;
						nCountBfRangeValues = 0;
						// bBfRangeState is NOT reset here: we are still in
						// beginbfrange... endbfrange and there may be more
						// entry (e.g.
						// It should be removed only in T CONTENT OP endbfrange.

						// The current token is already the one after the array
						// (typically ']' or the next bfRange1).
						// We skip the GetNextTokenFromToUnicodeStream at the bottom of the loop.
						continue;
					}
					else
					{
						wprintf(L"ParseToUnicodeStream: BFRANGE array with invalid range [%u..%u], skipping.\n", bfRange1, bfRange2);

						// Range not valid: to avoid endless loops we reset
						// The state. Any subsequent entries in the same
						// blockage will be lost, but the PDF is malformed.
						bfRange1 = 0; bfRange2 = 0; bfRange3 = 0;
						nCountBfRangeValues = 0;
						bBfRangeState = 0;
					}
				}
				break;
			case T_ERROR:
			case T_VOID_STRING:
				retValue = 0;
				goto uscita;
				break;
			default:
				break;
		}

		GetNextTokenFromToUnicodeStream(pParams);
	}

uscita:
	pParams->bStringIsDecoded = 1;
	return retValue;
}

int ParseCMapObject(Params *pParams, int objNum)
{
	int retValue = 1;

	unsigned char *pszDecodedStream = NULL;
	size_t DecodedStreamSize = 0;

	if ( objNum < 1 || objNum >= pParams->myPdfTrailer.Size )
	{
		retValue = 0;
		snprintf(pParams->szError, 8192, "Error ParseCMapObject: invalid objNum -> %d\n", objNum);
		myShowErrorMessage(pParams, pParams->szError, 1);
		goto uscita;
	}

	pParams->pReadNextChar = ReadNextChar;

	pParams->nCurrentParsingLengthObj = 0;
	pParams->nCurrentParsingObj = (uint32_t)objNum;
	pParams->nCurrentObjNum = objNum;

	pParams->nNumBytesReadFromCurrentStream = pParams->myObjsTable[objNum]->Obj.Offset;

	pParams->nObjToParse = objNum;

	if ( !LoadFirstBlock(pParams, objNum, "ParseCMapObject") )
	{
		retValue = 0;
		goto uscita;
	}

	mynumstacklist_Init( &(pParams->myNumStack) );

	GetNextToken(pParams);

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_TOUNICODE_STREAM)
	wprintf(L"\n**************************************************** START OF TO-UNICODE STREAM ******************************************************\n");
	#endif

	pParams->bStreamStateToUnicode = 1;
	if ( !contentobj(pParams) )
	{
		retValue = 0;
		goto uscita;
	}

	pszDecodedStream = getDecodedStream(pParams, &DecodedStreamSize, NULL);
	if ( NULL ==  pszDecodedStream )
	{
		retValue = 0;
		goto uscita;
	}

	mystringqueuelist_Free(&(pParams->CurrentContent.queueFilters));
	mydictionaryqueuelist_Free(&(pParams->CurrentContent.decodeParms));
	pParams->myDataDecodeParams.numFilter = 0;

	if ( STREAM_TYPE_TOUNICODE == pParams->bStreamType )
	{
		if ( !ParseToUnicodeStream(pParams, objNum, pszDecodedStream, DecodedStreamSize) )
		{
			retValue = 0;
			goto uscita;
		}
	}
	else // STREAM_TYPE_CMAP
	{
		if ( !ParseCMapStream(pParams, objNum, pszDecodedStream, DecodedStreamSize) )
		{
			retValue = 0;
			goto uscita;
		}
	}
	// ************************************************************************************************************************************************************

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_TOUNICODE_STREAM)
	wprintf(L"\n**************************************************** END OF TO-UNICODE STREAM ********************************************************\n");
	#endif

uscita:

	if ( NULL != pszDecodedStream )
	{
		free(pszDecodedStream);
		pszDecodedStream = NULL;
	}

	mystringqueuelist_Free(&(pParams->CurrentContent.queueFilters));
	mydictionaryqueuelist_Free(&(pParams->CurrentContent.decodeParms));
	pParams->myDataDecodeParams.numFilter = 0;

	mynumstacklist_Free( &(pParams->myNumStack) );

	return retValue;
}

int ParseCIDFontObject(Params *pParams, int objNum)
{
	int retValue = 1;

	if ( objNum < 1 || objNum >= pParams->myPdfTrailer.Size )
	{
		retValue = 0;
		snprintf(pParams->szError, 8192, "Error ParseCIDFontObject: invalid objNum -> %d\n", objNum);
		myShowErrorMessage(pParams, pParams->szError, 1);
		goto uscita;
	}

	pParams->pReadNextChar = ReadNextChar;

	pParams->nCurrentParsingLengthObj = 0;
	pParams->nCurrentParsingObj = (uint32_t)objNum;
	pParams->nCurrentObjNum = objNum;

	pParams->nNumBytesReadFromCurrentStream = pParams->myObjsTable[objNum]->Obj.Offset;

	pParams->nObjToParse = objNum;

	pParams->bParsingFontObj = 1;
	if ( !LoadFirstBlock(pParams, objNum, "ParseCIDFontObject") )
	{
		retValue = 0;
		goto uscita;
	}
	pParams->bParsingFontObj = 0;

	mynumstacklist_Init( &(pParams->myNumStack) );

	mynumstacklist_Init(&(pParams->myCurrFontWidthsStack));

	GetNextToken(pParams);

	if ( !cidfontobj(pParams) )
	{
		retValue = 0;
		goto uscita;
	}

uscita:

	mynumstacklist_Free(&(pParams->myCurrFontWidthsStack));

	mynumstacklist_Free( &(pParams->myNumStack) );

	return retValue;
}

int ParseEncryptObject(Params *pParams, int objNum)
{
	int retValue = 1;

	if ( objNum < 1 || objNum >= pParams->myPdfTrailer.Size )
	{
		retValue = 0;
		snprintf(pParams->szError, 8192, "Error ParseEncryptObject: invalid objNum -> %d\n", objNum);
		myShowErrorMessage(pParams, pParams->szError, 1);
		goto uscita;
	}

	pParams->pReadNextChar = ReadNextChar;

	pParams->nCurrentParsingLengthObj = 0;
	pParams->nCurrentParsingObj = (uint32_t)objNum;
	pParams->nCurrentObjNum = objNum;

	pParams->nNumBytesReadFromCurrentStream = pParams->myObjsTable[objNum]->Obj.Offset;

	pParams->nObjToParse = objNum;

	pParams->bParsingEncryptObj = 1;
	if ( !LoadFirstBlock(pParams, objNum, "ParseEncryptObject") )
	{
		retValue = 0;
		goto uscita;
	}
	pParams->bParsingEncryptObj = 0;

	mynumstacklist_Init( &(pParams->myNumStack) );

	mynumstacklist_Init(&(pParams->myCurrFontWidthsStack));

	GetNextToken(pParams);

	if ( !encryptobj(pParams) )
	{
		retValue = 0;
		goto uscita;
	}

	// Keep reference to the bytes of the first identifier of the trailer.
	if (pParams->pCryptoParams != NULL)
	{
		pParams->pCryptoParams->pID0 = pParams->myPdfTrailer.pID0Bytes;

		pParams->pCryptoParams->lenID0 = pParams->myPdfTrailer.lenID0;

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_ENCRYPT_OBJ)
		{
			PdfCryptoParams *cp = pParams->pCryptoParams;

			wprintf(L"\n===== CRYPTOGRAPHIC PDF PARAMETERS =====\n");
			wprintf(L"R = %d\n", cp->R);
			wprintf(L"V = %d\n", cp->V);
			wprintf(L"Length = %d bit\n", cp->keyLengthBits);
			wprintf(L"P = %d\n", (int)cp->P);

			wprintf(L"/O length = %lu bytes\n", (unsigned long)cp->lenO);
			wprintf(L"Length /U = %lu byte\n", (unsigned long)cp->lenU);
			wprintf(L"Length /ID[0] = %lu byte\n", (unsigned long)cp->lenID0);

			wprintf(L"=======================================\n\n");
		}
		#endif

		pParams->pCryptoParams->method = PDF_CRYPT_AUTO;
		pParams->pCryptoParams->target = PDF_CRYPT_TARGET_STREAM;
	}

uscita:

	mynumstacklist_Free( &(pParams->myNumStack) );

	return retValue;
}

static void FreeFontCacheEntry(FontCacheEntry *e)
{
    if (e)
    {
        if (e->pCodeSpaceRangeArray) free(e->pCodeSpaceRangeArray);
        if (e->paCustomizedFont_CharSet) free(e->paCustomizedFont_CharSet);
        if (e->sequences)
        {
            for (int j = 0; j < 0x10000; j++)
            {
                if (e->sequences[j]) free(e->sequences[j]);
            }
            free(e->sequences);
        }
        free(e);
    }
}

void FreeFontCache(Params *pParams)
{
    for (int i = 0; i < pParams->nFontCacheCount; i++)
    {
        FreeFontCacheEntry(pParams->myFontCache[i]);
        pParams->myFontCache[i] = NULL;
    }
    pParams->nFontCacheCount = 0;
}

void SaveFontCache(Params *pParams, int objNum)
{
    for (int i = 0; i < pParams->nFontCacheCount; i++) {
        if (pParams->myFontCache[i]->objNum == objNum) return; // Already in cache
    }
    int nSlot = pParams->nFontCacheCount;
    if (pParams->nFontCacheCount >= FONT_CACHE_SIZE)
    {
		// Cache full: remove the least recently used (LRU) entry. 
		// The current arrays are not in the cache (they were just created by ParseFontObject): no conflict.
        nSlot = 0;
        for (int i = 1; i < pParams->nFontCacheCount; i++)
        {
            if (pParams->myFontCache[i]->nLastUse < pParams->myFontCache[nSlot]->nLastUse)
                nSlot = i;
        }
        FreeFontCacheEntry(pParams->myFontCache[nSlot]);
        pParams->myFontCache[nSlot] = NULL;
    }

    FontCacheEntry *e = (FontCacheEntry*)malloc(sizeof(FontCacheEntry));
    if (!e)
    {
        // a free slot created by the recent deletion of an entry: we fill it with the last item to keep the array compact
        if (nSlot < pParams->nFontCacheCount)
        {
            pParams->myFontCache[nSlot] = pParams->myFontCache[pParams->nFontCacheCount - 1];
            pParams->myFontCache[pParams->nFontCacheCount - 1] = NULL;
            pParams->nFontCacheCount--;
        }
        return;
    }
    memset(e, 0, sizeof(FontCacheEntry));
    e->objNum = objNum;

    e->nCurrentFontSubtype = pParams->nCurrentFontSubtype;
    e->bEncodigArrayAlreadyInit = pParams->bEncodigArrayAlreadyInit;
    e->bCurrentFontHasDirectEncodingArray = pParams->bCurrentFontHasDirectEncodingArray;
    e->nCurrentEncodingObj = pParams->nCurrentEncodingObj;
    e->nToUnicodeStreamObjRef = pParams->nToUnicodeStreamObjRef;
    strncpy(e->szTemp, pParams->szTemp, MAX_STRLEN);
    e->nCurrentUseCMapRef = pParams->nCurrentUseCMapRef;
    strncpy(e->szUseCMap, pParams->szUseCMap, MAX_STRLEN);
    e->nCurrentFontCodeSpacesNum = pParams->nCurrentFontCodeSpacesNum;
    e->nCurrFontDescriptorRef = pParams->nCurrFontDescriptorRef;
    strncpy(e->szBaseFont, pParams->szBaseFont, 1024);
    strncpy(e->szCIDOrdering, pParams->szCIDOrdering, 64);
    e->nDescendantFontRef = pParams->nDescendantFontRef;
    e->dCurrFontSpaceWidth = pParams->dCurrFontSpaceWidth;
    e->dCurrFontSpaceWidthScaled = pParams->dCurrFontSpaceWidthScaled;
    e->dCurrFontAvgWidth = pParams->dCurrFontAvgWidth;
    e->dCurrFontMaxWidth = pParams->dCurrFontMaxWidth;
    e->dCurrFontLmWidth = pParams->dCurrFontLmWidth;
    e->dCurrFontLmWidthScaled = pParams->dCurrFontLmWidthScaled;
    e->dCurrFontUmWidth = pParams->dCurrFontUmWidth;
    e->dCurrFontUmWidthScaled = pParams->dCurrFontUmWidthScaled;
    e->bWisPresent = pParams->bWisPresent;
    e->nCurrFontWritingMode = pParams->nCurrFontWritingMode;
    e->nCurrentParsingFontWidthsArrayRef = pParams->nCurrentParsingFontWidthsArrayRef;
    e->bFontWidthsArrayState = pParams->bFontWidthsArrayState;
    e->nCurrentBaseFont = pParams->nCurrentBaseFont;
    e->bHasCodeSpaceTwoByte = pParams->bHasCodeSpaceTwoByte;
    e->bHasCodeSpaceOneByte = pParams->bHasCodeSpaceOneByte;
    e->dimCustomizedFont_CharSet = pParams->dimCustomizedFont_CharSet;
    e->bCurrParsingFontIsCIDFont = pParams->bCurrParsingFontIsCIDFont;
    e->bCurrFontSpaceWidthIsZero = pParams->bCurrFontSpaceWidthIsZero;
    e->nCurrentFontSubtype = pParams->nCurrentFontSubtype;
    e->bEncodigArrayAlreadyInit = pParams->bEncodigArrayAlreadyInit;
    e->bCurrentFontIdentityH = pParams->bCurrentFontIdentityH;

    if (pParams->pCodeSpaceRangeArray && pParams->nCurrentFontCodeSpacesNum > 0)
    {
        e->pCodeSpaceRangeArray = (CodeSpaceRange_t*)malloc(sizeof(CodeSpaceRange_t) * pParams->nCurrentFontCodeSpacesNum);
        if (e->pCodeSpaceRangeArray)
        {
            memcpy(e->pCodeSpaceRangeArray, pParams->pCodeSpaceRangeArray, sizeof(CodeSpaceRange_t) * pParams->nCurrentFontCodeSpacesNum);
        }
    }

    if (pParams->pCurrentEncodingArray == pParams->paCustomizedFont_CharSet)
		e->nEncodingArrayType = 0;
    else if (pParams->pCurrentEncodingArray == pParams->pArrayUnicode)
		e->nEncodingArrayType = 1;
    else if (pParams->pCurrentEncodingArray == pParams->aWIN_CharSet)
		e->nEncodingArrayType = 2;
    else if (pParams->pCurrentEncodingArray == pParams->aMAC_CharSet)
		e->nEncodingArrayType = 3;
    else if (pParams->pCurrentEncodingArray == pParams->aMACEXP_CharSet)
		e->nEncodingArrayType = 4;
    else if (pParams->pCurrentEncodingArray == pParams->aSTD_CharSet)
		e->nEncodingArrayType = 5;
    else
		e->nEncodingArrayType = 0;

    // ZERO-COPY: Let’s use pointers—let’s not copy!
    e->paCustomizedFont_CharSet = pParams->paCustomizedFont_CharSet;
    e->sequences = pParams->sequences;
    e->nNonNulLSequences = pParams->nNonNulLSequences;

    e->nLastUse = ++pParams->nFontCacheClock;
    if (nSlot == pParams->nFontCacheCount)
        pParams->nFontCacheCount++;
    pParams->myFontCache[nSlot] = e;
}

void RestoreFontCache(Params *pParams, FontCacheEntry *e)
{
    pParams->nCurrentFontSubtype = e->nCurrentFontSubtype;
    pParams->bEncodigArrayAlreadyInit = e->bEncodigArrayAlreadyInit;
    pParams->bCurrentFontHasDirectEncodingArray = e->bCurrentFontHasDirectEncodingArray;
    pParams->nCurrentEncodingObj = e->nCurrentEncodingObj;
    pParams->nToUnicodeStreamObjRef = e->nToUnicodeStreamObjRef;
    strncpy(pParams->szTemp, e->szTemp, MAX_STRLEN);
    pParams->nCurrentUseCMapRef = e->nCurrentUseCMapRef;
    strncpy(pParams->szUseCMap, e->szUseCMap, MAX_STRLEN);
    pParams->nCurrentFontCodeSpacesNum = e->nCurrentFontCodeSpacesNum;
    pParams->nCurrFontDescriptorRef = e->nCurrFontDescriptorRef;
    strncpy(pParams->szBaseFont, e->szBaseFont, 1024);
    strncpy(pParams->szCIDOrdering, e->szCIDOrdering, 64);
    pParams->nDescendantFontRef = e->nDescendantFontRef;
    pParams->dCurrFontSpaceWidth = e->dCurrFontSpaceWidth;
    pParams->dCurrFontSpaceWidthScaled = e->dCurrFontSpaceWidthScaled;
    pParams->dCurrFontAvgWidth = e->dCurrFontAvgWidth;
    pParams->dCurrFontMaxWidth = e->dCurrFontMaxWidth;
    pParams->dCurrFontLmWidth = e->dCurrFontLmWidth;
    pParams->dCurrFontLmWidthScaled = e->dCurrFontLmWidthScaled;
    pParams->dCurrFontUmWidth = e->dCurrFontUmWidth;
    pParams->dCurrFontUmWidthScaled = e->dCurrFontUmWidthScaled;
    pParams->bWisPresent = e->bWisPresent;
    pParams->nCurrFontWritingMode = e->nCurrFontWritingMode;
    pParams->nCurrentParsingFontWidthsArrayRef = e->nCurrentParsingFontWidthsArrayRef;
    pParams->bFontWidthsArrayState = e->bFontWidthsArrayState;
    pParams->nCurrentBaseFont = e->nCurrentBaseFont;
    pParams->bHasCodeSpaceTwoByte = e->bHasCodeSpaceTwoByte;
    pParams->bHasCodeSpaceOneByte = e->bHasCodeSpaceOneByte;
    pParams->dimCustomizedFont_CharSet = e->dimCustomizedFont_CharSet;
    pParams->bCurrParsingFontIsCIDFont = e->bCurrParsingFontIsCIDFont;
    pParams->bCurrFontSpaceWidthIsZero = e->bCurrFontSpaceWidthIsZero;
    pParams->bCurrentFontIdentityH = e->bCurrentFontIdentityH;

    if (pParams->pCodeSpaceRangeArray)
    {
        free(pParams->pCodeSpaceRangeArray);
        pParams->pCodeSpaceRangeArray = NULL;
    }
    if (e->pCodeSpaceRangeArray && e->nCurrentFontCodeSpacesNum > 0)
    {
        pParams->pCodeSpaceRangeArray = (CodeSpaceRange_t*)malloc(sizeof(CodeSpaceRange_t) * e->nCurrentFontCodeSpacesNum);
        if (pParams->pCodeSpaceRangeArray)
        {
            memcpy(pParams->pCodeSpaceRangeArray, e->pCodeSpaceRangeArray, sizeof(CodeSpaceRange_t) * e->nCurrentFontCodeSpacesNum);
        }
    }

    // FIRST, let's reset the pointers (ZERO-COPY)
    pParams->paCustomizedFont_CharSet = e->paCustomizedFont_CharSet;
    pParams->sequences = e->sequences;
    pParams->nNonNulLSequences = e->nNonNulLSequences;

    // THEN we derive pCurrentEncodingArray (which depends on the pointers that have just been restored)
    switch (e->nEncodingArrayType) {
        case 0: pParams->pCurrentEncodingArray = pParams->paCustomizedFont_CharSet; break;
        case 1: pParams->pCurrentEncodingArray = pParams->pArrayUnicode; break;
        case 2: pParams->pCurrentEncodingArray = pParams->aWIN_CharSet; break;
        case 3: pParams->pCurrentEncodingArray = pParams->aMAC_CharSet; break;
        case 4: pParams->pCurrentEncodingArray = pParams->aMACEXP_CharSet; break;
        case 5: pParams->pCurrentEncodingArray = pParams->aSTD_CharSet; break;
        default: pParams->pCurrentEncodingArray = pParams->paCustomizedFont_CharSet; break;
    }
}

// Free the current font's arrays only if they do NOT belong to the cache
// (cache full, or parsing failed): those in the cache are freed by FreeFontCache.
void FreeUncachedFontArrays(Params *pParams)
{
    if ( NULL == pParams->sequences && NULL == pParams->paCustomizedFont_CharSet )
        return;

    for (int i = 0; i < pParams->nFontCacheCount; i++)
    {
        if ( pParams->myFontCache[i]->sequences == pParams->sequences &&
             pParams->myFontCache[i]->paCustomizedFont_CharSet == pParams->paCustomizedFont_CharSet )
        {
            return; // belong to the cache
        }
    }

    FreeFontArrays(pParams);
}

void FreeFontArrays(Params *pParams)
{
    if (pParams->paCustomizedFont_CharSet != NULL)
    {
        free(pParams->paCustomizedFont_CharSet);
        pParams->paCustomizedFont_CharSet = NULL;
    }

    if (pParams->sequences != NULL)
    {
        for (int s = 0; s < 0x10000; s++)
        {
            if (pParams->sequences[s] != NULL)
            {
                free(pParams->sequences[s]);
                pParams->sequences[s] = NULL;
            }
        }
        free(pParams->sequences);
        pParams->sequences = NULL;
    }

    pParams->nNonNulLSequences = 0;
}

int ParseFontObject(Params *pParams, int objNum)
{
	int retValue = 1;

	if ( objNum < 1 || objNum >= pParams->myPdfTrailer.Size )
	{
		retValue = 0;
		snprintf(pParams->szError, 8192, "Error ParseFontObject: invalid objNum -> %d\n", objNum);
		myShowErrorMessage(pParams, pParams->szError, 1);
		goto uscita;
	}
	
    // Check Cache
    for (int i = 0; i < pParams->nFontCacheCount; i++)
    {
        if (pParams->myFontCache[i]->objNum == objNum)
        {
            pParams->nCurrentParsingFontObjNum = objNum;
            pParams->nCurrentObjNum = objNum;
            pParams->nObjToParse = objNum;
            pParams->myFontCache[i]->nLastUse = ++pParams->nFontCacheClock;
            FreeUncachedFontArrays(pParams);
            RestoreFontCache(pParams, pParams->myFontCache[i]);
            return 1;
        }
    }
    
    // CACHE MISS: Free the old arrays before allocating new ones
    FreeUncachedFontArrays(pParams);

    pParams->paCustomizedFont_CharSet = (wchar_t*)calloc(0x10000, sizeof(wchar_t));
    pParams->sequences = NULL;
    pParams->nNonNulLSequences = 0;
		
	pParams->pReadNextChar = ReadNextChar;

	pParams->nCurrentParsingLengthObj = 0;
	pParams->nCurrentParsingObj = (uint32_t)objNum;
	pParams->nCurrentObjNum = objNum;

	pParams->nNumBytesReadFromCurrentStream = pParams->myObjsTable[objNum]->Obj.Offset;

	pParams->nObjToParse = objNum;

	pParams->bParsingFontObj = 1;
	if ( !LoadFirstBlock(pParams, objNum, "ParseFontObject") )
	{
		retValue = 0;
		goto uscita;
	}
	pParams->bParsingFontObj = 0;

	pParams->bCurrentFontIdentityH = 0;

	mynumstacklist_Init( &(pParams->myNumStack) );

	mynumstacklist_Init(&(pParams->myCurrFontWidthsStack));

	GetNextToken(pParams);

	if ( !contentfontobj(pParams) )
	{
		retValue = 0;
		goto uscita;
	}

uscita:

	mynumstacklist_Free(&(pParams->myCurrFontWidthsStack));

	mynumstacklist_Free( &(pParams->myNumStack) );
	
    if (retValue == 1)
    {
        SaveFontCache(pParams, objNum);
    }

	return retValue;
}

int ParseGsObject(Params *pParams, int objNum)
{
	int retValue = 1;

	if ( objNum < 1 || objNum >= pParams->myPdfTrailer.Size )
	{
		retValue = 0;
		snprintf(pParams->szError, 8192, "Error ParseGsObject: invalid objNum -> %d\n", objNum);
		myShowErrorMessage(pParams, pParams->szError, 1);
		goto uscita;
	}

	pParams->pReadNextChar = ReadNextChar;

	pParams->nCurrentParsingLengthObj = 0;
	pParams->nCurrentParsingObj = (uint32_t)objNum;
	pParams->nCurrentObjNum = objNum;

	pParams->nNumBytesReadFromCurrentStream = pParams->myObjsTable[objNum]->Obj.Offset;

	pParams->nObjToParse = objNum;

	pParams->bParsingGsObj = 1;
	if ( !LoadFirstBlock(pParams, objNum, "ParseGsObject") )
	{
		retValue = 0;
		goto uscita;
	}
	pParams->bParsingGsObj = 0;

	mynumstacklist_Init( &(pParams->myNumStack) );

	GetNextToken(pParams);

	if ( !gsobj(pParams) )
	{
		retValue = 0;
		goto uscita;
	}

uscita:

	mynumstacklist_Free( &(pParams->myNumStack) );

	return retValue;
}

int ParseFontWidthsArray(Params *pParams, int objNum)
{
	int retValue = 1;

	if ( objNum < 1 || objNum >= pParams->myPdfTrailer.Size )
	{
		retValue = 0;
		snprintf(pParams->szError, 8192, "Error ParseFontWidthsArray: invalid objNum -> %d\n", objNum);
		myShowErrorMessage(pParams, pParams->szError, 1);
		goto uscita;
	}

	pParams->pReadNextChar = ReadNextChar;

	pParams->nCurrentParsingLengthObj = 0;
	pParams->nCurrentParsingObj = (uint32_t)objNum;
	pParams->nCurrentObjNum = objNum;

	pParams->nNumBytesReadFromCurrentStream = pParams->myObjsTable[objNum]->Obj.Offset;

	pParams->nObjToParse = objNum;

	if ( !LoadFirstBlock(pParams, objNum, "ParseFontWidthsArray") )
	{
		retValue = 0;
		goto uscita;
	}

	mynumstacklist_Init( &(pParams->myNumStack) );

	GetNextToken(pParams);

	if ( !widthsarrayobj(pParams) )
	{
		retValue = 0;
		goto uscita;
	}

uscita:

	mynumstacklist_Free( &(pParams->myNumStack) );

	return retValue;
}

int ParseFontDescriptorObject(Params *pParams, int objNum)
{
	int retValue = 1;

	if ( objNum < 1 || objNum >= pParams->myPdfTrailer.Size )
	{
		retValue = 0;
		snprintf(pParams->szError, 8192, "Error ParseFontDescriptorObject: invalid objNum -> %d\n", objNum);
		myShowErrorMessage(pParams, pParams->szError, 1);
		goto uscita;
	}

	pParams->pReadNextChar = ReadNextChar;

	pParams->nCurrentParsingLengthObj = 0;
	pParams->nCurrentParsingObj = (uint32_t)objNum;
	pParams->nCurrentObjNum = objNum;

	pParams->nNumBytesReadFromCurrentStream = pParams->myObjsTable[objNum]->Obj.Offset;

	pParams->nObjToParse = objNum;

	if ( !LoadFirstBlock(pParams, objNum, "ParseFontDescriptorObject") )
	{
		retValue = 0;
		goto uscita;
	}

	mynumstacklist_Init( &(pParams->myNumStack) );

	GetNextToken(pParams);

	if ( !fontdescriptorobj(pParams) )
	{
		retValue = 0;
		goto uscita;
	}

uscita:

	mynumstacklist_Free( &(pParams->myNumStack) );

	return retValue;
}

int ParseEncodingObject(Params *pParams, int objNum)
{
	int retValue = 1;

	if ( objNum < 1 || objNum >= pParams->myPdfTrailer.Size )
	{
		retValue = 0;
		snprintf(pParams->szError, 8192, "Error ParseEncodingObject: invalid objNum -> %d\n", objNum);
		myShowErrorMessage(pParams, pParams->szError, 1);
		goto uscita;
	}

	pParams->pReadNextChar = ReadNextChar;

	pParams->nCurrentParsingLengthObj = 0;
	pParams->nCurrentParsingObj = (uint32_t)objNum;
	pParams->nCurrentObjNum = objNum;

	pParams->nNumBytesReadFromCurrentStream = pParams->myObjsTable[objNum]->Obj.Offset;

	pParams->nObjToParse = objNum;

	if ( !LoadFirstBlock(pParams, objNum, "ParseEncodingObject") )
	{
		retValue = 0;
		goto uscita;
	}

	mynumstacklist_Init( &(pParams->myNumStack) );

	GetNextToken(pParams);

	if ( !encodingobj(pParams) )
	{
		retValue = 0;
		goto uscita;
	}

uscita:

	mynumstacklist_Free( &(pParams->myNumStack) );

	return retValue;
}

int ParseDictionaryObject(Params *pParams, int objNum)
{
	int retValue = 1;

	if ( objNum < 1 || objNum >= pParams->myPdfTrailer.Size )
	{
		retValue = 0;
		snprintf(pParams->szError, 8192, "Error ParseDictionaryObject: invalid objNum -> %d\n", objNum);
		myShowErrorMessage(pParams, pParams->szError, 1);
		goto uscita;
	}

	pParams->pReadNextChar = ReadNextChar;

	pParams->nCurrentParsingLengthObj = 0;
	pParams->nCurrentParsingObj = (uint32_t)objNum;
	pParams->nCurrentObjNum = objNum;

	pParams->blockLen = 0;
	pParams->blockCurPos = 0;

	pParams->nObjToParse = objNum;

	if ( !LoadFirstBlock(pParams, objNum, "ParseEncodingObject") )
	{
		retValue = 0;
		goto uscita;
	}

	mynumstacklist_Init( &(pParams->myNumStack) );

	GetNextToken(pParams);

	if ( !resourcesdictionary(pParams) )
	{
		snprintf(pParams->szError, 8192, "\nERRORE ParseDictionaryObject resourcesdictionary -> pParams->nObjToParse = %d\n", pParams->nObjToParse);
		
		myShowErrorMessage(pParams, pParams->szError, 1);

		if ( NULL != pParams->fpErrors )
			PrintThisObject(pParams, pParams->nObjToParse, 0, pParams->nCurrentPageNum, pParams->fpErrors);
		
		retValue = 0;
		
		goto uscita;
	}

uscita:

	mynumstacklist_Free( &(pParams->myNumStack) );

	return retValue;
}

int ParseLengthObject(Params *pParams, int objNum)
{
	int retValue = 1;
	unsigned char c;

	if ( objNum < 1 || objNum >= pParams->myPdfTrailer.Size )
	{
		retValue = 0;
		snprintf(pParams->szError, 8192, "Error ParseLengthObject: invalid objNum -> %d\n", objNum);
		myShowErrorMessage(pParams, pParams->szError, 1);
		goto uscita;
	}

	pParams->pReadNextChar = ReadNextChar;

	pParams->nCurrentParsingLengthObj = objNum;;

	pParams->blockLenLengthObj = 0;
	pParams->blockCurPosLengthObj = 0;

	pParams->fpLengthObjRef = NULL;
	pParams->fpLengthObjRef = fopen(pParams->szFileName, "rb");
	if ( pParams->fpLengthObjRef == NULL )
	{
		snprintf(pParams->szError, 8192, "Error opening file '%s'.\n\n", pParams->szFileName);
		myShowErrorMessage(pParams, pParams->szError, 1);
		retValue = 0;
		goto uscita;
	}

	pParams->nObjToParse = objNum;

	if ( fseek(pParams->fpLengthObjRef, pParams->myObjsTable[objNum]->Obj.Offset - 1, SEEK_SET) )
	{
		snprintf(pParams->szError, 8192, "Error ParseLengthObject fseek\n");
		myShowErrorMessage(pParams, pParams->szError, 1);
		retValue = 0;
		goto uscita;
	}

	pParams->blockLenLengthObj = fread(pParams->myBlockLengthObj, 1, BLOCK_SIZE, pParams->fpLengthObjRef);

	if ( pParams->blockLenLengthObj < 3 )
	{
		snprintf(pParams->szError, 8192, "Error ParseLengthObject: wrong offset of object no. %d -> %d\n", objNum, pParams->myObjsTable[objNum]->Obj.Offset);
		myShowErrorMessage(pParams, pParams->szError, 1);
		retValue = 0;
		goto uscita;
	}

	pParams->blockCurPosLengthObj = 0;

	c = pParams->myBlockLengthObj[pParams->blockCurPosLengthObj++];
	if ( (c != '\n' && c != '\r' && c != ' ' && c != '\t' && c != '\f' && c != '\b' && c != '\0') )
	{
		snprintf(pParams->szError, 8192, "Error ParseLengthObject: object no. %d; expected space, found '%c'\n", objNum, c);
		myShowErrorMessage(pParams, pParams->szError, 1);
		retValue = 0;
		goto uscita;
	}

	mynumstacklist_Init( &(pParams->myNumStack) );


	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseLengthObject_FN)
	PrintToken(&(pParams->myTokenLengthObj), ' ', ' ', 1);
	#endif

	GetNextTokenLengthObj(pParams);

	if ( !lengthobj(pParams) )
	{
		snprintf(pParams->szError, 8192, "\nERRORE ParseLengthObject lengthobj -> pParams->nObjToParse = %d\n", pParams->nObjToParse);
		myShowErrorMessage(pParams, pParams->szError, 1);
		retValue = 0;
		goto uscita;
	}

uscita:

	mynumstacklist_Free( &(pParams->myNumStack) );

	if ( NULL != pParams->fpLengthObjRef )
	{
		fclose(pParams->fpLengthObjRef);
		pParams->fpLengthObjRef = NULL;
	}

	pParams->blockLenLengthObj = 0;
	pParams->blockCurPosLengthObj = 0;

	return retValue;
}

int ParseIntegerObject(Params *pParams, int objNum)
{
	int retValue = 1;
	unsigned char c;

	if ( objNum < 1 || objNum >= pParams->myPdfTrailer.Size )
	{
		retValue = 0;
		snprintf(pParams->szError, 8192, "Error ParseLengthObject: invalid objNum -> %d\n", objNum);
		myShowErrorMessage(pParams, pParams->szError, 1);
		goto uscita;
	}

	pParams->pReadNextChar = ReadNextChar;

	pParams->nCurrentParsingLengthObj = objNum;

	pParams->blockLenLengthObj = 0;
	pParams->blockCurPosLengthObj = 0;

	pParams->fpLengthObjRef = NULL;
	pParams->fpLengthObjRef = fopen(pParams->szFileName, "rb");
	if ( pParams->fpLengthObjRef == NULL )
	{
		snprintf(pParams->szError, 8192, "Error opening file '%s'.\n\n", pParams->szFileName);
		myShowErrorMessage(pParams, pParams->szError, 1);
		retValue = 0;
		goto uscita;
	}

	pParams->nObjToParse = objNum;

	if ( fseek(pParams->fpLengthObjRef, pParams->myObjsTable[objNum]->Obj.Offset - 1, SEEK_SET) )
	{
		snprintf(pParams->szError, 8192, "Error ParseIntegerObject fseek\n");
		myShowErrorMessage(pParams, pParams->szError, 1);
		retValue = 0;
		goto uscita;
	}

	pParams->blockLenLengthObj = fread(pParams->myBlockLengthObj, 1, BLOCK_SIZE, pParams->fpLengthObjRef);

	if ( pParams->blockLenLengthObj < 3 )
	{
		snprintf(pParams->szError, 8192, "Error ParseIntegerObject: wrong offset of object no. %d -> %d\n", objNum, pParams->myObjsTable[objNum]->Obj.Offset);
		myShowErrorMessage(pParams, pParams->szError, 1);
		retValue = 0;
		goto uscita;
	}

	pParams->blockCurPosLengthObj = 0;

	c = pParams->myBlockLengthObj[pParams->blockCurPosLengthObj++];
	if ( (c != '\n' && c != '\r' && c != ' ' && c != '\t' && c != '\f' && c != '\b' && c != '\0') )
	{
		snprintf(pParams->szError, 8192, "Error ParseIntegerObject: object no. %d; expected space, found '%c'\n", objNum, c);
		myShowErrorMessage(pParams, pParams->szError, 1);
		retValue = 0;
		goto uscita;
	}

	mynumstacklist_Init( &(pParams->myNumStack) );


	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_ParseLengthObject_FN)
	PrintToken(&(pParams->myTokenLengthObj), ' ', ' ', 1);
	#endif

	GetNextTokenLengthObj(pParams);

	if ( !integer_obj(pParams) )
	{
		snprintf(pParams->szError, 8192, "\nERRORE ParseIntegerObject lengthobj -> pParams->nObjToParse = %d\n", pParams->nObjToParse);
		myShowErrorMessage(pParams, pParams->szError, 1);
		retValue = 0;
		goto uscita;
	}

uscita:

	mynumstacklist_Free( &(pParams->myNumStack) );

	if ( NULL != pParams->fpLengthObjRef )
	{
		fclose(pParams->fpLengthObjRef);
		pParams->fpLengthObjRef = NULL;
	}

	pParams->blockLenLengthObj = 0;
	pParams->blockCurPosLengthObj = 0;

	return retValue;
}

int obj(Params *pParams)
{
	pParams->szPdfVersionFromCatalog[0] = '\0';

	if ( T_INT_LITERAL != pParams->myToken.Type )
	{
		snprintf(pParams->szError, 8192, "ERROR obj: expected T_INT_LITERAL; found token no. pParams->myToken.Type.\n");
		myShowErrorMessage(pParams, pParams->szError, 1);
		
		#if defined(MYDEBUG_PRINT_ALL)
		PrintToken(&(pParams->myToken), '\t', ' ', 1);
		#endif
		
		return 0;
	}
	pParams->nCurrentParsingObj = pParams->myToken.vInt;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_OBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	pParams->nCurrentObjNum = pParams->myToken.vInt;

	if ( pParams->nObjToParse != pParams->nCurrentObjNum )
	{
		snprintf(pParams->szError, 8192, "ERROR parsing obj: the number %d specified in the trailer does not match the current number -> %d\n", pParams->nObjToParse, pParams->nCurrentObjNum);
		myShowErrorMessage(pParams, pParams->szError, 1);
		return 0;
	}

	GetNextToken(pParams);

	//if (!match(pParams, T INT LITERAL, "obj")
	// return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_OBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_INT_LITERAL, "obj") )
		return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_OBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_KW_OBJ, "obj") )
		return 0;

	if ( !objbody(pParams) )
		return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_OBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_KW_ENDOBJ, "obj") )
		return 0;

	return 1;
}

// objbody : objitem {objitem)
int objbody(Params *pParams)
{
	if ( !objitem(pParams) )
		return 0;

	while (pParams->myToken.Type == T_NAME ||
			pParams->myToken.Type == T_STRING_LITERAL ||
			pParams->myToken.Type == T_STRING_HEXADECIMAL ||
			pParams->myToken.Type == T_REAL_LITERAL ||
			pParams->myToken.Type == T_INT_LITERAL ||
			pParams->myToken.Type == T_STRING ||
			pParams->myToken.Type == T_KW_NULL ||
			pParams->myToken.Type == T_KW_FALSE ||
			pParams->myToken.Type == T_KW_TRUE ||
			pParams->myToken.Type == T_KW_STREAM ||
			pParams->myToken.Type == T_KW_ENDSTREAM ||
			pParams->myToken.Type == T_DICT_BEGIN ||
			pParams->myToken.Type == T_QOPAREN)
			{
				if ( !objitem(pParams) )
					return 0;
			}

	return 1;
}

/*
objitem    : T_KW_TRUE
           | T_KW_FALSE
           | T_KW_NULL
           | T_KW_STREAM
           | T_KW_ENDSTREAM
           | T_INT_LITERAL
           | T_REAL_LITERAL
           | T_STRING_LITERAL
           | T_STRING_HEXADECIMAL
           | T_NAME
           | T_STRING
           | array
           | dictionary
           ;
*/
int objitem(Params *pParams)
{
	switch( pParams->myToken.Type )
	{
		case T_NAME:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_OBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			GetNextToken(pParams);
			break;
		case T_STRING:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_OBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			GetNextToken(pParams);
			break;
		case T_STRING_HEXADECIMAL:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_OBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			GetNextToken(pParams);
			break;
		case T_STRING_LITERAL:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_OBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			GetNextToken(pParams);
			break;
		case T_REAL_LITERAL:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_OBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			GetNextToken(pParams);
			break;
		case T_INT_LITERAL:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_OBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			GetNextToken(pParams);
			break;
		case T_KW_NULL:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_OBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			GetNextToken(pParams);
			break;
		case T_KW_FALSE:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_OBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			GetNextToken(pParams);
			break;
		case T_KW_TRUE:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_OBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			GetNextToken(pParams);
			break;
		case T_KW_STREAM:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_OBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			GetNextToken(pParams);
			break;
		case T_KW_ENDSTREAM:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_OBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			GetNextToken(pParams);
			break;
		case T_DICT_BEGIN:
			if ( !dictionary(pParams) )
				return 0;
			//GetNextToken(pParams);
			break;
		case T_QOPAREN:
			if ( !array(pParams) )
				return 0;
			//GetNextToken(pParams);
			break;
		default:
			snprintf(pParams->szError, 8192, "Error parsing objitem: pParams->myToken.Type = %d\n", pParams->myToken.Type);
			myShowErrorMessage(pParams, pParams->szError, 1);
			#if defined(MYDEBUG_PRINT_ALL)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			return 0;
			break;
	}

	return 1;
}

// array: T QOPAREN {objitem} T QCPAREN;
int array(Params *pParams)
{
	if ( !match(pParams, T_QOPAREN, "array") )
		return 0;

	while (pParams->myToken.Type == T_NAME ||
			pParams->myToken.Type == T_STRING_LITERAL ||
			pParams->myToken.Type == T_STRING_HEXADECIMAL ||
			pParams->myToken.Type == T_REAL_LITERAL ||
			pParams->myToken.Type == T_INT_LITERAL ||
			pParams->myToken.Type == T_STRING ||
			pParams->myToken.Type == T_KW_NULL ||
			pParams->myToken.Type == T_KW_FALSE ||
			pParams->myToken.Type == T_KW_TRUE ||
			pParams->myToken.Type == T_KW_STREAM ||
			pParams->myToken.Type == T_KW_ENDSTREAM ||
			pParams->myToken.Type == T_DICT_BEGIN ||
			pParams->myToken.Type == T_QOPAREN)
			{
				if ( !objitem(pParams) )
					return 0;
			}

	if ( !match(pParams, T_QCPAREN, "array") )
		return 0;

	return 1;
}

// dictionary
int dictionary(Params *pParams)
{
	int bNameIsPages = 0;
	int bNameIsVersion = 0;
	double dNum;

	pParams->nScope = 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_OBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_DICT_BEGIN, "dictionary") )
		return 0;

	while (pParams->myToken.Type == T_NAME || pParams->myToken.Type == T_STRING)
	{
		if ( strncmp(pParams->myToken.vString, "Pages", 1024) == 0 )
		{
			bNameIsPages = 1;
		}
		else if ( strncmp(pParams->myToken.vString, "Version", 1024) == 0 )
		{
			bNameIsVersion = 1;
		}

		if ( !objitem(pParams) )
			return 0;

		if ( pParams->myToken.Type == T_DICT_BEGIN )
		{
			pParams->nScope++;

			while ( pParams->nScope > 0 )
			{
				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_OBJ)
				PrintToken(&(pParams->myToken), ' ', ' ', 1);
				#endif

				GetNextToken(pParams);

				if ( pParams->myToken.Type == T_DICT_END )
					pParams->nScope--;
				else if ( pParams->myToken.Type == T_DICT_BEGIN )
					pParams->nScope++;
				else if ( pParams->myToken.Type == T_ERROR || pParams->myToken.Type == T_EOF || pParams->myToken.Type == T_UNKNOWN )
					return 0;
			}

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_OBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			GetNextToken(pParams);
		}
		pParams->nScope = 0;

		if ( pParams->myToken.Type == T_QOPAREN )
		{
			pParams->nScope++;
			while ( pParams->nScope > 0 )
			{
				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_OBJ)
				PrintToken(&(pParams->myToken), ' ', ' ', 1);
				#endif

				GetNextToken(pParams);

				if ( pParams->myToken.Type == T_QCPAREN )
					pParams->nScope--;
				else if ( pParams->myToken.Type == T_QOPAREN )
					pParams->nScope++;
				else if ( pParams->myToken.Type == T_ERROR || pParams->myToken.Type == T_EOF || pParams->myToken.Type == T_UNKNOWN )
					return 0;
			}

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_OBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			GetNextToken(pParams);
		}
		pParams->nScope = 0;

		if ( pParams->myToken.Type == T_INT_LITERAL )
		{
			if ( bNameIsPages )
			{
				mynumstacklist_Push(&(pParams->myNumStack), pParams->myToken.vInt);
			}

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_OBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			GetNextToken(pParams);

			if ( bNameIsPages && pParams->myToken.Type == T_INT_LITERAL )
			{
				mynumstacklist_Push(&(pParams->myNumStack), pParams->myToken.vInt);
			}

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_OBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			if ( !match(pParams, T_INT_LITERAL, "dictionary") )
			{
				return 0;
			}

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_OBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			if ( !match(pParams, T_KW_R, "dictionary") )
			{
				return 0;
			}

			mynumstacklist_Pop(&(pParams->myNumStack), &dNum);
			pParams->ObjPageTreeRoot.Generation = (int)dNum;

			mynumstacklist_Pop(&(pParams->myNumStack), &dNum);
			pParams->ObjPageTreeRoot.Number = (int)dNum;
		}

		if ( pParams->myToken.Type == T_NAME && bNameIsVersion )
		{
			strncpy(pParams->szPdfVersionFromCatalog, pParams->myToken.vString, strnlen(pParams->myToken.vString, 4096) + 1);

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_OBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			GetNextToken(pParams);
		}

		if ( pParams->myToken.Type == T_STRING_LITERAL || pParams->myToken.Type == T_STRING_HEXADECIMAL )
		{
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_OBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			GetNextToken(pParams);
		}

		bNameIsPages = 0;
		bNameIsVersion = 0;
	}

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_OBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_DICT_END, "dictionary") )
	{
		return 0;
	}

	return 1;
}

//*************************************************************************************************************************

//T INT LITERAL T INT LITERAL T KW OBJ pagetreebody T KW ENDOBJ;
int pagetree(Params *pParams)
{
	pParams->nCurrentPageResources = -1;
	pParams->bCurrentPageHasDirectResources = 0;
	pParams->bIsInXObjState = 0;
	pParams->nCurrentPageParent = 0;
	pParams->nCurrentPageNum = 0;

	pParams->szCurrKeyName[0] = '\0';
	pParams->szCurrResourcesKeyName[0] = '\0';

	for ( int y = 0; y < MAX_STRLEN; y++ )
		pParams->szDirectFontResourceName[y] = '\0';
		
	for ( int y = 0; y < MAX_STRLEN; y++ )
		pParams->szDirectGsResourceName[y] = '\0';

	pParams->nCurrentXObjRef = 0;
	pParams->nCurrentFontsRef = 0;
	pParams->nCurrentGsRef = 0;

	pParams->bXObjectKeys = 0;
	pParams->bFontsKeys = 0;
	pParams->bGsKeys = 0;

	pParams->nDictionaryType = DICTIONARY_TYPE_GENERIC;

	if ( NULL != pParams->pszDirectFontResourceString )
	{
		free(pParams->pszDirectFontResourceString);
		pParams->pszDirectFontResourceString = NULL;
	}
	if ( NULL != pParams->pszDirectGsResourceString )
	{
		free(pParams->pszDirectGsResourceString);
		pParams->pszDirectGsResourceString = NULL;
	}
	pParams->lenDirectFontResourceString = 0;
	pParams->lenDirectGsResourceString = 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_PAGETREEOBJ)
	wprintf(L"\n");
	#endif

	if ( T_INT_LITERAL != pParams->myToken.Type )
	{
		snprintf(pParams->szError, 8192, "ERROR pagetree: expected T_INT_LITERAL; found token no. pParams->myToken.Type.\n");
		myShowErrorMessage(pParams, pParams->szError, 1);
		#if defined(MYDEBUG_PRINT_ALL)
		PrintToken(&(pParams->myToken), '\t', ' ', 1);
		#endif
		return 0;
	}
	pParams->nCurrentParsingObj = pParams->myToken.vInt;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_PAGETREEOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	pParams->nCurrentObjNum = pParams->myToken.vInt;

	pParams->nCurrentPageParsingObj = pParams->myToken.vInt;

	if ( pParams->nObjToParse != pParams->nCurrentObjNum )
	{
		snprintf(pParams->szError, 8192, "ERROR parsing pagetree: the number %d specified in the trailer does not match the current number -> %d\n", pParams->nObjToParse, pParams->nCurrentObjNum);
		myShowErrorMessage(pParams, pParams->szError, 1);
		return 0;
	}

	GetNextToken(pParams);

	myintqueuelist_Init(&(pParams->myObjsTable[pParams->nCurrentObjNum]->queueContentsObjRefs));

	//if (!match(pParams, T INT LITERAL, "pagetree")
	// return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_PAGETREEOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_INT_LITERAL, "pagetree") )
		return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_PAGETREEOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_KW_OBJ, "pagetree") )
		return 0;

	if ( !pagetreebody(pParams) )
		return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_PAGETREEOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_KW_ENDOBJ, "pagetree") )
		return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_PAGETREEOBJ)
	wprintf(L"\n\n");
	#endif

	pParams->nCurrentPageNum = pParams->nCountPageFound;

	pParams->bIsInXObjState = 0;
	if ( pParams->nCurrentPageResources > 0 )
	{
		pParams->nDictionaryType = DICTIONARY_TYPE_RESOURCES;
		if ( !ParseDictionaryObject(pParams, pParams->nCurrentPageResources) )
			return 0;

		while ( myobjreflist_Dequeue(&(pParams->myXObjRefList), pParams->szTemp, &(pParams->nTemp)) )
		{
			myobjreflist_Enqueue(&(pParams->myObjsTable[pParams->nCurrentPageParsingObj]->myXObjRefList), pParams->szTemp, pParams->nTemp);
		}

		while ( myobjreflist_Dequeue(&(pParams->myFontsRefList), pParams->szTemp, &(pParams->nTemp)) )
		{
			myobjreflist_Enqueue(&(pParams->myObjsTable[pParams->nCurrentPageParsingObj]->myFontsRefList), pParams->szTemp, pParams->nTemp);
		}

		while ( myobjreflist_Dequeue(&(pParams->myGsRefList), pParams->szTemp, &(pParams->nTemp)) )
		{
			myobjreflist_Enqueue(&(pParams->myObjsTable[pParams->nCurrentPageParsingObj]->myGsRefList), pParams->szTemp, pParams->nTemp);
		}

		if ( NULL != pParams->pszDirectFontResourceString )
		{
			pParams->myObjsTable[pParams->nCurrentPageParsingObj]->lenDirectFontResourceString = pParams->lenDirectFontResourceString;
			pParams->myObjsTable[pParams->nCurrentPageParsingObj]->pszDirectFontResourceString = (unsigned char*)malloc(pParams->lenDirectFontResourceString + sizeof(unsigned char));
			if ( NULL == pParams->myObjsTable[pParams->nCurrentPageParsingObj]->pszDirectFontResourceString )
			{
				snprintf(pParams->szError, 8192, "ERROR parsing pagetree: malloc failed for pParams->myObjsTable[%u]->pszDirectFontResourceString\n", pParams->nCurrentPageParsingObj);
				myShowErrorMessage(pParams, pParams->szError, 1);
				wprintf(L"ERROR parsing pagetree: malloc failed for pParams->myObjsTable[%u]->pszDirectFontResourceString\n", pParams->nCurrentPageParsingObj);
				return 0;
			}
			memcpy(pParams->myObjsTable[pParams->nCurrentPageParsingObj]->pszDirectFontResourceString, pParams->pszDirectFontResourceString, pParams->lenDirectFontResourceString + sizeof(unsigned char));
			free(pParams->pszDirectFontResourceString);
			pParams->pszDirectFontResourceString = NULL;
			pParams->lenDirectFontResourceString = 0;

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_RESOURCESDICT) || defined(MYDEBUG_PRINT_ON_ManageContent_FN)
			wprintf(L"HERE, pagetree -> pParams->pszDirectGsResourceString -> enqueuing(pParams->myFontsRefList) the FontsRef(Key = '%s') %d of page(obinum = %d)\n", pParams->szDirectFontResourceName, pParams->nCurrentPageParsingObj, pParams->nCurrentPageParsingObj);
			#endif
			myobjreflist_Enqueue(&(pParams->myObjsTable[pParams->nCurrentPageParsingObj]->myFontsRefList), pParams->szDirectFontResourceName, pParams->nCurrentPageParsingObj);
		}

		if ( NULL != pParams->pszDirectGsResourceString )
		{
			pParams->myObjsTable[pParams->nCurrentPageParsingObj]->lenDirectGsResourceString = pParams->lenDirectGsResourceString;
			pParams->myObjsTable[pParams->nCurrentPageParsingObj]->pszDirectGsResourceString = (unsigned char*)malloc(pParams->lenDirectGsResourceString + sizeof(unsigned char));
			if ( NULL == pParams->myObjsTable[pParams->nCurrentPageParsingObj]->pszDirectGsResourceString )
			{
				snprintf(pParams->szError, 8192, "ERROR parsing pagetree: malloc failed for pParams->myObjsTable[%u]->pszDirectGsResourceString\n", pParams->nCurrentPageParsingObj);
				myShowErrorMessage(pParams, pParams->szError, 1);
				wprintf(L"ERROR parsing pagetree: malloc failed for pParams->myObjsTable[%u]->pszDirectGsResourceString\n", pParams->nCurrentPageParsingObj);
				return 0;
			}
			memcpy(pParams->myObjsTable[pParams->nCurrentPageParsingObj]->pszDirectGsResourceString, pParams->pszDirectGsResourceString, pParams->lenDirectGsResourceString + sizeof(unsigned char));
			free(pParams->pszDirectGsResourceString);
			pParams->pszDirectGsResourceString = NULL;
			pParams->lenDirectGsResourceString = 0;

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_RESOURCESDICT) || defined(MYDEBUG_PRINT_ON_ManageContent_FN)
			wprintf(L"HERE, pagetree -> pParams->pszDirectGsResourceString -> enqueuing(pParams->myGsRefList) the GsRef(Key = '%s') %d of page(obinum = %d)\n", pParams->szDirectGsResourceName, pParams->nCurrentPageParsingObj, pParams->nCurrentPageParsingObj);
			#endif
			myobjreflist_Enqueue(&(pParams->myObjsTable[pParams->nCurrentPageParsingObj]->myGsRefList), pParams->szDirectGsResourceName, pParams->nCurrentPageParsingObj);
		}
	}

	if ( pParams->nCurrentXObjRef > 0 )
	{
		pParams->nDictionaryType = DICTIONARY_TYPE_XOBJ;
		if ( !ParseDictionaryObject(pParams, pParams->nCurrentXObjRef) )
			return 0;

		while ( myobjreflist_Dequeue(&(pParams->myXObjRefList), pParams->szTemp, &(pParams->nTemp)) )
		{
			myobjreflist_Enqueue(&(pParams->myObjsTable[pParams->nCurrentPageParsingObj]->myXObjRefList), pParams->szTemp, pParams->nTemp);
		}
	}

	if ( pParams->nCurrentFontsRef > 0 )
	{
		pParams->nDictionaryType = DICTIONARY_TYPE_FONT;
		if ( !ParseDictionaryObject(pParams, pParams->nCurrentFontsRef) )
			return 0;

		while ( myobjreflist_Dequeue(&(pParams->myFontsRefList), pParams->szTemp, &(pParams->nTemp)) )
		{
			myobjreflist_Enqueue(&(pParams->myObjsTable[pParams->nCurrentPageParsingObj]->myFontsRefList), pParams->szTemp, pParams->nTemp);
		}
	}

	if ( pParams->nCurrentGsRef > 0 )
	{
		pParams->nDictionaryType = DICTIONARY_TYPE_GS;
		if ( !ParseDictionaryObject(pParams, pParams->nCurrentGsRef) )
			return 0;

		while ( myobjreflist_Dequeue(&(pParams->myGsRefList), pParams->szTemp, &(pParams->nTemp)) )
		{
			myobjreflist_Enqueue(&(pParams->myObjsTable[pParams->nCurrentPageParsingObj]->myGsRefList), pParams->szTemp, pParams->nTemp);
		}
	}

	pParams->nCurrentXObjRef = 0;
	pParams->nCurrentFontsRef = 0;
	pParams->nCurrentGsRef = 0;

	return 1;
}

// pagetreebody: T DICT BEGIN pagetreeitems T DICT END;
int pagetreebody(Params *pParams)
{
	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_PAGETREEOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_DICT_BEGIN, "pagetreebody") )
		return 0;

	if ( !pagetreeitems(pParams) )
		return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_PAGETREEOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_DICT_END, "pagetreebody") )
		return 0;

	return 1;
}

// pagetreeitems:
int pagetreeitems(Params *pParams)
{
	while ( pParams->myToken.Type == T_NAME )
	{
		strncpy(pParams->szCurrKeyName, pParams->myToken.vString, 4096 - 1);

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_PAGETREEOBJ)
		PrintToken(&(pParams->myToken), ' ', ' ', 1);
		#endif

		GetNextToken(pParams);

		if ( (T_INT_LITERAL == pParams->myToken.Type) && (strncmp(pParams->szCurrKeyName, "Resources", 4096) == 0) )
		{
			pParams->bCurrentPageHasDirectResources = 0;
			pParams->nCurrentPageResources = pParams->myToken.vInt;
		}

		if ( !pagetreeobj(pParams) )
			return 0;
	}

	return 1;
}

/*
pagetreeobj : T_NAME
            | T_INT_LITERAL [ T_INT_LITERAL T_KW_R ]
            | T_STRING_LITERAL
            | T_STRING_HEXADECIMAL
            | T_REAL_LITERAL
            | T_KW_TRUE
            | T_KW_FALSE
            | T_QOPAREN pagetreearrayobjs T_QCPAREN
            | T_DICT_BEGIN pagetreedictobjs T_DICT_END
            ;
*/
int pagetreeobj(Params *pParams)
{
	double dNum;
	int iNum = -1;
	//int iGen = -1;
	
	switch ( pParams->myToken.Type )
	{
		case T_NAME:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_PAGETREEOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			GetNextToken(pParams);

			break;
		case T_INT_LITERAL:
			mynumstacklist_Push(&(pParams->myNumStack), pParams->myToken.vInt);

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_PAGETREEOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			GetNextToken(pParams);

			if ( pParams->myToken.Type == T_INT_LITERAL )
			{
				mynumstacklist_Push(&(pParams->myNumStack), pParams->myToken.vInt);

				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_PAGETREEOBJ)
				PrintToken(&(pParams->myToken), ' ', ' ', 1);
				#endif

				GetNextToken(pParams);

				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_PAGETREEOBJ)
				PrintToken(&(pParams->myToken), ' ', ' ', 1);
				#endif

				if ( !match(pParams, T_KW_R, "pagetreeobj") )
					return 0;

				mynumstacklist_Pop(&(pParams->myNumStack), &dNum);
				//iGen = (int)dNum;
				mynumstacklist_Pop(&(pParams->myNumStack), &dNum);
				iNum = (int)dNum;

				if ( strncmp(pParams->szCurrKeyName, "Contents", 4096) == 0 )
				{
					pParams->nCurrentNumPageObjContent = iNum;
					myintqueuelist_Enqueue(&(pParams->myObjsTable[pParams->nCurrentObjNum]->queueContentsObjRefs), iNum);
				}
				else if ( strncmp(pParams->szCurrKeyName, "Parent", 4096) == 0  )
				{
					pParams->nCurrentPageParent = iNum;
				}
				else if ( strncmp(pParams->szCurrKeyName, "Resources", 4096) == 0  )
				{
					if ( !(pParams->bCurrentPageHasDirectResources) )
					{
						pParams->nCurrentPageResources = iNum;
						pParams->bXObjectKeys = 0;
						pParams->bFontsKeys = 0;
						pParams->bGsKeys = 0;
					}
					else
					{
						if ( pParams->bXObjectKeys )
						{
							if ( strncmp(pParams->szCurrResourcesKeyName, "XObject", 4096) != 0  )
							{
								#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_PAGETREEOBJ)
								wprintf(L"HERE, pagetreeobj -> enqueuing(pParams->myXObjRefList) the XObjRef(Key = '%s') %d of page(objnum = %d)\n", pParams->szCurrResourcesKeyName, iNum, pParams->nCurrentParsingObj);
								#endif
								myobjreflist_Enqueue(&(pParams->myObjsTable[pParams->nCurrentParsingObj]->myXObjRefList), pParams->szCurrResourcesKeyName, iNum);
							}
							else
							{
								#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_PAGETREEOBJ)
								wprintf(L"HERE, pagetreeobj -> NOT enqueuing pParams->nCurrentXObjRef %d of page(objnum %d)\n", iNum, pParams->nCurrentParsingObj);
								#endif
								pParams->nCurrentXObjRef = iNum;
								myobjreflist_Enqueue(&(pParams->myObjsTable[pParams->nCurrentParsingObj]->myXObjRefList), pParams->szCurrResourcesKeyName, iNum);
							}
						}
						else
						{
							if ( strncmp(pParams->szCurrResourcesKeyName, "XObject", 4096) == 0  )
							{
								pParams->nCurrentXObjRef = iNum;
								myobjreflist_Enqueue(&(pParams->myObjsTable[pParams->nCurrentParsingObj]->myXObjRefList), pParams->szCurrResourcesKeyName, iNum);
							}
						}

						if ( pParams->bFontsKeys )
						{
							if ( strncmp(pParams->szCurrResourcesKeyName, "Font", 4096) != 0  )
							{
								#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_PAGETREEOBJ)
								wprintf(L"HERE, pagetreeobj -> enqueuing(pParams->myFontsRefList) the FontsRef(Key = '%s') %d of page(objnum = %d)\n", pParams->szCurrResourcesKeyName, iNum, pParams->nCurrentParsingObj);
								#endif
								myobjreflist_Enqueue(&(pParams->myObjsTable[pParams->nCurrentParsingObj]->myFontsRefList), pParams->szCurrResourcesKeyName, iNum);
							}
							else
							{
								#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_PAGETREEOBJ)
								wprintf(L"HERE, pagetreeobj -> NOT enqueuing pParams->nCurrentFontsRef %d of page(objnum = %d)\n", iNum, pParams->nCurrentParsingObj);
								#endif
								pParams->nCurrentFontsRef = iNum;
								myobjreflist_Enqueue(&(pParams->myObjsTable[pParams->nCurrentParsingObj]->myFontsRefList), pParams->szCurrResourcesKeyName, iNum);
							}
						}
						else
						{
							if ( strncmp(pParams->szCurrKeyName, "Font", 4096) == 0  )
							{
								pParams->nCurrentFontsRef = iNum;
								myobjreflist_Enqueue(&(pParams->myObjsTable[pParams->nCurrentParsingObj]->myFontsRefList), pParams->szCurrResourcesKeyName, iNum);
							}
						}

						if ( pParams->bGsKeys )
						{
							if ( strncmp(pParams->szCurrResourcesKeyName, "ExtGState", 4096) != 0  )
							{
								#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_PAGETREEOBJ)
								wprintf(L"HERE, pagetreeobj -> enqueuing(pParams->myGsRefList) the GsRef(Key = '%s') %d of page(objnum = %d)\n", pParams->szCurrResourcesKeyName, iNum, pParams->nCurrentParsingObj);
								#endif
								myobjreflist_Enqueue(&(pParams->myObjsTable[pParams->nCurrentParsingObj]->myGsRefList), pParams->szCurrResourcesKeyName, iNum);
							}
							else
							{
								#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_PAGETREEOBJ)
								wprintf(L"HERE, pagetreeobj -> NOT enqueuing pParams->nCurrentGsRef %d of page(objnum = %d)\n", iNum, pParams->nCurrentParsingObj);
								#endif
								pParams->nCurrentGsRef = iNum;
								myobjreflist_Enqueue(&(pParams->myObjsTable[pParams->nCurrentParsingObj]->myGsRefList), pParams->szCurrResourcesKeyName, iNum);
							}
						}
						else
						{
							if ( strncmp(pParams->szCurrKeyName, "ExtGState", 4096) == 0  )
							{
								pParams->nCurrentGsRef = iNum;
								myobjreflist_Enqueue(&(pParams->myObjsTable[pParams->nCurrentParsingObj]->myGsRefList), pParams->szCurrResourcesKeyName, iNum);
							}
						}

					}
				}
			}
			else
			{
				mynumstacklist_Pop(&(pParams->myNumStack), &dNum);
				iNum = (int)dNum;
				if ( pParams->nCountPagesFromPdf == 0 && (strncmp(pParams->szCurrKeyName, "Count", 4096) == 0) )
				{
					pParams->nCountPagesFromPdf = iNum;
				}
			}
			break;
		case T_STRING_LITERAL:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_PAGETREEOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			GetNextToken(pParams);
			break;
		case T_STRING_HEXADECIMAL:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_PAGETREEOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			GetNextToken(pParams);
			break;
		case T_REAL_LITERAL:
			// Real value (e.g. 0.75 in /CA or /ca of the ExtGState).
			// pagetreeobj does not need it for the page tree: it consumes it and continues.
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_PAGETREEOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			GetNextToken(pParams);
			break;
		case T_KW_TRUE:
		case T_KW_FALSE:
			// LET'S IGNORE
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_PAGETREEOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			GetNextToken(pParams);
			break;
		case T_QOPAREN:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_PAGETREEOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			pParams->countArrayScope = 1;

			GetNextToken(pParams);

			if ( !pagetreearrayobjs(pParams) )
				return 0;

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_PAGETREEOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			if ( !match(pParams, T_QCPAREN, "pagetreeobj") )
				return 0;

			pParams->countArrayScope = 0;
			break;
		case T_DICT_BEGIN:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_PAGETREEOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			GetNextToken(pParams);

			if ( !pagetreedictobjs(pParams) )
				return 0;

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_PAGETREEOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			if ( !match(pParams, T_DICT_END, "pagetreeobj") )
				return 0;

			pParams->bXObjectKeys = 0;
			pParams->bFontsKeys = 0;
			break;
		default:
			snprintf(pParams->szError, 8192, "Error parsing pagetreeobj: invalid token: %d\n", pParams->myToken.Type);
			myShowErrorMessage(pParams, pParams->szError, 1);
			#if defined(MYDEBUG_PRINT_ALL)
			PrintToken(&(pParams->myToken), '\0', ' ', 1);
			#endif
			return 0;
			break;
	}

	return 1;
}

// pagetreearrayobjs:
int pagetreearrayobjs(Params *pParams)
{
	//int count = 1;
	int nInt = 0;

	if ( strncmp(pParams->szCurrKeyName, "Kids", 4096) == 0 )
	{
		while ( pParams->myToken.Type == T_INT_LITERAL )
		{
			nInt = pParams->myToken.vInt;

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_PAGETREEOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			GetNextToken(pParams);

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_PAGETREEOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			if ( !match(pParams, T_INT_LITERAL, "pagetreearrayobjs") )
				return 0;

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_PAGETREEOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			if ( !match(pParams, T_KW_R, "pagetreearrayobjs") )
				return 0;

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_PAGETREEOBJ)
			wprintf(L"HERE, Enqueuing page node %d\n", nInt);
			#endif

			myintqueuelist_Enqueue(&(pParams->myPagesQueue), nInt);
		}
	}
	else if ( strncmp(pParams->szCurrKeyName, "Contents", 4096) == 0 )
	{
		while ( pParams->myToken.Type == T_INT_LITERAL )
		{
			nInt = pParams->myToken.vInt;

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_PAGETREEOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			GetNextToken(pParams);

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_PAGETREEOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			if ( !match(pParams, T_INT_LITERAL, "pagetreearrayobjs") )
				return 0;

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_PAGETREEOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			if ( !match(pParams, T_KW_R, "pagetreearrayobjs") )
			{
				return 0;
			}

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_PAGETREEOBJ)
			wprintf(L"HERE, Enqueuing content Obj(%d) of page(objnum = %d)\n", nInt, pParams->nCurrentParsingObj);
			#endif

			myintqueuelist_Enqueue(&(pParams->myObjsTable[pParams->nCurrentObjNum]->queueContentsObjRefs), nInt);
		}
	}
	else
	{
		do
		{
			if ( pParams->myToken.Type == T_QCPAREN )
				pParams->countArrayScope--;
			else if ( pParams->myToken.Type == T_QOPAREN )
				pParams->countArrayScope++;

			if ( pParams->myToken.Type == T_ERROR || pParams->myToken.Type == T_EOF )
			{
				snprintf(pParams->szError, 8192, "Error parsing pagetreearrayobjs: invalid token: %d\n", pParams->myToken.Type);
				myShowErrorMessage(pParams, pParams->szError, 1);
				#if defined(MYDEBUG_PRINT_ALL)
				PrintToken(&(pParams->myToken), '\0', ' ', 1);
				#endif

				if ( NULL != pParams->fpErrors ) fwprintf(pParams->fpErrors, L"\n***** START OF INVALID OBJECT DUMP:\n");
				{ if ( NULL != pParams->fpErrors ) PrintThisObject(pParams, pParams->nCurrentParsingObj, 0, 0, pParams->fpErrors); }
				if ( NULL != pParams->fpErrors ) fwprintf(pParams->fpErrors, L"\n***** END OF INVALID OBJECT DUMP.\n");

				return 0;
			}

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_PAGETREEOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			GetNextToken(pParams);

		} while ( pParams->myToken.Type != T_QCPAREN || pParams->countArrayScope > 1 );
	}

	return 1;
}

// pagetreedictobjs:
int pagetreedictobjs(Params *pParams)
{
	while ( T_NAME == pParams->myToken.Type )
	{
		strncpy(pParams->szCurrResourcesKeyName, pParams->myToken.vString, 4096 - 1);

		if ( strncmp(pParams->szCurrKeyName, "Resources", 4096) == 0 )
		{
			pParams->bCurrentPageHasDirectResources = 1;

			if ( strncmp(pParams->szCurrResourcesKeyName, "XObject", 4096) == 0  )
			{
				pParams->bXObjectKeys = 1;
				pParams->bFontsKeys = 0;
				pParams->bGsKeys = 0;
			}

			if ( strncmp(pParams->szCurrResourcesKeyName, "Font", 4096) == 0  )
			{
				pParams->bFontsKeys = 1;
				pParams->bXObjectKeys = 0;
				pParams->bGsKeys = 0;
			}

			if ( strncmp(pParams->szCurrResourcesKeyName, "ExtGState", 4096) == 0  )
			{
				pParams->bGsKeys = 1;
				pParams->bFontsKeys = 0;
				pParams->bXObjectKeys = 0;
			}
		}

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_PAGETREEOBJ)
		PrintToken(&(pParams->myToken), ' ', ' ', 1);
		#endif

		GetNextToken(pParams);

		if ( !pagetreeobj(pParams) )
			return 0;
	}

	return 1;
}

// ************************************************************************************************************************

//contentobj      : T_INT_LITERAL T_INT_LITERAL T_KW_OBJ contentobjbody T_KW_ENDOBJ;
int contentobj(Params *pParams)
{
	pParams->nCountDecodeParams = pParams->nCountFilters = 0;

	pParams->nCurrentUseCMapRef = 0;
	pParams->szUseCMap[0] = '\0';



	if ( T_INT_LITERAL != pParams->myToken.Type )
	{
		snprintf(pParams->szError, 8192, "ERROR contentobj: expected T_INT_LITERAL; found token no. pParams->myToken.Type.\n");
		myShowErrorMessage(pParams, pParams->szError, 1);
		#if defined(MYDEBUG_PRINT_ALL)
		PrintToken(&(pParams->myToken), '\t', ' ', 1);
		#endif
		return 0;
	}
	pParams->nCurrentParsingObj = pParams->myToken.vInt;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	GetNextToken(pParams);

	//if (!match(pParams, T INT LITERAL, "contentobj")
	// return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_INT_LITERAL, "contentobj") )
		return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_KW_OBJ, "contentobj") )
		return 0;

	if ( !contentobjbody(pParams) )
		return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_KW_ENDOBJ, "contentobj") )
		return 0;


	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ)
	wprintf(L"\n\n");
	#endif

	if ( !(pParams->bStreamLengthIsPresent) )
	{
		snprintf(pParams->szError, 8192, "ERROR contentobj: the 'Length' key is missing.\n");
		myShowErrorMessage(pParams, pParams->szError, 1);
		return 0;
	}

	if ( NULL != pParams->myDataDecodeParams.pszKey )
	{
		free(pParams->myDataDecodeParams.pszKey);
		pParams->myDataDecodeParams.pszKey = NULL;
	}

	return 1;
}

// : T DICT BEGIN streamdictitems T DICT END T KW STREAM T STREAM T KW ENDSTREAM
int contentobjbody(Params *pParams)
{
	int retValue = 1;

	pParams->CurrentContent.bExternalFile = 0;
	pParams->CurrentContent.Offset = 0;
	pParams->CurrentContent.LengthFromPdf = 0;
	pParams->bStreamLengthIsPresent = 0;

	// Stores the object identifier that contains the stream.
	pParams->CurrentContent.ObjectNumber = pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Number;
	pParams->CurrentContent.GenerationNumber = pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Generation;

	pParams->myDataDecodeParams.numFilter = 0;
	pParams->myDataDecodeParams.pszKey = NULL;

	mystringqueuelist_Init(&(pParams->CurrentContent.queueFilters));

	mydictionaryqueuelist_Init(&(pParams->CurrentContent.decodeParms), 1, 1);

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_DICT_BEGIN, "contentobjbody") )
	{
		retValue = 0;
		goto uscita;
	}

	if ( !streamdictitems(pParams) )
	{
		retValue = 0;
		goto uscita;
	}

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_DICT_END, "contentobjbody") )
	{
		retValue = 0;
		goto uscita;
	}

	if ( pParams->myToken.Type != T_KW_STREAM )
	{
		snprintf(pParams->szError, 8192, "ERROR contentobjbody: Expected token T_KW_STREAM, found TOKEN no. %d\n", pParams->myToken.Type);
		myShowErrorMessage(pParams, pParams->szError, 1);
		#if defined(MYDEBUG_PRINT_ALL)
		PrintToken(&(pParams->myToken), ' ', ' ', 1);
		#endif
		retValue = 0;
		goto uscita;
	}
	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	pParams->CurrentContent.Offset = pParams->nNumBytesReadFromCurrentStream;
	pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.StreamOffset = pParams->CurrentContent.Offset;
	
	if ( fseek(pParams->fp, pParams->CurrentContent.Offset + pParams->CurrentContent.LengthFromPdf, SEEK_SET) != 0 )
	{
		snprintf(pParams->szError, 8192, "ERROR contentobjbody: fseek\n");
		myShowErrorMessage(pParams, pParams->szError, 1);
		retValue = 0;
		goto uscita;
	}

	pParams->blockLen = (pParams->pMyBlockSrc = NULL, fread(pParams->myBlock, 1, BLOCK_SIZE, pParams->fp));
	if ( pParams->blockLen == 0 )
	{
		pParams->myToken.Type = T_EOF;
		retValue = 0;
		goto uscita;
	}
	pParams->blockCurPos = 0;

	GetNextToken(pParams);

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif
	if ( !match(pParams, T_KW_ENDSTREAM, "contentobjbody") )
	{
		retValue = 0;
		goto uscita;
	}

	if ( pParams->nCountDecodeParams > 0 )
	{
		if ( pParams->nCountDecodeParams != pParams->nCountFilters )
		{
			snprintf(pParams->szError, 8192, "ERROR parsing contentobjbody: the number of DecodeParams(%d) does not match the number of Filters(%d)\n", pParams->nCountDecodeParams, pParams->nCountFilters);
			myShowErrorMessage(pParams, pParams->szError, 1);
			retValue = 0;
			goto uscita;
		}
	}

	if ( !(pParams->bStreamStateToUnicode) )
	{
		mycontentqueuelist_Enqueue(&(pParams->pPagesArray[pParams->nCurrentPageNum].queueContens), &(pParams->CurrentContent));
	}

uscita:

	if ( !(pParams->bStreamStateToUnicode) )
	{
		mystringqueuelist_Free(&(pParams->CurrentContent.queueFilters));
		mydictionaryqueuelist_Free(&(pParams->CurrentContent.decodeParms));
		pParams->myDataDecodeParams.numFilter = 0;
	}

	return retValue;
}

// streamdictitems: T NAME contentkeyvalue {T NAME contentkeyvalue}
int streamdictitems(Params *pParams)
{
	if ( pParams->myToken.Type !=  T_NAME )
	{
		snprintf(pParams->szError, 8192, "ERROR streamdictitems: Expected token T_NAME, found TOKEN no. %d\n", pParams->myToken.Type);
		myShowErrorMessage(pParams, pParams->szError, 1);
		return 0;
	}
	strncpy(pParams->szCurrKeyName, pParams->myToken.vString, strnlen(pParams->myToken.vString, 4096) + 1);

	if ( strncmp(pParams->szCurrKeyName, "Length", 1024) == 0 )
		pParams->bStreamLengthIsPresent = 1;

	if ( strncmp(pParams->szCurrKeyName, "F", 1024) == 0 )
		pParams->CurrentContent.bExternalFile = 1;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	GetNextToken(pParams);

	if ( !contentkeyvalue(pParams) )
		return 0;

	while ( pParams->myToken.Type ==  T_NAME )
	{
		strncpy(pParams->szCurrKeyName, pParams->myToken.vString, strnlen(pParams->myToken.vString, 4096) + 1);

		if ( strncmp(pParams->szCurrKeyName, "Length", 1024) == 0 )
			pParams->bStreamLengthIsPresent = 1;

		if ( strncmp(pParams->szCurrKeyName, "F", 1024) == 0 )
			pParams->CurrentContent.bExternalFile = 1;

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ)
		PrintToken(&(pParams->myToken), ' ', ' ', 1);
		#endif

		GetNextToken(pParams);

		if ( !contentkeyvalue(pParams) )
			return 0;
	}

	return 1;
}

/*
contentkeyvalue : T_INT_LITERAL [ T_INT_LITERAL T_KW_R ]
                | T_NAME
                | T_STRING_LITERAL
                | T_STRING_HEXADECIMAL
                | TSTRING
                | contentkeyarray
                | contentkeydict
                ;
*/
int contentkeyvalue(Params *pParams)
{
	int n1 = -1;
	int n2 = -1;
	//int len;

	switch ( pParams->myToken.Type )
	{
		case T_INT_LITERAL:
			n1 = pParams->myToken.vInt;

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			GetNextToken(pParams);

			if ( pParams->myToken.Type == T_INT_LITERAL)
			{
				n2 = pParams->myToken.vInt;

				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ)
				PrintToken(&(pParams->myToken), ' ', ' ', 1);
				#endif

				GetNextToken(pParams);

				if ( !match(pParams, T_KW_R, "contentkeyvalue") )
					return 0;
			}

			if ( n2 < 0 )
			{
				if ( strncmp(pParams->szCurrKeyName, "Length", 1024) == 0 )
				{
					pParams->CurrentContent.LengthFromPdf = n1;
				}
				else if ( strncmp(pParams->szCurrKeyName, "WMode", 1024) == 0 )
				{
					pParams->nCurrFontWritingMode = n1;
				}
			}
			else
			{
				if ( strncmp(pParams->szCurrKeyName, "Length", 1024) == 0 )
				{
					pParams->CurrentContent.LengthFromPdf = 0;

					if ( !ParseLengthObject(pParams, n1) )
					{
						snprintf(pParams->szError, 8192, "ERROR contentkeyvalue streamobj number %d\n", n1);
						myShowErrorMessage(pParams, pParams->szError, 1);
						return 0;
					}

					pParams->CurrentContent.LengthFromPdf = pParams->nCurrentStreamLenghtFromObjNum;
				}
				else if ( strncmp(pParams->szCurrKeyName, "UseCMap", 1024) == 0 ) // UseCMap REF
				{
					pParams->nCurrentUseCMapRef = n1;
				}
			}
			break;
		case T_NAME:
			if ( (strncmp(pParams->szCurrKeyName, "Filter", 1024) == 0) || (strncmp(pParams->szCurrKeyName, "FFilter", 1024) == 0) )
			{
				if ( (strncmp(pParams->myToken.vString, "FlateDecode", 1024) != 0) && pParams->bStreamStateToUnicode )
				{
					snprintf(pParams->szError, 8192, "ERROR contentkeyvalue(bStreamStateToUnicode): Filters other than FlateDecode are not supported in this version of the program.\n");
					myShowErrorMessage(pParams, pParams->szError, 1);
					return 0;
				}

				//UseCMap PREDEFINED
				if ( strncmp(pParams->szCurrKeyName, "UseCMap", 1024) == 0 )
				{
					strncpy(pParams->szUseCMap, pParams->myToken.vString, strnlen(pParams->myToken.vString, 4096) + 1);
				}

				mystringqueuelist_Enqueue(&(pParams->CurrentContent.queueFilters), pParams->myToken.vString);
				if ( (strncmp(pParams->szCurrKeyName, "FFilter", 1024) == 0) )
					pParams->CurrentContent.bExternalFile = 1;
				pParams->nCountFilters++;
			}

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			GetNextToken(pParams);
			break;
		case T_STRING_LITERAL:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			// LET'S IGNORE
			GetNextToken(pParams);
			break;
		case T_STRING_HEXADECIMAL:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			// LET'S IGNORE
			GetNextToken(pParams);
			break;
		case T_STRING:
			// LET'S IGNORE
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			GetNextToken(pParams);
			break;
		case T_QOPAREN:
			if ( !contentkeyarray(pParams) )
				return 0;
			break;
		case T_DICT_BEGIN:
			if ( !contentkeydict(pParams) )
				return 0;
			if ( (strncmp(pParams->szCurrKeyName, "DecodeParms", 1024) == 0) || (strncmp(pParams->szCurrKeyName, "FDecodeParms", 1024) == 0) )
				pParams->nCountDecodeParams++;
			break;
		default:
			snprintf(pParams->szError, 8192, "ERROR contentkeyvalue: Expected one of these tokens: T_INT_LITERAL, T_NAME, T_QOPAREN, TDICT_BEGIN; found TOKEN no. %d instead\n", pParams->myToken.Type);
			myShowErrorMessage(pParams, pParams->szError, 1);
			#if defined(MYDEBUG_PRINT_ALL)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			return 0;
			break;
	}

	return 1;
}

// contentkeyarray : T_QOPAREN ({TNAME} | {T_KW_NULL | contentkeydict}) T_QCPAREN;
int contentkeyarray(Params *pParams)
{
	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_QOPAREN, "contentkeyarray") )
		return 0;

	switch ( pParams->myToken.Type )
	{
		case T_NAME:
			while ( pParams->myToken.Type == T_NAME )
			{
				if ( (strncmp(pParams->szCurrKeyName, "Filter", 1024) == 0) || (strncmp(pParams->szCurrKeyName, "FFilter", 1024) == 0) )
				{
					mystringqueuelist_Enqueue(&(pParams->CurrentContent.queueFilters), pParams->myToken.vString);
					if ( (strncmp(pParams->szCurrKeyName, "FFilter", 1024) == 0) )
						pParams->CurrentContent.bExternalFile = 1;
					pParams->nCountFilters++;
				}

				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ)
				PrintToken(&(pParams->myToken), ' ', ' ', 1);
				#endif

				GetNextToken(pParams);
			}
			break;
		case T_KW_NULL:
		case T_DICT_BEGIN:
			while ( pParams->myToken.Type == T_KW_NULL || pParams->myToken.Type == T_DICT_BEGIN )
			{
				if ( pParams->myToken.Type == T_DICT_BEGIN )
				{
					if ( !contentkeydict(pParams) )
						return 0;
					pParams->myDataDecodeParams.numFilter++;

					pParams->nCountDecodeParams++;
				}

				if (pParams->myToken.Type == T_KW_NULL)
				{
					pParams->myDataDecodeParams.tok.Type = T_KW_NULL;

					if ( NULL != pParams->myDataDecodeParams.pszKey )
					{
						free(pParams->myDataDecodeParams.pszKey);
						pParams->myDataDecodeParams.pszKey = NULL;
					}
					mydictionaryqueuelist_Enqueue(&(pParams->CurrentContent.decodeParms), &(pParams->myDataDecodeParams));

					pParams->myDataDecodeParams.numFilter++;

					pParams->nCountDecodeParams++;

					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ)
					PrintToken(&(pParams->myToken), ' ', ' ', 1);
					#endif

					GetNextToken(pParams);
				}
			}
			break;
		default:
			snprintf(pParams->szError, 8192, "ERROR contentkeyarray: Expected one of these tokens: T_NAME, T_KW_NULL, TDICT_BEGIN; found TOKEN no. %d instead\n", pParams->myToken.Type);
			myShowErrorMessage(pParams, pParams->szError, 1);
			#if defined(MYDEBUG_PRINT_ALL)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			return 0;
			break;
	}

	if ( !match(pParams, T_QCPAREN, "contentkeyarray") )
	{
		return 0;
	}

	return 1;
}

// contentkeydict: T DICT BEGIN T NAME contentkeyvalueinternal {T NAME contentkeyvalueinternal} T DICT END;
int contentkeydict(Params *pParams)
{
	int len = 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_DICT_BEGIN, "contentkeydict") )
		return 0;

	if ( T_NAME != pParams->myToken.Type )
		return 0;

	if ( NULL != pParams->myDataDecodeParams.pszKey )
	{
		free(pParams->myDataDecodeParams.pszKey);
		pParams->myDataDecodeParams.pszKey = NULL;
	}

	len = strnlen(pParams->myToken.vString, 1024);
	pParams->myDataDecodeParams.pszKey = (char*)malloc(sizeof(char) * len + sizeof(char));
	if ( NULL == pParams->myDataDecodeParams.pszKey )
	{
		snprintf(pParams->szError, 8192, "ERROR contentkeydict: unable to allocate %lu bytes of memory for pParams->myDataDecodeParams.pszKey\n", sizeof(char) * len + sizeof(char));
		myShowErrorMessage(pParams, pParams->szError, 1);
		return 0;
	}
	strncpy(pParams->myDataDecodeParams.pszKey, pParams->myToken.vString, len + sizeof(char));

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	GetNextToken(pParams);

	if ( !contentkeyvalueinternal(pParams) )
		return 0;

	while ( pParams->myToken.Type == T_NAME )
	{
		if ( NULL != pParams->myDataDecodeParams.pszKey )
		{
			free(pParams->myDataDecodeParams.pszKey);
			pParams->myDataDecodeParams.pszKey = NULL;
		}
		len = strnlen(pParams->myToken.vString, 1024);
		pParams->myDataDecodeParams.pszKey = (char*)malloc(sizeof(char) * len + sizeof(char));
		if ( NULL == pParams->myDataDecodeParams.pszKey )
		{
			snprintf(pParams->szError, 8192, "ERROR contentkeydict: unable to allocate %lu bytes of memory for pParams->myDataDecodeParams.pszKey\n", sizeof(char) * len + sizeof(char));
			myShowErrorMessage(pParams, pParams->szError, 1);
			return 0;
		}
		strncpy(pParams->myDataDecodeParams.pszKey, pParams->myToken.vString, len + sizeof(char));

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ)
		PrintToken(&(pParams->myToken), ' ', ' ', 1);
		#endif

		GetNextToken(pParams);

		if ( !contentkeyvalueinternal(pParams) )
		{
			return 0;
		}
	}

	if ( !match(pParams, T_DICT_END, "contentkeydict") )
	{
		return 0;
	}

	return 1;
}

/*
contentkeyvalueinternal : T_INT_LITERAL [ T_INT_LITERAL T_KW_R ]
                        | T_NAME
                        | T_STRING_LITERAL
                        | T_STRING_HEXADECIMAL
                        | TSTRING
                        | T_KW_TRUE
                        | T_KW_FALSE
                        | T_REAL_LITERAL
                        | contentkeyarrayinternal
                        | contentkeydict
                        ;
*/
int contentkeyvalueinternal(Params *pParams)
{
	int n1 = -1;
	int n2 = -1;

	switch ( pParams->myToken.Type )
	{
		case T_INT_LITERAL:
			n1 = pParams->myToken.vInt;

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			GetNextToken(pParams);

			if ( pParams->myToken.Type == T_INT_LITERAL)
			{
				n2 = pParams->myToken.vInt;

				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ)
				PrintToken(&(pParams->myToken), ' ', ' ', 1);
				#endif

				GetNextToken(pParams);

				if ( !match(pParams, T_KW_R, "contentkeyvalueinternal") )
					return 0;
			}
			if ( n2 < 0 )
			{
				if ( (strncmp(pParams->szCurrKeyName, "DecodeParms", 1024) == 0) || (strncmp(pParams->szCurrKeyName, "FDecodeParms", 1024) == 0) )
				{
					pParams->myDataDecodeParams.tok.Type = T_INT_LITERAL;
					pParams->myDataDecodeParams.tok.vInt = n1;
					mydictionaryqueuelist_Enqueue(&(pParams->CurrentContent.decodeParms), &(pParams->myDataDecodeParams));
				}
			}
			break;
		case T_NAME:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			GetNextToken(pParams);
			break;
		case T_STRING_LITERAL: 
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			// LET'S IGNORE
			GetNextToken(pParams);
			break;
		case T_STRING_HEXADECIMAL: 
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			// LET'S IGNORE
			GetNextToken(pParams);
			break;
		case T_STRING: 
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			// LET'S IGNORE
			GetNextToken(pParams);
			break;
		case T_KW_TRUE:        
		case T_KW_FALSE:       
		case T_REAL_LITERAL:   
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			// LET'S IGNORE
			GetNextToken(pParams);
			break;
		case T_QOPAREN:
			if ( !contentkeyarrayinternal(pParams) )
				return 0;
			break;
		case T_DICT_BEGIN:
			if ( !contentkeydict(pParams) )
				return 0;
			break;
		default:
			snprintf(pParams->szError, 8192, "ERROR contentkeyvalue: Expected one of these tokens: T_INT_LITERAL, T_NAME, T_QOPAREN, TDICT_BEGIN; found TOKEN no. %d instead\n", pParams->myToken.Type);
			myShowErrorMessage(pParams, pParams->szError, 1);
			#if defined(MYDEBUG_PRINT_ALL)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			return 0;
			break;
	}

	return 1;
}

// contentkeyarrayinternal: T QOPAREN T STRING HEXADECIMAL T STRING HEXADECIMAL T QCPAREN
int contentkeyarrayinternal(Params *pParams)
{
	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_QOPAREN, "contentkeyarrayinternal") )
		return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_STRING_HEXADECIMAL, "contentkeyarrayinternal") )
		return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_STRING_HEXADECIMAL, "contentkeyarrayinternal") )
		return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_QCPAREN, "contentkeyarrayinternal") )
		return 0;

	return 1;
}

// ************************************************************************************************************************

// lengthobj: T INT LITERAL T INT LITERAL T KW OBJ T INT LITERAL T KW ENDOBJ;
int lengthobj(Params *pParams)
{
	if ( !matchLengthObj(pParams, T_INT_LITERAL, "lengthobj") )
		return 0;

	if ( !matchLengthObj(pParams, T_INT_LITERAL, "lengthobj") )
		return 0;

	if ( !matchLengthObj(pParams, T_KW_OBJ, "lengthobj") )
		return 0;

	if ( pParams->myTokenLengthObj.Type != T_INT_LITERAL )
	{
		snprintf(pParams->szError, 8192, "\nERROR lengthobj -> syntax error: Expected token T_INT_LITERAL, found token no. %d\n", pParams->myTokenLengthObj.Type);
		myShowErrorMessage(pParams, pParams->szError, 1);
		#if defined(MYDEBUG_PRINT_ALL)
		PrintToken(&(pParams->myTokenLengthObj), '\0', ' ', 1);
		#endif
		return 0;
	}

	pParams->nCurrentStreamLenghtFromObjNum = pParams->myTokenLengthObj.vInt;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_LENGTHOBJ)
	PrintToken(&(pParams->myTokenLengthObj), ' ', ' ', 1);
	#endif

	GetNextTokenLengthObj(pParams);

	if ( !matchLengthObj(pParams, T_KW_ENDOBJ, "lengthobj") )
		return 0;

	return 1;
}

// ************************************************************************************************************************

// integer obj: T INT LITERAL T INT LITERAL T KW OBJ T INT LITERAL T KW ENDOBJ;
int integer_obj(Params *pParams)
{
	if ( !matchLengthObj(pParams, T_INT_LITERAL, "integer_obj") )
		return 0;

	if ( !matchLengthObj(pParams, T_INT_LITERAL, "integer_obj") )
		return 0;

	if ( !matchLengthObj(pParams, T_KW_OBJ, "integer_obj") )
		return 0;

	if ( pParams->myTokenLengthObj.Type != T_INT_LITERAL )
	{
		snprintf(pParams->szError, 8192, "\nERROR integer_obj -> syntax error: Expected token T_INT_LITERAL, found token no. %d\n", pParams->myTokenLengthObj.Type);
		myShowErrorMessage(pParams, pParams->szError, 1);
		#if defined(MYDEBUG_PRINT_ALL)
		PrintToken(&(pParams->myTokenLengthObj), '\0', ' ', 1);
		#endif
		return 0;
	}

	pParams->nCurrentTrailerIntegerNum = pParams->myTokenLengthObj.vInt;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_INTEGEROBJ)
	PrintToken(&(pParams->myTokenLengthObj), ' ', ' ', 1);
	#endif

	GetNextTokenLengthObj(pParams);

	if ( !matchLengthObj(pParams, T_KW_ENDOBJ, "integer_obj") )
		return 0;

	return 1;
}

// ************************************************************************************************************************

int MakeDirectResourcesString(Params *pParams)
{
	if ( pParams->bMakeDirectFontResourceString || pParams->bMakeDirectGsResourceString)
	{
		int bFont = 0;
		int bGs = 0;
		size_t len;

		if ( pParams->bInFontObj )
		{
			bFont = 1;
		}
		else if ( pParams->bInGsObj )
		{
			bGs = 1;
		}

		switch ( pParams->myToken.Type )
		{
			case T_STRING_LITERAL:
				if ( bFont )
				{
					memcpy(pParams->pszDirectFontResourceString + pParams->lenDirectFontResourceString, "(", 1);
					pParams->lenDirectFontResourceString += 1;

					len = strnlen(pParams->lexeme, 4096);
					memcpy(pParams->pszDirectFontResourceString + pParams->lenDirectFontResourceString, pParams->lexeme, len);
					pParams->lenDirectFontResourceString += len;

					memcpy(pParams->pszDirectFontResourceString + pParams->lenDirectFontResourceString, ") ", 2);
					pParams->lenDirectFontResourceString += 2;
				}
				else if ( bGs )
				{
					memcpy(pParams->pszDirectGsResourceString + pParams->lenDirectGsResourceString, "(", 1);
					pParams->lenDirectGsResourceString += 1;

					len = strnlen(pParams->lexeme, 4096);
					memcpy(pParams->pszDirectGsResourceString + pParams->lenDirectGsResourceString, pParams->lexeme, len);
					pParams->lenDirectGsResourceString += len;

					memcpy(pParams->pszDirectGsResourceString + pParams->lenDirectGsResourceString, ") ", 1);
					pParams->lenDirectGsResourceString += 2;
				}
			break;
			case T_STRING_HEXADECIMAL:
				if ( bFont )
				{
					memcpy(pParams->pszDirectFontResourceString + pParams->lenDirectFontResourceString, "<", 1);
					pParams->lenDirectFontResourceString += 1;

					len = strnlen(pParams->lexeme, 4096);
					memcpy(pParams->pszDirectFontResourceString + pParams->lenDirectFontResourceString, pParams->lexeme, len);
					pParams->lenDirectFontResourceString += len;

					memcpy(pParams->pszDirectFontResourceString + pParams->lenDirectFontResourceString, "< ", 2);
					pParams->lenDirectFontResourceString += 2;
				}
				else if ( bGs )
				{
					memcpy(pParams->pszDirectGsResourceString + pParams->lenDirectGsResourceString, ">", 1);
					pParams->lenDirectGsResourceString += 1;

					len = strnlen(pParams->lexeme, 4096);
					memcpy(pParams->pszDirectGsResourceString + pParams->lenDirectGsResourceString, pParams->lexeme, len);
					pParams->lenDirectGsResourceString += len;

					memcpy(pParams->pszDirectGsResourceString + pParams->lenDirectGsResourceString, "> ", 1);
					pParams->lenDirectGsResourceString += 2;
				}
			break;
			case T_NAME:
				if ( bFont )
				{
					memcpy(pParams->pszDirectFontResourceString + pParams->lenDirectFontResourceString, "/", 1);
					pParams->lenDirectFontResourceString += 1;

					len = strnlen(pParams->lexeme, 4096);
					memcpy(pParams->pszDirectFontResourceString + pParams->lenDirectFontResourceString, pParams->lexeme, len);
					pParams->lenDirectFontResourceString += len;

					memcpy(pParams->pszDirectFontResourceString + pParams->lenDirectFontResourceString, " ", 1);
					pParams->lenDirectFontResourceString += 1;
				}
				else if ( bGs )
				{
					memcpy(pParams->pszDirectGsResourceString + pParams->lenDirectGsResourceString, "/", 1);
					pParams->lenDirectGsResourceString += 1;

					len = strnlen(pParams->lexeme, 4096);
					memcpy(pParams->pszDirectGsResourceString + pParams->lenDirectGsResourceString, pParams->lexeme, len);
					pParams->lenDirectGsResourceString += len;

					memcpy(pParams->pszDirectGsResourceString + pParams->lenDirectGsResourceString, " ", 1);
					pParams->lenDirectGsResourceString += 1;
				}
			break;
			case T_INT_LITERAL:
				if ( bFont )
				{
					len = strnlen(pParams->lexeme, 256);
					memcpy(pParams->pszDirectFontResourceString + pParams->lenDirectFontResourceString, pParams->lexeme, len);
					pParams->lenDirectFontResourceString += len;
					memcpy(pParams->pszDirectFontResourceString + pParams->lenDirectFontResourceString, " ", 1);
					pParams->lenDirectFontResourceString += 1;
				}
				else if ( bGs )
				{
					len = strnlen(pParams->lexeme, 256);
					memcpy(pParams->pszDirectGsResourceString + pParams->lenDirectGsResourceString, pParams->lexeme, len);
					pParams->lenDirectGsResourceString += len;
					memcpy(pParams->pszDirectGsResourceString + pParams->lenDirectGsResourceString, " ", 1);
					pParams->lenDirectGsResourceString += 1;
				}
			break;
			case T_REAL_LITERAL:
				if ( bFont )
				{
					len = strnlen(pParams->lexeme, 256);
					memcpy(pParams->pszDirectFontResourceString + pParams->lenDirectFontResourceString, pParams->lexeme, len);
					pParams->lenDirectFontResourceString += len;
					memcpy(pParams->pszDirectFontResourceString + pParams->lenDirectFontResourceString, " ", 1);
					pParams->lenDirectFontResourceString += 1;
				}
				else if ( bGs )
				{
					len = strnlen(pParams->lexeme, 256);
					memcpy(pParams->pszDirectGsResourceString + pParams->lenDirectGsResourceString, pParams->lexeme, len);
					pParams->lenDirectGsResourceString += len;
					memcpy(pParams->pszDirectGsResourceString + pParams->lenDirectGsResourceString, " ", 1);
					pParams->lenDirectGsResourceString += 1;
				}
			break;
			case T_QOPAREN:
				if ( bFont )
				{
					memcpy(pParams->pszDirectFontResourceString + pParams->lenDirectFontResourceString, "[", 1);
					pParams->lenDirectFontResourceString += 1;
				}
				else if ( bGs )
				{
					memcpy(pParams->pszDirectGsResourceString + pParams->lenDirectGsResourceString, "[", 1);
					pParams->lenDirectGsResourceString += 1;
				}
			break;
			case T_QCPAREN:
				if ( bFont )
				{
					memcpy(pParams->pszDirectFontResourceString + pParams->lenDirectFontResourceString, "] ", 2);
					pParams->lenDirectFontResourceString += 2;
				}
				else if ( bGs )
				{
					memcpy(pParams->pszDirectGsResourceString + pParams->lenDirectGsResourceString, "] ", 2);
					pParams->lenDirectGsResourceString += 2;
				}
			break;
			case T_LEFT_CURLY_BRACKET:
				if ( bFont )
				{
					memcpy(pParams->pszDirectFontResourceString + pParams->lenDirectFontResourceString, "{", 1);
					pParams->lenDirectFontResourceString += 1;
				}
				else if ( bGs )
				{
					memcpy(pParams->pszDirectGsResourceString + pParams->lenDirectGsResourceString, "{", 1);
					pParams->lenDirectGsResourceString += 1;
				}
			break;
			case T_RIGHT_CURLY_BRACKET:
				if ( bFont )
				{
					memcpy(pParams->pszDirectFontResourceString + pParams->lenDirectFontResourceString, "} ", 2);
					pParams->lenDirectFontResourceString += 2;
				}
				else if ( bGs )
				{
					memcpy(pParams->pszDirectGsResourceString + pParams->lenDirectGsResourceString, "} ", 2);
					pParams->lenDirectGsResourceString += 2;
				}
			break;
			case T_DICT_BEGIN:
				if ( bFont )
				{
					memcpy(pParams->pszDirectFontResourceString + pParams->lenDirectFontResourceString, "<<", 2);
					pParams->lenDirectFontResourceString += 2;
				}
				else if ( bGs )
				{
					memcpy(pParams->pszDirectGsResourceString + pParams->lenDirectGsResourceString, "<<", 2);
					pParams->lenDirectGsResourceString += 2;
				}
			break;
			case T_DICT_END:
				if ( bFont )
				{
					memcpy(pParams->pszDirectFontResourceString + pParams->lenDirectFontResourceString, ">> ", 3);
					pParams->lenDirectFontResourceString += 3;
				}
				else if ( bGs )
				{
					memcpy(pParams->pszDirectGsResourceString + pParams->lenDirectGsResourceString, ">> ", 3);
					pParams->lenDirectGsResourceString += 3;
				}
			break;
			case T_KW_NULL:
				if ( bFont )
				{
					memcpy(pParams->pszDirectFontResourceString + pParams->lenDirectFontResourceString, "null ", 5);
					pParams->lenDirectFontResourceString += 5;
				}
				else if ( bGs )
				{
					memcpy(pParams->pszDirectGsResourceString + pParams->lenDirectGsResourceString, "null ", 5);
					pParams->lenDirectGsResourceString += 5;
				}
			break;
			case T_KW_FALSE:
				if ( bFont )
				{
					memcpy(pParams->pszDirectFontResourceString + pParams->lenDirectFontResourceString, "false ", 6);
					pParams->lenDirectFontResourceString += 6;
				}
				else if ( bGs )
				{
					memcpy(pParams->pszDirectGsResourceString + pParams->lenDirectGsResourceString, "false ", 6);
					pParams->lenDirectGsResourceString += 6;
				}
			break;
			case T_KW_TRUE:
				if ( bFont )
				{
					memcpy(pParams->pszDirectFontResourceString + pParams->lenDirectFontResourceString, "true ", 5);
					pParams->lenDirectFontResourceString += 5;
				}
				else if ( bGs )
				{
					memcpy(pParams->pszDirectGsResourceString + pParams->lenDirectGsResourceString, "true ", 5);
					pParams->lenDirectGsResourceString += 5;
				}
			break;
			case T_KW_R:
				if ( bFont )
				{
					memcpy(pParams->pszDirectFontResourceString + pParams->lenDirectFontResourceString, "R ", 2);
					pParams->lenDirectFontResourceString += 2;
				}
				else if ( bGs )
				{
					memcpy(pParams->pszDirectGsResourceString + pParams->lenDirectGsResourceString, "R ", 2);
					pParams->lenDirectGsResourceString += 2;
				}
			break;
			default:
			break;
		}
	}

	return 1;
}

// resourcesdictionary
int resourcesdictionary(Params *pParams)
{
	pParams->bMakeDirectFontResourceString = 0;
	pParams->bMakeDirectGsResourceString = 0;

	pParams->szDirectFontResourceName[0] = '\0';
	pParams->szDirectGsResourceName[0] = '\0';

	pParams->bInFontObj = 0;
	pParams->bInGsObj = 0;

	if ( T_INT_LITERAL != pParams->myToken.Type )
	{
		snprintf(pParams->szError, 8192, "ERROR resourcesdictionary: expected T_INT_LITERAL; found token no. pParams->myToken.Type.\n");
		myShowErrorMessage(pParams, pParams->szError, 1);
		#if defined(MYDEBUG_PRINT_ALL)
		PrintToken(&(pParams->myToken), '\t', ' ', 1);
		#endif
		return 0;
	}
	pParams->nCurrentParsingObj = pParams->myToken.vInt;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_RESOURCESDICT)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	GetNextToken(pParams);

	//if (!match(pParams, T INT LITERAL, "resourcesdictionary")
	// return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_RESOURCESDICT) || defined(MYDEBUG_PRINT_ON_ManageContent_FN)
	wprintf(L"resourcesdictionary -> ");
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_INT_LITERAL, "resourcesdictionary") )
		return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_RESOURCESDICT) || defined(MYDEBUG_PRINT_ON_ManageContent_FN)
	wprintf(L"resourcesdictionary -> ");
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_KW_OBJ, "resourcesdictionary") )
		return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_RESOURCESDICT) || defined(MYDEBUG_PRINT_ON_ManageContent_FN)
	wprintf(L"resourcesdictionary -> ");
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_DICT_BEGIN, "resourcesdictionary") )
		return 0;


	if ( !resourcesdictionarybody(pParams) )
		return 0;


	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_RESOURCESDICT) || defined(MYDEBUG_PRINT_ON_ManageContent_FN)
	wprintf(L"resourcesdictionary -> ");
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_DICT_END, "resourcesdictionary") )
		return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_RESOURCESDICT) || defined(MYDEBUG_PRINT_ON_ManageContent_FN)
	wprintf(L"resourcesdictionary -> ");
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_KW_ENDOBJ, "resourcesdictionary") )
		return 0;

	return 1;
}

// resourcesdictionarybody:
int resourcesdictionarybody(Params *pParams)
{
	// nCurrentPageResources -> 0 if the page has no references to Resources;
	//                                  -1 if the page inherits Resources from one of its relatives;
	//                                  otherwise an entire > 0 indicating reference to the number of the Resources object.

	pParams->bXObjectKeys = 0;
	pParams->bFontsKeys = 0;
	pParams->bGsKeys = 0;

	while ( pParams->myToken.Type == T_NAME )
	{
		strncpy(pParams->szCurrKeyName, pParams->myToken.vString, 4096 - 1);

		if ( strncmp(pParams->szCurrKeyName, "Font", 4096) == 0 )
		{
			pParams->bInFontObj = 1;
		}
		else if ( strncmp(pParams->szCurrKeyName, "ExtGState", 4096) == 0 )
		{
			pParams->bInGsObj = 1;
		}

		if ( DICTIONARY_TYPE_XOBJ == pParams->nDictionaryType )
		{
			strncpy(pParams->szCurrResourcesKeyName, pParams->myToken.vString, 4096 - 1);

			pParams->bXObjectKeys = 1;
			pParams->bFontsKeys = 0;
			pParams->bGsKeys = 0;
		}
		else if ( DICTIONARY_TYPE_FONT == pParams->nDictionaryType )
		{
			strncpy(pParams->szCurrResourcesKeyName, pParams->myToken.vString, 4096 - 1);

			pParams->bXObjectKeys = 0;
			pParams->bFontsKeys = 1;
			pParams->bGsKeys = 0;
		}
		else if ( DICTIONARY_TYPE_GS == pParams->nDictionaryType )
		{
			strncpy(pParams->szCurrResourcesKeyName, pParams->myToken.vString, 4096 - 1);

			pParams->bGsKeys = 1;
			pParams->bXObjectKeys = 0;
			pParams->bFontsKeys = 0;
		}

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_RESOURCESDICT) || defined(MYDEBUG_PRINT_ON_ManageContent_FN)
		wprintf(L"resourcesdictionarybody -> ");
		PrintToken(&(pParams->myToken), ' ', ' ', 1);
		#endif

		GetNextToken(pParams);

		if ( !resourcesdictionaryitems(pParams) )
			return 0;
	}

	return 1;
}

// resourcesdictionaryitems: T NAME
//                          | T_INT_LITERAL [ T_INT_LITERAL T_KW_R ]
//                          
//                          
//                          | T_INT_LITERAL
//                          | T_REAL_LITERAL
//                          | T KW TRUE
//                          | T_KW_FALSE
//                          | T_KW_NULL
//                          
//                          | T_DICT_BEGIN resourcesdictobjs T_DICT_END
//                          ;
int resourcesdictionaryitems(Params *pParams)
{
	double dNum;
	int iNum;
	//int iGen;

	switch ( pParams->myToken.Type )
	{
		case T_NAME:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_RESOURCESDICT) || defined(MYDEBUG_PRINT_ON_ManageContent_FN)
			wprintf(L"resourcesdictionaryitems -> ");
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			MakeDirectResourcesString(pParams);

			GetNextToken(pParams);

			break;
		case T_INT_LITERAL:
			mynumstacklist_Push(&(pParams->myNumStack), pParams->myToken.vInt);

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_RESOURCESDICT) || defined(MYDEBUG_PRINT_ON_ManageContent_FN)
			wprintf(L"resourcesdictionaryitems -> ");
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			MakeDirectResourcesString(pParams);

			GetNextToken(pParams);

			if ( pParams->myToken.Type == T_INT_LITERAL )
			{
				mynumstacklist_Push(&(pParams->myNumStack), pParams->myToken.vInt);

				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_RESOURCESDICT) || defined(MYDEBUG_PRINT_ON_ManageContent_FN)
				wprintf(L"resourcesdictionaryitems -> ");
				PrintToken(&(pParams->myToken), ' ', ' ', 1);
				#endif

				MakeDirectResourcesString(pParams);

				GetNextToken(pParams);

				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_RESOURCESDICT) || defined(MYDEBUG_PRINT_ON_ManageContent_FN)
				wprintf(L"resourcesdictionaryitems -> ");
				PrintToken(&(pParams->myToken), ' ', ' ', 1);
				#endif

				MakeDirectResourcesString(pParams);

				if ( !match(pParams, T_KW_R, "resourcesdictionaryitems") )
					return 0;

				mynumstacklist_Pop(&(pParams->myNumStack), &dNum);
				//iGen = (int)dNum;
				mynumstacklist_Pop(&(pParams->myNumStack), &dNum);
				iNum = (int)dNum;

				if ( DICTIONARY_TYPE_RESOURCES == pParams->nDictionaryType && pParams->nCurrentPageResources < 0 )
				{
					pParams->nCurrentPageResources = iNum;
					pParams->bXObjectKeys = 0;
					pParams->bFontsKeys = 0;
					pParams->bGsKeys = 0;
				}

				if ( !(pParams->bIsInXObjState) )
				{
					if ( pParams->bXObjectKeys )
					{
						if ( pParams->nCurrentPageNum > 0 )
						{
							Scope PageScope;
							int nRes;
							size_t len;
							uint32_t nDataSize;
							uint32_t bContentAlreadyProcessed;

							PageScope = pParams->pPagesArray[pParams->nCurrentPageNum].myScopeHT_XObjRef;
							len = strnlen(pParams->szCurrResourcesKeyName, 128);
							nRes = scopeFind(&PageScope, pParams->szCurrResourcesKeyName, len + sizeof(char), (void*)&iNum, &nDataSize, &bContentAlreadyProcessed, 1);
							if ( nRes < 0 ) // NOT FOUND
							{
								bContentAlreadyProcessed = 0;
								nRes = scopeInsert(&PageScope, pParams->szCurrResourcesKeyName, len + sizeof(char), (void*)&iNum, sizeof(iNum), bContentAlreadyProcessed);
								if ( nRes )
								{
									#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_RESOURCESDICT) || defined(MYDEBUG_PRINT_ON_ManageContent_FN)
									wprintf(L"resourcesdictionaryitems -> INSERTED XOBJ Key = '%s' -> %d 0 R INTO THE SCOPE\n", pParams->szCurrResourcesKeyName, iNum);
									#endif
								}
							}
						}
						else
						{
							#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_RESOURCESDICT) || defined(MYDEBUG_PRINT_ON_ManageContent_FN)
							//wprintf(L"ECCO, tail (pParams->myXObjRefList) l'XObjRef -> %s %d 0 R\n", pParams->szCurrResourcesKeyName, iNum);
							wprintf(L"HERE, resourcesdictionaryitems -> enqueuing(pParams->myXObjRefList) the XObjRef(Key = '%s') %d of page(objnum = %d)\n", pParams->szCurrResourcesKeyName, iNum, pParams->nCurrentPageParsingObj);
							#endif
							myobjreflist_Enqueue(&(pParams->myXObjRefList), pParams->szCurrResourcesKeyName, iNum);
						}
					}
					else
					{
						if ( strncmp(pParams->szCurrKeyName, "XObject", 4096) == 0  )
							pParams->nCurrentXObjRef = iNum;
					}

					if ( pParams->bFontsKeys )
					{
						if ( pParams->nCurrentPageNum > 0 )
						{
							Scope PageScope;
							int nRes;
							size_t len;
							uint32_t nDataSize;
							uint32_t bContentAlreadyProcessed;

							PageScope = pParams->pPagesArray[pParams->nCurrentPageNum].myScopeHT_FontsRef;
							len = strnlen(pParams->szCurrResourcesKeyName, 128);
							nRes = scopeFind(&PageScope, pParams->szCurrResourcesKeyName, len + sizeof(char), (void*)&iNum, &nDataSize, &bContentAlreadyProcessed, 1);
							if ( nRes < 0 ) // NOT FOUND
							{
								bContentAlreadyProcessed = 0;
								nRes = scopeInsert(&PageScope, pParams->szCurrResourcesKeyName, len + sizeof(char), (void*)&iNum, sizeof(iNum), bContentAlreadyProcessed);
								if ( nRes )
								{
									#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_RESOURCESDICT) || defined(MYDEBUG_PRINT_ON_ManageContent_FN)
									wprintf(L"resourcesdictionaryitems -> INSERTED FONT Key = '%s' -> %d 0 R INTO THE SCOPE\n", pParams->szCurrResourcesKeyName, iNum);
									#endif
								}
							}
						}
						else
						{
							#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_RESOURCESDICT) || defined(MYDEBUG_PRINT_ON_ManageContent_FN)
							wprintf(L"HERE, resourcesdictionaryitems -> enqueuing(pParams->myFontsRefList) the FontsRef(Key = '%s') %d of page(obinum = %d)\n", pParams->szCurrResourcesKeyName, iNum, pParams->nCurrentPageParsingObj);
							#endif
							myobjreflist_Enqueue(&(pParams->myFontsRefList), pParams->szCurrResourcesKeyName, iNum);
						}

						if ( pParams->bMakeDirectFontResourceString )
						{
							pParams->bMakeDirectFontResourceString = 0;
							free(pParams->pszDirectFontResourceString);
							pParams->pszDirectFontResourceString = NULL;
							pParams->lenDirectFontResourceString = 0;
						}
					}
					else
					{
						if ( strncmp(pParams->szCurrKeyName, "Font", 4096) == 0  )
						{
							pParams->nCurrentFontsRef = iNum;

							if ( pParams->bMakeDirectFontResourceString )
							{
								pParams->bMakeDirectFontResourceString = 0;
								free(pParams->pszDirectFontResourceString);
								pParams->pszDirectFontResourceString = NULL;
								pParams->lenDirectFontResourceString = 0;
							}
						}
					}

					if ( pParams->bGsKeys )
					{
						if ( pParams->nCurrentPageNum > 0 )
						{
							Scope PageScope;
							int nRes;
							size_t len;
							uint32_t nDataSize;
							uint32_t bContentAlreadyProcessed;

							PageScope = pParams->pPagesArray[pParams->nCurrentPageNum].myScopeHT_GsRef;
							len = strnlen(pParams->szCurrResourcesKeyName, 128);
							nRes = scopeFind(&PageScope, pParams->szCurrResourcesKeyName, len + sizeof(char), (void*)&iNum, &nDataSize, &bContentAlreadyProcessed, 1);
							if ( nRes < 0 ) // NOT FOUND
							{
								bContentAlreadyProcessed = 0;
								nRes = scopeInsert(&PageScope, pParams->szCurrResourcesKeyName, len + sizeof(char), (void*)&iNum, sizeof(iNum), bContentAlreadyProcessed);
								if ( nRes )
								{
									#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_RESOURCESDICT) || defined(MYDEBUG_PRINT_ON_ManageContent_FN)
									wprintf(L"resourcesdictionaryitems -> INSERTED GS Key = '%s' -> %d 0 R INTO THE SCOPE\n", pParams->szCurrResourcesKeyName, iNum);
									#endif
								}
							}
						}
						else
						{
							#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_RESOURCESDICT) || defined(MYDEBUG_PRINT_ON_ManageContent_FN)
							wprintf(L"HERE, resourcesdictionaryitems -> enqueuing(pParams->myGsRefList) the GsRef(Key = '%s') %d of page(obinum = %d)\n", pParams->szCurrResourcesKeyName, iNum, pParams->nCurrentPageParsingObj);
							#endif
							myobjreflist_Enqueue(&(pParams->myGsRefList), pParams->szCurrResourcesKeyName, iNum);
						}

						if ( pParams->bMakeDirectGsResourceString )
						{
							pParams->bMakeDirectGsResourceString = 0;
							free(pParams->pszDirectGsResourceString);
							pParams->pszDirectGsResourceString = NULL;
							pParams->lenDirectGsResourceString = 0;
						}
					}
					else
					{
						if ( strncmp(pParams->szCurrKeyName, "ExtGState", 4096) == 0  )
						{
							pParams->nCurrentGsRef = iNum;

							if ( pParams->bMakeDirectGsResourceString )
							{
								pParams->bMakeDirectGsResourceString = 0;
								free(pParams->pszDirectGsResourceString);
								pParams->pszDirectGsResourceString = NULL;
								pParams->lenDirectGsResourceString = 0;
							}
						}
					}
				}
				else
				{
					if ( pParams->bXObjectKeys )
					{
						if ( pParams->nCurrentPageNum > 0 )
						{
							Scope PageScope;
							int nRes;
							size_t len;
							uint32_t nDataSize;
							uint32_t bContentAlreadyProcessed;

							PageScope = pParams->pPagesArray[pParams->nCurrentPageNum].myScopeHT_XObjRef;
							len = strnlen(pParams->szCurrResourcesKeyName, 128);
							nRes = scopeFind(&PageScope, pParams->szCurrResourcesKeyName, len + sizeof(char), (void*)&iNum, &nDataSize, &bContentAlreadyProcessed, 1);
							if ( nRes < 0 ) // NOT FOUND
							{
								bContentAlreadyProcessed = 0;
								nRes = scopeInsert(&PageScope, pParams->szCurrResourcesKeyName, len + sizeof(char), (void*)&iNum, sizeof(iNum), bContentAlreadyProcessed);
								if ( nRes )
								{
									#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_RESOURCESDICT) || defined(MYDEBUG_PRINT_ON_ManageContent_FN)
									wprintf(L"resourcesdictionaryitems -> INSERTED XOBJ Key = '%s' -> %d 0 R INTO THE SCOPE\n", pParams->szCurrResourcesKeyName, iNum);
									#endif
								}
							}
						}
						else
						{
							#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_RESOURCESDICT) || defined(MYDEBUG_PRINT_ON_ManageContent_FN)
							wprintf(L"HERE 2, resourcesdictionaryitems -> enqueuing(pParams->myXObjRefList) the XObjRef(Key = '%s') %d of page(objnum = %d)\n", pParams->szCurrResourcesKeyName, iNum, pParams->nCurrentPageParsingObj);
							#endif
							myobjreflist_Enqueue(&(pParams->myXObjRefList), pParams->szCurrResourcesKeyName, iNum);
						}
					}
					else
					{
						if ( strncmp(pParams->szCurrKeyName, "XObject", 4096) == 0  )
							pParams->nCurrentXObjRef = iNum;
					}

					if ( pParams->bFontsKeys )
					{
						if ( pParams->nCurrentPageNum > 0 )
						{
							Scope PageScope;
							int nRes;
							size_t len;
							uint32_t nDataSize;
							uint32_t bContentAlreadyProcessed;

							PageScope = pParams->pPagesArray[pParams->nCurrentPageNum].myScopeHT_FontsRef;
							len = strnlen(pParams->szCurrResourcesKeyName, 128);
							nRes = scopeFind(&PageScope, pParams->szCurrResourcesKeyName, len + sizeof(char), (void*)&iNum, &nDataSize, &bContentAlreadyProcessed, 1);
							if ( nRes < 0 ) // NOT FOUND
							{
								bContentAlreadyProcessed = 0;
								nRes = scopeInsert(&PageScope, pParams->szCurrResourcesKeyName, len + sizeof(char), (void*)&iNum, sizeof(iNum), bContentAlreadyProcessed);
								if ( nRes )
								{
									#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_RESOURCESDICT) || defined(MYDEBUG_PRINT_ON_ManageContent_FN)
									wprintf(L"resourcesdictionaryitems -> INSERTED FONT Key = '%s' -> %d 0 R INTO THE SCOPE\n", pParams->szCurrResourcesKeyName, iNum);
									#endif
								}
							}
						}
						else
						{
							#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_RESOURCESDICT) || defined(MYDEBUG_PRINT_ON_ManageContent_FN)
							wprintf(L"HERE 2, resourcesdictionaryitems -> enqueuing(pParams->myFontsRefList) the FontsRef(Key = '%s') %d of page(objnum = %d)\n", pParams->szCurrResourcesKeyName, iNum, pParams->nCurrentPageParsingObj);
							#endif
							myobjreflist_Enqueue(&(pParams->myFontsRefList), pParams->szCurrResourcesKeyName, iNum);
						}

						if ( pParams->bMakeDirectFontResourceString )
						{
							pParams->bMakeDirectFontResourceString = 0;
							free(pParams->pszDirectFontResourceString);
							pParams->pszDirectFontResourceString = NULL;
							pParams->lenDirectFontResourceString = 0;
						}
					}
					else
					{
						if ( strncmp(pParams->szCurrKeyName, "Font", 4096) == 0  )
						{
							pParams->nCurrentFontsRef = iNum;

							if ( pParams->bMakeDirectFontResourceString )
							{
								pParams->bMakeDirectFontResourceString = 0;
								free(pParams->pszDirectFontResourceString);
								pParams->pszDirectFontResourceString = NULL;
								pParams->lenDirectFontResourceString = 0;
							}
						}
					}

					if ( pParams->bGsKeys )
					{
						if ( pParams->nCurrentPageNum > 0 )
						{
							Scope PageScope;
							int nRes;
							size_t len;
							uint32_t nDataSize;
							uint32_t bContentAlreadyProcessed;

							PageScope = pParams->pPagesArray[pParams->nCurrentPageNum].myScopeHT_GsRef;
							len = strnlen(pParams->szCurrResourcesKeyName, 128);
							nRes = scopeFind(&PageScope, pParams->szCurrResourcesKeyName, len + sizeof(char), (void*)&iNum, &nDataSize, &bContentAlreadyProcessed, 1);
							if ( nRes < 0 ) // NOT FOUND
							{
								bContentAlreadyProcessed = 0;
								nRes = scopeInsert(&PageScope, pParams->szCurrResourcesKeyName, len + sizeof(char), (void*)&iNum, sizeof(iNum), bContentAlreadyProcessed);
								if ( nRes )
								{
									#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_RESOURCESDICT) || defined(MYDEBUG_PRINT_ON_ManageContent_FN)
									wprintf(L"resourcesdictionaryitems -> INSERTED GS Key = '%s' -> %d 0 R INTO THE SCOPE\n", pParams->szCurrResourcesKeyName, iNum);
									#endif
								}
							}
						}
						else
						{
							#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_RESOURCESDICT) || defined(MYDEBUG_PRINT_ON_ManageContent_FN)
							wprintf(L"HERE 2, resourcesdictionaryitems -> enqueuing(pParams->myGsRefList) the GsRef(Key = '%s') %d of page(objnum = %d)\n", pParams->szCurrResourcesKeyName, iNum, pParams->nCurrentPageParsingObj);
							#endif
							myobjreflist_Enqueue(&(pParams->myGsRefList), pParams->szCurrResourcesKeyName, iNum);
						}

						if ( pParams->bMakeDirectGsResourceString )
						{
							pParams->bMakeDirectGsResourceString = 0;
							free(pParams->pszDirectGsResourceString);
							pParams->pszDirectGsResourceString = NULL;
							pParams->lenDirectGsResourceString = 0;
						}
					}
					else
					{
						if ( strncmp(pParams->szCurrKeyName, "ExtGState", 4096) == 0  )
						{
							pParams->nCurrentGsRef = iNum;

							if ( pParams->bMakeDirectGsResourceString )
							{
								pParams->bMakeDirectGsResourceString = 0;
								free(pParams->pszDirectGsResourceString);
								pParams->pszDirectGsResourceString = NULL;
								pParams->lenDirectGsResourceString = 0;
							}
						}
					}

				}
			}
			else
			{
				mynumstacklist_Pop(&(pParams->myNumStack), &dNum);
			}
			break;
		case T_STRING_LITERAL:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_RESOURCESDICT) || defined(MYDEBUG_PRINT_ON_ManageContent_FN)
			wprintf(L"resourcesdictionaryitems -> ");
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			MakeDirectResourcesString(pParams);

			GetNextToken(pParams);
			break;
		case T_STRING_HEXADECIMAL:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_RESOURCESDICT) || defined(MYDEBUG_PRINT_ON_ManageContent_FN)
			wprintf(L"resourcesdictionaryitems -> ");
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			MakeDirectResourcesString(pParams);

			GetNextToken(pParams);
			break;
		case T_REAL_LITERAL:
		case T_KW_FALSE:
		case T_KW_TRUE:
		case T_KW_NULL:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_RESOURCESDICT) || defined(MYDEBUG_PRINT_ON_ManageContent_FN)
			wprintf(L"resourcesdictionaryitems -> ");
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			GetNextToken(pParams);
			break;
		case T_QOPAREN:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_RESOURCESDICT) || defined(MYDEBUG_PRINT_ON_ManageContent_FN)
			wprintf(L"resourcesdictionaryitems -> ");
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			pParams->countArrayScope = 1;

			MakeDirectResourcesString(pParams);

			GetNextToken(pParams);

			if ( !resourcesarrayobjs(pParams) )
				return 0;

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_RESOURCESDICT) || defined(MYDEBUG_PRINT_ON_ManageContent_FN)
			wprintf(L"resourcesdictionaryitems -> ");
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			MakeDirectResourcesString(pParams);

			if ( !match(pParams, T_QCPAREN, "resourcesdictionaryitems") )
				return 0;

			pParams->countArrayScope = 0;
			break;
		case T_DICT_BEGIN:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_RESOURCESDICT) || defined(MYDEBUG_PRINT_ON_ManageContent_FN)
			wprintf(L"resourcesdictionaryitems -> ");
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			if ( pParams->bInFontObj )
			{
				size_t len;
				char szNum[256];

				if ( NULL != pParams->pszDirectFontResourceString )
				{
					free(pParams->pszDirectFontResourceString);
					pParams->pszDirectFontResourceString = NULL;
				}

				pParams->bMakeDirectFontResourceString = 1;
				pParams->pszDirectFontResourceString = (unsigned char*)malloc(sizeof(unsigned char) * pParams->nSizeDirectResourceString);
				if ( NULL == pParams->pszDirectFontResourceString )
				{
					snprintf(pParams->szError, 8192, "ERROR resourcesdictionaryitems: malloc failed for pParams->pszDirectFontResourceString\n");
					myShowErrorMessage(pParams, pParams->szError, 1);
					wprintf(L"ERROR resourcesdictionaryitems: malloc failed for pParams->pszDirectFontResourceString\n");
					return 0;
				}
				pParams->lenDirectFontResourceString = 0;

				snprintf(szNum, 256, "%d 0 obj <<", pParams->nCurrentPageParsingObj);
				len = strnlen(szNum, 256);

				memcpy(pParams->pszDirectFontResourceString, szNum, len);
				pParams->lenDirectFontResourceString += len;
			}
			else if ( pParams->bInGsObj )
			{
				size_t len;
				char szNum[256];

				if ( NULL != pParams->pszDirectGsResourceString )
				{
					free(pParams->pszDirectGsResourceString);
					pParams->pszDirectGsResourceString = NULL;
				}

				pParams->bMakeDirectGsResourceString = 1;
				pParams->pszDirectGsResourceString = (unsigned char*)malloc(sizeof(unsigned char) * pParams->nSizeDirectResourceString);
				if ( NULL == pParams->pszDirectGsResourceString )
				{
					snprintf(pParams->szError, 8192, "ERROR resourcesdictionaryitems: malloc failed for pParams->pszDirectGsResourceString\n");
					myShowErrorMessage(pParams, pParams->szError, 1);
					wprintf(L"ERROR resourcesdictionaryitems: malloc failed for pParams->pszDirectGsResourceString\n");
					return 0;
				}
				pParams->lenDirectGsResourceString = 0;

				snprintf(szNum, 256, "%d 0 obj <<", pParams->nCurrentPageParsingObj);
				len = strnlen(szNum, 256);

				memcpy(pParams->pszDirectGsResourceString, szNum, len);
				pParams->lenDirectGsResourceString += len;
			}

			GetNextToken(pParams);

			if ( !resourcesdictobjs(pParams) )
				return 0;

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_RESOURCESDICT) || defined(MYDEBUG_PRINT_ON_ManageContent_FN)
			wprintf(L"resourcesdictionaryitems -> ");
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			MakeDirectResourcesString(pParams);

			if ( !match(pParams, T_DICT_END, "resourcesdictionaryitems") )
				return 0;

			if ( pParams->bMakeDirectFontResourceString )
			{
				memcpy(pParams->pszDirectFontResourceString + pParams->lenDirectFontResourceString, " endobj\n\0", 9);
				pParams->lenDirectFontResourceString += 8;

				pParams->bMakeDirectFontResourceString = 0;
			}
			else if ( pParams->bMakeDirectGsResourceString )
			{
				memcpy(pParams->pszDirectGsResourceString + pParams->lenDirectGsResourceString, " endobj\n\0", 9);
				pParams->lenDirectGsResourceString += 8;

				pParams->bMakeDirectGsResourceString = 0;
			}

			pParams->bInFontObj = 0;
			pParams->bInGsObj = 0;

			pParams->bXObjectKeys = 0;
			pParams->bFontsKeys = 0;
			pParams->bGsKeys = 0;
			break;
		default:
			snprintf(pParams->szError, 8192, "Error parsing resourcesdictionaryitems: invalid token: %d\n", pParams->myToken.Type);
			myShowErrorMessage(pParams, pParams->szError, 1);
			#if defined(MYDEBUG_PRINT_ALL)
			PrintToken(&(pParams->myToken), '\0', ' ', 1);
			#endif
			return 0;
			break;
	}

	return 1;
}

// resourcesarrayobjs:
int resourcesarrayobjs(Params *pParams)
{
	do
	{
		if ( pParams->myToken.Type == T_QCPAREN )
			pParams->countArrayScope--;
		else if ( pParams->myToken.Type == T_QOPAREN )
			pParams->countArrayScope++;

		if ( pParams->myToken.Type == T_ERROR || pParams->myToken.Type == T_EOF )
		{
			snprintf(pParams->szError, 8192, "Error parsing resourcesarrayobjs: invalid token: %d\n", pParams->myToken.Type);
			myShowErrorMessage(pParams, pParams->szError, 1);
			#if defined(MYDEBUG_PRINT_ALL)
			PrintToken(&(pParams->myToken), '\0', ' ', 1);
			#endif
			return 0;
		}

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_RESOURCESDICT) || defined(MYDEBUG_PRINT_ON_ManageContent_FN)
		wprintf(L"resourcesarrayobjs -> ");
		PrintToken(&(pParams->myToken), ' ', ' ', 1);
		#endif

		MakeDirectResourcesString(pParams);

		GetNextToken(pParams);

	} while ( pParams->myToken.Type != T_QCPAREN || pParams->countArrayScope > 1 );

	return 1;
}

// resourcesdictobjs:
int resourcesdictobjs(Params *pParams)
{
	if ( DICTIONARY_TYPE_RESOURCES == pParams->nDictionaryType )
	{
		if ( strncmp(pParams->szCurrKeyName, "XObject", 4096) == 0 )
		{
			pParams->bXObjectKeys = 1;
			pParams->bFontsKeys = 0;
			pParams->bGsKeys = 0;
		}
		else if ( strncmp(pParams->szCurrKeyName, "Font", 4096) == 0 )
		{
			pParams->bXObjectKeys = 0;
			pParams->bFontsKeys = 1;
			pParams->bGsKeys = 0;
		}
		else if ( strncmp(pParams->szCurrKeyName, "ExtGState", 4096) == 0 )
		{
			pParams->bXObjectKeys = 0;
			pParams->bFontsKeys = 0;
			pParams->bGsKeys = 1;
		}
	}

	while ( T_NAME == pParams->myToken.Type )
	{
		strncpy(pParams->szCurrResourcesKeyName, pParams->myToken.vString, 4096 - 1);

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_RESOURCESDICT) || defined(MYDEBUG_PRINT_ON_ManageContent_FN)
		wprintf(L"resourcesdictobjs -> ");
		PrintToken(&(pParams->myToken), ' ', ' ', 1);
		#endif

		if ( pParams->bFontsKeys )
		{
			if ( '\0' == pParams->szDirectFontResourceName[0] )
				strncpy(pParams->szDirectFontResourceName, pParams->szCurrResourcesKeyName, strnlen(pParams->szCurrResourcesKeyName, 4096));
		}
		else if ( pParams->bGsKeys )
		{
			if ( '\0' == pParams->szDirectGsResourceName[0] )
				strncpy(pParams->szDirectGsResourceName, pParams->szCurrResourcesKeyName, strnlen(pParams->szCurrResourcesKeyName, 4096));
		}

		MakeDirectResourcesString(pParams);

		GetNextToken(pParams);

		if ( !resourcesdictionaryitems(pParams) )
			return 0;
	}

	return 1;
}

// ***********************************************************************************************************************

//contentxobj: T INT LITERAL T INT LITERAL T KW OBJ contentxobjbody T KW ENDOBJ;
int contentxobj(Params *pParams)
{
	pParams->nCurrentXObjResourcesRef = 0;

	pParams->bIsInXObjState = 1;
	pParams->bIsInFontObjState = 1;
	pParams->bIsInGsObjState = 1;

	pParams->nCurrentXObjRef = 0;
	pParams->nCurrentFontsRef = 0;
	pParams->nCurrentGsRef = 0;

	pParams->nCountDecodeParams = pParams->nCountFilters = 0;

	pParams->bXObjIsIndirect = 1;
	pParams->bInXObj = 0;
	pParams->nXObjRef = 0;
	pParams->bXObjIsImage = 0;

	pParams->bFontObjIsIndirect = 1;
	pParams->bInFontObj = 0;
	pParams->nFontObjRef = 0;

	pParams->bGsObjIsIndirect = 1;
	pParams->bInGsObj = 0;
	pParams->nGsObjRef = 0;

	pParams->szCurrResourcesKeyName[0] = '\0';

	pParams->bInternalDict = 0;


	if ( T_INT_LITERAL != pParams->myToken.Type )
	{
		snprintf(pParams->szError, 8192, "ERROR contentxobj: expected T_INT_LITERAL; found token no. pParams->myToken.Type.\n");
		myShowErrorMessage(pParams, pParams->szError, 1);
		#if defined(MYDEBUG_PRINT_ALL)
		PrintToken(&(pParams->myToken), '\t', ' ', 1);
		#endif
		return 0;
	}
	pParams->nCurrentParsingObj = pParams->myToken.vInt;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMXOBJ)
	wprintf(L"contentxobj -> ");
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	GetNextToken(pParams);

	//if (!match(pParams, T INT LITERAL, "contentxobj")
	// return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMXOBJ)
	wprintf(L"contentxobj -> ");
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_INT_LITERAL, "contentxobj") )
		return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMXOBJ)
	wprintf(L"contentxobj -> ");
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif
	if ( !match(pParams, T_KW_OBJ, "contentxobj") )
		return 0;

	if ( !contentxobjbody(pParams) )
		return 0;

	if ( pParams->bXObjIsImage )
	{
		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMXOBJ)
		wprintf(L"contentxobj -> Object %d is an image. Exiting.\n\n", pParams->nCurrentParsingObj);
		#endif

		mystringqueuelist_Free(&(pParams->CurrentContent.queueFilters));
		mydictionaryqueuelist_Free(&(pParams->CurrentContent.decodeParms));
		pParams->myDataDecodeParams.numFilter = 0;

		goto uscita;
	}

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMXOBJ)
	wprintf(L"contentxobj -> ");
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_KW_ENDOBJ, "contentxobj") )
		return 0;

	if ( !(pParams->bStreamLengthIsPresent) )
	{
		snprintf(pParams->szError, 8192, "ERROR contentxobj: the 'Length' key is missing.\n");
		myShowErrorMessage(pParams, pParams->szError, 1);
		return 0;
	}

	if ( pParams->nCurrentXObjResourcesRef > 0 )
	{
		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMXOBJ) || defined(MYDEBUG_PRINT_ON_ManageContent_FN)
		wprintf(L"contentxobj -> FETCHING THE RESOURCES FROM %d 0 R\n", pParams->nCurrentXObjResourcesRef);
		#endif

		pParams->nDictionaryType = DICTIONARY_TYPE_RESOURCES;
		if ( !ParseDictionaryObject(pParams, pParams->nCurrentXObjResourcesRef) )
			return 0;
	}

	if ( pParams->nXObjRef )
	{
		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMXOBJ) || defined(MYDEBUG_PRINT_ON_ManageContent_FN)
		wprintf(L"contentxobj -> FETCHING THE XOBJREFS FROM %d 0 R\n", pParams->nXObjRef);
		#endif

		pParams->nDictionaryType = DICTIONARY_TYPE_XOBJ;

		ParseDictionaryObject(pParams, pParams->nXObjRef);
	}

uscita:

	pParams->bInXObj = 0;
	pParams->bIsInXObjState = 0;

	pParams->bInFontObj = 0;
	pParams->bIsInFontObjState = 0;

	pParams->bInGsObj = 0;
	pParams->bIsInGsObjState = 0;

	pParams->szCurrResourcesKeyName[0] = '\0';

	if ( NULL != pParams->myDataDecodeParams.pszKey )
	{
		free(pParams->myDataDecodeParams.pszKey);
		pParams->myDataDecodeParams.pszKey = NULL;
	}

	if ( pParams->nCurrentXObjRef > 0 )
	{
		pParams->nDictionaryType = DICTIONARY_TYPE_XOBJ;
		if ( !ParseDictionaryObject(pParams, pParams->nCurrentXObjRef) )
			return 0;

		while ( myobjreflist_Dequeue(&(pParams->myXObjRefList), pParams->szTemp, &(pParams->nTemp)) )
		{
			myobjreflist_Enqueue(&(pParams->myObjsTable[pParams->nCurrentPageParsingObj]->myXObjRefList), pParams->szTemp, pParams->nTemp);
		}
	}

	if ( pParams->nCurrentFontsRef > 0 )
	{
		pParams->nDictionaryType = DICTIONARY_TYPE_FONT;
		if ( !ParseDictionaryObject(pParams, pParams->nCurrentFontsRef) )
			return 0;

		while ( myobjreflist_Dequeue(&(pParams->myFontsRefList), pParams->szTemp, &(pParams->nTemp)) )
		{
			myobjreflist_Enqueue(&(pParams->myObjsTable[pParams->nCurrentPageParsingObj]->myFontsRefList), pParams->szTemp, pParams->nTemp);
		}
	}

	if ( pParams->nCurrentGsRef > 0 )
	{
		pParams->nDictionaryType = DICTIONARY_TYPE_GS;
		if ( !ParseDictionaryObject(pParams, pParams->nCurrentGsRef) )
			return 0;

		while ( myobjreflist_Dequeue(&(pParams->myGsRefList), pParams->szTemp, &(pParams->nTemp)) )
		{
			myobjreflist_Enqueue(&(pParams->myObjsTable[pParams->nCurrentPageParsingObj]->myGsRefList), pParams->szTemp, pParams->nTemp);
		}
	}

	pParams->nCurrentXObjRef = 0;
	pParams->nCurrentFontsRef = 0;
	pParams->nCurrentGsRef = 0;

	return 1;
}

// contentxobjbody: T DICT BEGIN xobjstreamdictitems T DICT END T KW STREAM T STREAM T KW ENDSTREAM
int contentxobjbody(Params *pParams)
{
	int retValue = 1;

	pParams->CurrentContent.bExternalFile = 0;
	pParams->CurrentContent.Offset = 0;
	pParams->CurrentContent.LengthFromPdf = 0;
	pParams->bStreamLengthIsPresent = 0;

	pParams->myDataDecodeParams.numFilter = 0;
	pParams->myDataDecodeParams.pszKey = NULL;

	mystringqueuelist_Init(&(pParams->CurrentContent.queueFilters));

	mydictionaryqueuelist_Init(&(pParams->CurrentContent.decodeParms), 1, 1);

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMXOBJ)
	wprintf(L"contentxobjbody -> ");
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_DICT_BEGIN, "contentxobjbody") )
	{
		retValue = 0;
		goto uscita;
	}

	if ( !xobjstreamdictitems(pParams) )
	{
		retValue = 0;
		goto uscita;
	}

	if ( pParams->bXObjIsImage )
		goto uscita;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMXOBJ)
	wprintf(L"contentxobjbody -> ");
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_DICT_END, "contentxobjbody") )
	{
		retValue = 0;
		goto uscita;
	}

	if ( pParams->myToken.Type != T_KW_STREAM )
	{
		snprintf(pParams->szError, 8192, "ERROR contentxobjbody: Expected token T_KW_STREAM, found TOKEN no. %d\n", pParams->myToken.Type);
		myShowErrorMessage(pParams, pParams->szError, 1);
		#if defined(MYDEBUG_PRINT_ALL)
		PrintToken(&(pParams->myToken), ' ', ' ', 1);
		#endif
		retValue = 0;
		goto uscita;
	}

	pParams->CurrentContent.Offset = pParams->nNumBytesReadFromCurrentStream;
	pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.StreamOffset = pParams->CurrentContent.Offset;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMXOBJ)
	wprintf(L"contentxobjbody -> ");
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( fseek(pParams->fp, pParams->CurrentContent.Offset + pParams->CurrentContent.LengthFromPdf, SEEK_SET) != 0 )
	{
		snprintf(pParams->szError, 8192, "ERROR contentxobjbody: fseek\n");
		myShowErrorMessage(pParams, pParams->szError, 1);
		retValue = 0;
		goto uscita;
	}

	pParams->blockLen = (pParams->pMyBlockSrc = NULL, fread(pParams->myBlock, 1, BLOCK_SIZE, pParams->fp));
	if ( pParams->blockLen == 0 )
	{
		pParams->myToken.Type = T_EOF;
		retValue = 0;
		goto uscita;
	}
	pParams->blockCurPos = 0;

	GetNextToken(pParams);

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMXOBJ)
	wprintf(L"contentxobjbody -> ");
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_KW_ENDSTREAM, "contentxobjbody") )
	{
		retValue = 0;
		goto uscita;
	}

	if ( pParams->nCountDecodeParams > 0 )
	{
		if ( pParams->nCountDecodeParams != pParams->nCountFilters )
		{
			snprintf(pParams->szError, 8192, "ERROR parsing contentxobjbody: the number of DecodeParams(%d) does not match the number of Filters(%d)\n", pParams->nCountDecodeParams, pParams->nCountFilters);
			myShowErrorMessage(pParams, pParams->szError, 1);
			retValue = 0;
			goto uscita;
		}
	}

uscita:

	return retValue;
}

// xobjstreamdictitems: {T NAME xobjcontentkeyvalue};
int xobjstreamdictitems(Params *pParams)
{
	while ( T_NAME == pParams->myToken.Type )
	{
		strncpy(pParams->szCurrKeyName, pParams->myToken.vString, strnlen(pParams->myToken.vString, 4096) + 1);

		if ( strncmp(pParams->szCurrKeyName, "Length", 1024) == 0 )
			pParams->bStreamLengthIsPresent = 1;

		if ( strncmp(pParams->szCurrKeyName, "F", 1024) == 0 )
			pParams->CurrentContent.bExternalFile = 1;

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMXOBJ)
		wprintf(L"xobjstreamdictitems -> ");
		PrintToken(&(pParams->myToken), ' ', ' ', 1);
		#endif

		GetNextToken(pParams);

		if ( pParams->bXObjIsImage )
			return 1;

		if ( !xobjcontentkeyvalue(pParams) )
			return 0;
	}

	return 1;
}

/*
xobjcontentkeyvalue : T_INT_LITERAL [ T_INT_LITERAL T_KW_R ]
                    | T_REAL_LITERAL
                    | T_NAME
                    | T_STRING_LITERAL
                    | T_STRING_HEXADECIMAL
                    | T_KW_TRUE
                    | T_KW_FALSE
                    | TSTRING
                    | xobjcontentkeyarray
                    | xobjcontentkeydict
                    ;
*/
int xobjcontentkeyvalue(Params *pParams)
{
	int n1 = -1;
	int n2 = -1;

	switch ( pParams->myToken.Type )
	{
		case T_INT_LITERAL:
			n1 = pParams->myToken.vInt;

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMXOBJ)
			wprintf(L"xobjcontentkeyvalue -> ");
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			GetNextToken(pParams);

			if ( pParams->myToken.Type == T_INT_LITERAL)
			{
				n2 = pParams->myToken.vInt;

				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMXOBJ)
				wprintf(L"xobjcontentkeyvalue -> ");
				PrintToken(&(pParams->myToken), ' ', ' ', 1);
				#endif

				GetNextToken(pParams);

				if ( !match(pParams, T_KW_R, "xobjcontentkeyvalue") )
					return 0;
			}
			if ( n2 < 0 )
			{
				if ( strncmp(pParams->szCurrKeyName, "Length", 1024) == 0 )
				{
					pParams->CurrentContent.LengthFromPdf = n1;
				}
			}
			else
			{
				if ( strncmp(pParams->szCurrKeyName, "Length", 1024) == 0 )
				{
					pParams->CurrentContent.LengthFromPdf = 0;

					if ( !ParseLengthObject(pParams, n1) )
					{
						snprintf(pParams->szError, 8192, "ERROR xobjcontentkeyvalue streamobj number %d\n", n1);
						myShowErrorMessage(pParams, pParams->szError, 1);
						return 0;
					}

					pParams->CurrentContent.LengthFromPdf = pParams->nCurrentStreamLenghtFromObjNum;
				}

				if ( pParams->bInXObj )
				{
					if ( strncmp(pParams->szCurrResourcesKeyName, "XObject", 4096) != 0  )
					{
						Scope PageScope;
						int nRes;
						size_t len;
						uint32_t nDataSize;
						uint32_t bContentAlreadyProcessed;

						PageScope = pParams->pPagesArray[pParams->nCurrentPageNum].myScopeHT_XObjRef;
						len = strnlen(pParams->szCurrResourcesKeyName, 128);

						nRes = scopeFind(&PageScope, pParams->szCurrResourcesKeyName, len + sizeof(char), (void*)&n1, &nDataSize, &bContentAlreadyProcessed, 1);
						if ( nRes < 0 ) // NOT FIND
						{
							bContentAlreadyProcessed = 0;
							nRes = scopeInsert(&PageScope, pParams->szCurrResourcesKeyName, len + sizeof(char), (void*)&n1, sizeof(n1), bContentAlreadyProcessed);
							
							if ( nRes )
							{
								#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMXOBJ) || defined(MYDEBUG_PRINT_ON_ManageContent_FN)
								wprintf(L"xobjcontentkeyvalue -> INSERTED XOBJ Key = '%s' -> %d %d R INTO THE SCOPE\n", pParams->szCurrResourcesKeyName, n1, n2);
								#endif
							}
						}
					}
					else
					{
						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMXOBJ)
						wprintf(L"HERE, xobjcontentkeyvalue -> NOT enqueuing pParams->nCurrentXObjRef %d of page(objnum = %d)\n", n1, pParams->nCurrentParsingObj);
						#endif
						pParams->nCurrentXObjRef = n1;
						pParams->bInXObj = 0;
						pParams->nXObjRef = n1;
						myobjreflist_Enqueue(&(pParams->myObjsTable[pParams->nCurrentParsingObj]->myXObjRefList), pParams->szCurrResourcesKeyName, n1);
					}
				}
				else if ( pParams->bInFontObj )
				{
					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMXOBJ)
					wprintf(L"HERE, xobjcontentkeyvalue -> IN pParams->bInFontObj(pParams->nCurrentParsingObj = %d); pParams->szCurrResourcesKeyName = <%s>\n", pParams->nCurrentParsingObj, pParams->szCurrResourcesKeyName);
					#endif

					if ( strncmp(pParams->szCurrResourcesKeyName, "Font", 4096) != 0  )
					{
						Scope PageScope;
						int nRes;
						size_t len;
						uint32_t nDataSize;
						uint32_t bContentAlreadyProcessed;

						PageScope = pParams->pPagesArray[pParams->nCurrentPageNum].myScopeHT_FontsRef;
						len = strnlen(pParams->szCurrResourcesKeyName, 128);
						nRes = scopeFind(&PageScope, pParams->szCurrResourcesKeyName, len + sizeof(char), (void*)&n1, &nDataSize, &bContentAlreadyProcessed, 1);
						
						if ( nRes < 0 ) // NOT FIND
						{
							bContentAlreadyProcessed = 0;
							nRes = scopeInsert(&PageScope, pParams->szCurrResourcesKeyName, len + sizeof(char), (void*)&n1, sizeof(n1), bContentAlreadyProcessed);
							
							if ( nRes )
							{
								#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMXOBJ) || defined(MYDEBUG_PRINT_ON_ManageContent_FN)
								wprintf(L"xobjcontentkeyvalue -> INSERTED FONT Key = '%s' -> %d %d R INTO THE SCOPE\n", pParams->szCurrResourcesKeyName, n1, n2);
								#endif
							}
						}
					}
					else
					{
						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMXOBJ)
						wprintf(L"HERE, xobjcontentkeyvalue -> NOT enqueuing pParams->nCurrentFontsRef %d of page(objnum = %d)\n", n1, pParams->nCurrentParsingObj);
						#endif
						pParams->nCurrentFontsRef = n1;
						pParams->bInFontObj = 0;
						pParams->nFontObjRef = n1;
						myobjreflist_Enqueue(&(pParams->myObjsTable[pParams->nCurrentParsingObj]->myFontsRefList), pParams->szCurrResourcesKeyName, n1);
					}
				}
				else if ( pParams->bInGsObj )
				{
					if ( strncmp(pParams->szCurrResourcesKeyName, "ExtGState", 4096) != 0  )
					{
						Scope PageScope;
						int nRes;
						size_t len;
						uint32_t nDataSize;
						uint32_t bContentAlreadyProcessed;

						PageScope = pParams->pPagesArray[pParams->nCurrentPageNum].myScopeHT_GsRef;
						len = strnlen(pParams->szCurrResourcesKeyName, 128);
						nRes = scopeFind(&PageScope, pParams->szCurrResourcesKeyName, len + sizeof(char), (void*)&n1, &nDataSize, &bContentAlreadyProcessed, 1);
						
						if ( nRes < 0 ) // NOT FOUND
						{
							bContentAlreadyProcessed = 0;
							nRes = scopeInsert(&PageScope, pParams->szCurrResourcesKeyName, len + sizeof(char), (void*)&n1, sizeof(n1), bContentAlreadyProcessed);
							
							if ( nRes )
							{
								#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMXOBJ) || defined(MYDEBUG_PRINT_ON_ManageContent_FN)
								wprintf(L"xobjcontentkeyvalue -> INSERTED GS Key = '%s' -> %d %d R INTO THE SCOPE\n", pParams->szCurrResourcesKeyName, n1, n2);
								#endif
							}
						}
					}
					else
					{
						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMXOBJ)
						wprintf(L"HERE, xobjcontentkeyvalue -> NOT enqueuing pParams->nCurrentGsRef %d of page(objnum = %d)\n", n1, pParams->nCurrentParsingObj);
						#endif
						pParams->nCurrentGsRef = n1;
						pParams->bInGsObj = 0;
						pParams->nGsObjRef = n1;
						myobjreflist_Enqueue(&(pParams->myObjsTable[pParams->nCurrentParsingObj]->myGsRefList), pParams->szCurrResourcesKeyName, n1);
					}
				}
				else
				{
					if ( !(pParams->bInternalDict) && (strncmp(pParams->szCurrKeyName, "Resources", 1024) == 0) )
					{
						pParams->nCurrentXObjResourcesRef = n1;
					}
				}

			}
			break;
		case T_REAL_LITERAL:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMXOBJ)
			wprintf(L"xobjcontentkeyvalue -> Object %d is an image. Exiting.\n\n", pParams->nCurrentParsingObj);
			#endif
			// LET'S IGNORE
			GetNextToken(pParams);
			break;
		case T_NAME:
			if ( (strncmp(pParams->szCurrKeyName, "Filter", 1024) == 0) || (strncmp(pParams->szCurrKeyName, "FFilter", 1024) == 0) )
			{
				mystringqueuelist_Enqueue(&(pParams->CurrentContent.queueFilters), pParams->myToken.vString);
				if ( (strncmp(pParams->szCurrKeyName, "FFilter", 1024) == 0) )
					pParams->CurrentContent.bExternalFile = 1;
				pParams->nCountFilters++;
			}
			else if ( strncmp(pParams->szCurrKeyName, "Subtype", 1024) == 0 )
			{
				if ( 'I' == pParams->myToken.vString[0] )
				{
					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMXOBJ)
					wprintf(L"xobjcontentkeyvalue -> Object %d is an image. Exiting.\n\n", pParams->nCurrentParsingObj);
					#endif

					pParams->bXObjIsImage = 1;
					return 1;
				}

				pParams->bXObjIsImage = 0;
			}

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMXOBJ)
			wprintf(L"xobjcontentkeyvalue -> ");
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			GetNextToken(pParams);
			break;
		case T_STRING_LITERAL: 
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMXOBJ)
			wprintf(L"xobjcontentkeyvalue -> ");
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			// LET'S IGNORE
			GetNextToken(pParams);
			break;
		case T_STRING_HEXADECIMAL: 
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMXOBJ)
			wprintf(L"xobjcontentkeyvalue -> ");
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			// LET'S IGNORE
			GetNextToken(pParams);
			break;
		case T_KW_TRUE:
		case T_KW_FALSE:
			// LET'S IGNORE
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMXOBJ)
			wprintf(L"xobjcontentkeyvalue -> ");
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			GetNextToken(pParams);
			break;
		case T_STRING: 
			// LET'S IGNORE
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMXOBJ)
			wprintf(L"xobjcontentkeyvalue -> ");
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			GetNextToken(pParams);
			break;
		case T_QOPAREN:
			if ( !xobjcontentkeyarray(pParams) )
				return 0;
			//GetNextToken(pParams);
			break;
		case T_DICT_BEGIN:
			pParams->bXObjIsIndirect = 0;
			pParams->bFontObjIsIndirect = 0;
			if ( !xobjcontentkeydict(pParams) )
				return 0;
			pParams->bXObjIsIndirect = 1;
			pParams->bFontObjIsIndirect = 1;
			if ( (strncmp(pParams->szCurrKeyName, "DecodeParms", 1024) == 0) || (strncmp(pParams->szCurrKeyName, "FDecodeParms", 1024) == 0) )
				pParams->nCountDecodeParams++;
			//GetNextToken(pParams);
			break;
		default:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMXOBJ)
			wprintf(L"ERROR xobjcontentkeyvalue: Expected one of these tokens: T_INT_LITERAL, T_NAME, T_QOPAREN, TDICT_BEGIN; found TOKEN no. %d instead:\n", pParams->myToken.Type);
			#endif
			
			snprintf(pParams->szError, 8192, "ERROR xobjcontentkeyvalue: Expected one of these tokens: T_INT_LITERAL, T_NAME, T_QOPAREN, TDICT_BEGIN; found TOKEN no. %d instead:\n", pParams->myToken.Type);
			myShowErrorMessage(pParams, pParams->szError, 1);
			
			#if defined(MYDEBUG_PRINT_ALL)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			
			return 0;
			
			break;
	}

	return 1;
}

// xobjcontentkeyarray: T QOPAREN xobjcontentkeyvalue T QCPAREN;
int xobjcontentkeyarray(Params *pParams)
{
	int countOpen = 0;
	//int countClose = 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMXOBJ)
	wprintf(L"xobjcontentkeyarray -> ");
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_QOPAREN, "xobycontentkeyarray") )
		return 0;

	countOpen = 1;

	ricomincia:
	while ( T_QCPAREN != pParams->myToken.Type )
	{
		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMXOBJ)
		wprintf(L"xobjcontentkeyarray -> ");
		PrintToken(&(pParams->myToken), ' ', ' ', 1);
		#endif

		GetNextToken(pParams);

		if ( T_QOPAREN == pParams->myToken.Type )
		{
			countOpen++;
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMXOBJ)
			#endif
		}
		else if ( T_QCPAREN == pParams->myToken.Type )
		{
			countOpen--;
		}
	}

	if ( countOpen > 0 )
	{
		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMXOBJ)
		wprintf(L"xobjcontentkeyarray -> ");
		PrintToken(&(pParams->myToken), ' ', ' ', 1);
		#endif

		GetNextToken(pParams);

		if ( T_QOPAREN == pParams->myToken.Type )
		{
			countOpen++;
		}
		else if ( T_QCPAREN == pParams->myToken.Type )
		{
			countOpen--;
		}

		goto ricomincia;
	}

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMXOBJ)
	wprintf(L"xobjcontentkeyarray -> ");
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_QCPAREN, "xobjcontentkeyarray") )
		return 0;

	return 1;
}

// xobjcontentkeydict: T DICT BEGIN {T NAME xobjcontentkeyvalue} T DICT END;
int xobjcontentkeydict(Params *pParams)
{
	int len = 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMXOBJ)
	wprintf(L"xobjcontentkeydict -> ");
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_DICT_BEGIN, "xobjcontentkeydict") )
	{
		return 0;
	}

	pParams->bInternalDict = 1;

	while ( pParams->myToken.Type == T_NAME )
	{

		if ( strncmp(pParams->szCurrKeyName, "Resources", 1024) == 0 )
		{
			if ( strncmp(pParams->myToken.vString, "XObject", 1024) == 0)
				pParams->bInXObj = 1;
			if ( strncmp(pParams->myToken.vString, "Font", 1024) == 0)
				pParams->bInFontObj = 1;
			if ( strncmp(pParams->myToken.vString, "ExtGState", 1024) == 0)
				pParams->bInGsObj = 1;
		}
		else
		{
			pParams->bInXObj = 0;
			pParams->bInFontObj = 0;
			pParams->bInGsObj = 0;
			pParams->szCurrResourcesKeyName[0] = '\0';
		}

		if ( pParams->bInXObj || pParams->bInFontObj || pParams->bInGsObj )
		{
			strncpy(pParams->szCurrResourcesKeyName, pParams->myToken.vString, strnlen(pParams->myToken.vString, 4096) + 1);
		}

		if ( NULL != pParams->myDataDecodeParams.pszKey )
		{
			free(pParams->myDataDecodeParams.pszKey);
			pParams->myDataDecodeParams.pszKey = NULL;
		}
		len = strnlen(pParams->myToken.vString, 1024);
		pParams->myDataDecodeParams.pszKey = (char*)malloc(sizeof(char) * len + sizeof(char));
		if ( NULL == pParams->myDataDecodeParams.pszKey )
		{
			snprintf(pParams->szError, 8192, "ERROR xobjcontentkeydict: unable to allocate %lu bytes of memory for pParams->myDataDecodeParams.pszKey\n", sizeof(char) * len + sizeof(char));
			myShowErrorMessage(pParams, pParams->szError, 1);
			return 0;
		}
		strncpy(pParams->myDataDecodeParams.pszKey, pParams->myToken.vString, len + sizeof(char));

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMXOBJ)
		wprintf(L"xobjcontentkeydict -> ");
		PrintToken(&(pParams->myToken), ' ', ' ', 1);
		#endif

		GetNextToken(pParams);

		if ( !xobjcontentkeyvalue(pParams) )
		{
			return 0;
		}
	}

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMXOBJ)
	wprintf(L"xobjcontentkeydict -> ");
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_DICT_END, "xobjcontentkeydict") )
	{
		return 0;
	}

	pParams->bInternalDict = 0;

	pParams->bInXObj = 0;
	pParams->bInFontObj = 0;
	pParams->bInGsObj = 0;
	pParams->szCurrResourcesKeyName[0] = '\0';

	return 1;
}

int gsobj(Params *pParams)
{
	pParams->nCurrentGsObjFontObjNum = 0;
	pParams->dCurrentGsObjFontSize = 0.0;

	if ( T_INT_LITERAL != pParams->myToken.Type )
	{
		snprintf(pParams->szError, 8192, "ERROR gsobj: expected T_INT_LITERAL; found token no. pParams->myToken.Type.\n");
		myShowErrorMessage(pParams, pParams->szError, 1);
		#if defined(MYDEBUG_PRINT_ALL)
		PrintToken(&(pParams->myToken), '\t', ' ', 1);
		#endif
		return 0;
	}
	pParams->nCurrentParsingObj = pParams->myToken.vInt;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_GSOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	GetNextToken(pParams);

	//if (!match(pParams, T INT LITERAL, "gsobj")
	// return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_GSOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif
	if ( !match(pParams, T_INT_LITERAL, "gsobj") )
		return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_GSOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_KW_OBJ, "gsobj") )
		return 0;

	if ( !gsobjbody(pParams) )
		return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_GSOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_KW_ENDOBJ, "gsobj") )
		return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_GSOBJ)
	wprintf(L"\ngsobj -> Font Obj Num = %u; Font Size = %f\n", pParams->nCurrentGsObjFontObjNum, pParams->dCurrentGsObjFontSize);
	#endif

	return 1;
}

// gsobjbody: T DICT BEGIN gsobjbody T DICT END;
int gsobjbody(Params *pParams)
{
	int countOpen = 0;
	//int countClose = 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_GSOBJ)
	wprintf(L"gsobjbody -> ");
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_DICT_BEGIN, "gsobjbody") )
		return 0;

	countOpen = 1;

	ricomincia:
	while ( T_DICT_END != pParams->myToken.Type )
	{
		if ( T_NAME == pParams->myToken.Type && strncmp(pParams->myToken.vString, "Font", 1024) == 0 )
		{
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_GSOBJ)
			wprintf(L"gsobjbody -> ");
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			GetNextToken(pParams);

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_GSOBJ)
			wprintf(L"gsobjbody -> ");
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			if ( !match(pParams, T_QOPAREN, "gsobjbody") )
				return 0;

			if ( T_INT_LITERAL != pParams->myToken.Type )
				return 0;
			pParams->nCurrentGsObjFontObjNum = pParams->myToken.vInt;

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_GSOBJ)
			wprintf(L"gsobjbody -> ");
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			GetNextToken(pParams);

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_GSOBJ)
			wprintf(L"gsobjbody -> ");
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			if ( !match(pParams, T_INT_LITERAL, "gsobjbody") )
				return 0;

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_GSOBJ)
			wprintf(L"gsobjbody -> ");
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			if ( !match(pParams, T_KW_R, "gsobjbody") )
				return 0;

			if ( T_INT_LITERAL == pParams->myToken.Type )
			{
				pParams->dCurrentGsObjFontSize = (double)pParams->myToken.vInt;
			}
			else if ( T_REAL_LITERAL == pParams->myToken.Type )
			{
				pParams->dCurrentGsObjFontSize = pParams->myToken.vDouble;
			}
			else
			{
				snprintf(pParams->szError, 8192, "ERROR gsobjbody: expected T_INT_LITERAL; found token no. pParams->myToken.Type.\n");
				myShowErrorMessage(pParams, pParams->szError, 1);
				#if defined(MYDEBUG_PRINT_ALL)
				PrintToken(&(pParams->myToken), '\t', ' ', 1);
				#endif
				return 0;
			}

			// Pass over the font size: the next token must be ']'
			GetNextToken(pParams);

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_GSOBJ)
			wprintf(L"gsobjbody -> ");
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			if ( !match(pParams, T_QCPAREN, "gsobjbody") )
				return 0;

			// match() has already read the token after ']': I examine it here and depart from the cycle,
			// without the GetNextToken at the bottom, which otherwise would jump to e.g. the '>' closure.
			if ( T_DICT_BEGIN == pParams->myToken.Type )
				countOpen++;
			else if ( T_DICT_END == pParams->myToken.Type )
				countOpen--;

			continue;
		}
		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_GSOBJ)
		else
		{
			wprintf(L"gsobjbody -> ");
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
		}
		#endif

		GetNextToken(pParams);

		if ( T_DICT_BEGIN == pParams->myToken.Type )
			countOpen++;
		else if ( T_DICT_END == pParams->myToken.Type )
			countOpen--;
	}

	if ( countOpen > 0 )
	{
		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_GSOBJ)
		wprintf(L"gsobjbody -> ");
		PrintToken(&(pParams->myToken), ' ', ' ', 1);
		#endif

		GetNextToken(pParams);

		if ( T_DICT_BEGIN == pParams->myToken.Type )
			countOpen++;
		else if ( T_DICT_END == pParams->myToken.Type )
			countOpen--;

		goto ricomincia;
	}

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_GSOBJ)
	wprintf(L"gsobjbody -> ");
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_DICT_END, "gsobjbody") )
		return 0;

	return 1;
}

// ************************************************************************************************************************

// widthsarrayobj: T INT LITERAL T INT LITERAL T KW OBJ widthsarrayobjbody T KW ENDOBJ;
int widthsarrayobj(Params *pParams)
{
	if ( T_INT_LITERAL != pParams->myToken.Type )
	{
		snprintf(pParams->szError, 8192, "ERROR widthsarrayobj: expected T_INT_LITERAL; found token no. pParams->myToken.Type.\n");
		myShowErrorMessage(pParams, pParams->szError, 1);
		#if defined(MYDEBUG_PRINT_ALL)
		PrintToken(&(pParams->myToken), '\t', ' ', 1);
		#endif
		return 0;
	}
	pParams->nCurrentParsingObj = pParams->myToken.vInt;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	GetNextToken(pParams);

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif
	if ( !match(pParams, T_INT_LITERAL, "widthsarrayobj") )
		return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif
	if ( !match(pParams, T_KW_OBJ, "widthsarrayobj") )
		return 0;

	if ( !widthsarrayobjbody(pParams) )
		return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif
	if ( !match(pParams, T_KW_ENDOBJ, "widthsarrayobj") )
		return 0;

	return 1;
}

// widthsarrayobjbody: T QOPAREN {T INT LITERAL | T REAL LITERAL} T QCPAREN;
int widthsarrayobjbody(Params *pParams)
{
	int x = 0;
	int n1;
	int n2;
	double dblWidth;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_QOPAREN, "widthsarrayobjbody") )
		return 0;

	if ( pParams->bCurrParsingFontIsCIDFont )
	{
		if ( strncmp(pParams->szExtArraySizeCurrKeyName, "W", 1024) == 0 )
		{
			while ( pParams->myToken.Type == T_INT_LITERAL )
			{
				n1 = pParams->myToken.vInt;

				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
				PrintToken(&(pParams->myToken), ' ', ' ', 1);
				#endif

				GetNextToken(pParams);

				switch ( pParams->myToken.Type )
				{
					case T_QOPAREN:
					{
						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
						PrintToken(&(pParams->myToken), ' ', ' ', 1);
						#endif

						GetNextToken(pParams);

						while ( pParams->myToken.Type == T_INT_LITERAL || pParams->myToken.Type == T_REAL_LITERAL )
						{
							switch ( pParams->myToken.Type )
							{
								case T_INT_LITERAL:
								{
									dblWidth = (double)pParams->myToken.vInt * 0.001;

									if ( pParams->dCurrFontMaxWidth < dblWidth )
										pParams->dCurrFontMaxWidth = dblWidth;

									switch ( n1 )
									{
										case 32:   // space
											pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontSpaceWidth = dblWidth;
											break;
										case 109:  // m
											pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontLmWidth = dblWidth;
											break;
										case 77:   // M
											pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontUmWidth = dblWidth;
											break;
										default:
											break;
									}

									pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[n1] = dblWidth;
									n1++;
								}
								break;
								case T_REAL_LITERAL:
								{
									dblWidth = pParams->myToken.vDouble * 0.001;

									if ( pParams->dCurrFontMaxWidth < dblWidth )
										pParams->dCurrFontMaxWidth = dblWidth;

									switch ( n1 )
									{
										case 32:   // space
											pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontSpaceWidth = dblWidth;
											break;
										case 109:  // m
											pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontLmWidth = dblWidth;
											break;
										case 77:   // M
											pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontUmWidth = dblWidth;
											break;
										default:
											break;
									}

									pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[n1] = dblWidth;
									n1++;
								}
								break;
								default:
								{
									;
								}
								break;
							}

							#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
							PrintToken(&(pParams->myToken), ' ', ' ', 1);
							#endif

							GetNextToken(pParams);
						}

						if ( T_QCPAREN != pParams->myToken.Type )
						{
							snprintf(pParams->szError, 8192, "ERROR widthsarrayobjbody: Expected T_QCPAREN; found TOKEN no. %d instead:\n", pParams->myToken.Type);
							myShowErrorMessage(pParams, pParams->szError, 1);
							#if defined(MYDEBUG_PRINT_ALL)
							PrintToken(&(pParams->myToken), ' ', ' ', 1);
							#endif
							return 0;
						}
					}
					break;
					case T_INT_LITERAL:
					{
						n2 = pParams->myToken.vInt;

						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
						PrintToken(&(pParams->myToken), ' ', ' ', 1);
						#endif

						GetNextToken(pParams);

						switch ( pParams->myToken.Type )
						{
							case T_INT_LITERAL:
							{
								dblWidth = (double)pParams->myToken.vInt * 0.001;

								if ( pParams->dCurrFontMaxWidth < dblWidth )
									pParams->dCurrFontMaxWidth = dblWidth;

								for ( int k = n1; k <= n2; k++ )
								{
									switch ( k )
									{
										case 32:   // space
											pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontSpaceWidth = dblWidth;
											break;
										case 109:  // m
											pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontLmWidth = dblWidth;
											break;
										case 77:   // M
											pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontUmWidth = dblWidth;
											break;
										default:
											break;
									}

									pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[k] = dblWidth;
								}
							}
							break;
							case T_REAL_LITERAL:
							{
								dblWidth = pParams->myToken.vDouble * 0.001;

								if ( pParams->dCurrFontMaxWidth < dblWidth )
									pParams->dCurrFontMaxWidth = dblWidth;

								for ( int k = n1; k <= n2; k++ )
								{
									switch ( k )
									{
										case 32:   // space
											pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontSpaceWidth = dblWidth;
											break;
										case 109:  // m
											pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontLmWidth = dblWidth;
											break;
										case 77:   // M
											pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontUmWidth = dblWidth;
											break;
										default:
											break;
									}

									pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[k] = dblWidth;
								}
							}
							break;
							default:
							{
								snprintf(pParams->szError, 8192, "ERROR widthsarrayobjbody: Expected T_INT_LITERAL or T_QOPAREN; found TOKEN no. %d instead:\n", pParams->myToken.Type);
								myShowErrorMessage(pParams, pParams->szError, 1);
								#if defined(MYDEBUG_PRINT_ALL)
								PrintToken(&(pParams->myToken), ' ', ' ', 1);
								#endif
								return 0;
							}
							break;
						}
					}
					break;
					default:
					{
						snprintf(pParams->szError, 8192, "ERROR widthsarrayobjbody: Expected T_INT_LITERAL or T_QOPAREN; found TOKEN no. %d instead:\n", pParams->myToken.Type);
						myShowErrorMessage(pParams, pParams->szError, 1);
						#if defined(MYDEBUG_PRINT_ALL)
						PrintToken(&(pParams->myToken), ' ', ' ', 1);
						#endif
						return 0;
					}
					break;
				}

				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
				PrintToken(&(pParams->myToken), ' ', ' ', 1);
				#endif

				GetNextToken(pParams);
			}
		}
		else if ( strncmp(pParams->szExtArraySizeCurrKeyName, "W2", 1024) == 0 )
		{
			while ( pParams->myToken.Type == T_INT_LITERAL )
			{
				n1 = pParams->myToken.vInt;

				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
				PrintToken(&(pParams->myToken), ' ', ' ', 1);
				#endif

				GetNextToken(pParams);

				switch ( pParams->myToken.Type )
				{
					case T_QOPAREN:
					{
						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
						PrintToken(&(pParams->myToken), ' ', ' ', 1);
						#endif

						GetNextToken(pParams);

						while ( pParams->myToken.Type == T_INT_LITERAL || pParams->myToken.Type == T_REAL_LITERAL )
						{
							switch ( pParams->myToken.Type )
							{
								case T_INT_LITERAL:
								{
									dblWidth = (double)pParams->myToken.vInt * 0.001;

									if ( pParams->dCurrFontMaxWidth < dblWidth )
										pParams->dCurrFontMaxWidth = dblWidth;

									switch ( n1 )
									{
										case 32:   // space
											pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontSpaceWidth = dblWidth;
											break;
										case 109:  // m
											pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontLmWidth = dblWidth;
											break;
										case 77:   // M
											pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontUmWidth = dblWidth;
											break;
										default:
											break;
									}

									pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[n1] = dblWidth;
									n1++;
								}
								break;
								case T_REAL_LITERAL:
								{
									dblWidth = pParams->myToken.vDouble * 0.001;

									if ( pParams->dCurrFontMaxWidth < dblWidth )
										pParams->dCurrFontMaxWidth = dblWidth;

									switch ( n1 )
									{
										case 32:   // space
											pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontSpaceWidth = dblWidth;
											break;
										case 109:  // m
											pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontLmWidth = dblWidth;
											break;
										case 77:   // M
											pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontUmWidth = dblWidth;
											break;
										default:
											break;
									}

									pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[n1] = dblWidth;
									n1++;
								}
								break;
								default:
								{
									;
								}
								break;
							}

							#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
							PrintToken(&(pParams->myToken), ' ', ' ', 1);
							#endif
							GetNextToken(pParams);
							if ( T_INT_LITERAL != pParams->myToken.Type && T_REAL_LITERAL != pParams->myToken.Type )
							{
								snprintf(pParams->szError, 8192, "ERROR widthsarrayobjbody: Expected NUMBER; found TOKEN no. %d instead:\n", pParams->myToken.Type);
								myShowErrorMessage(pParams, pParams->szError, 1);
								#if defined(MYDEBUG_PRINT_ALL)
								PrintToken(&(pParams->myToken), ' ', ' ', 1);
								#endif
								return 0;
							}
							#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
							PrintToken(&(pParams->myToken), ' ', ' ', 1);
							#endif
							GetNextToken(pParams);
							if ( T_INT_LITERAL != pParams->myToken.Type && T_REAL_LITERAL != pParams->myToken.Type )
							{
								snprintf(pParams->szError, 8192, "ERROR widthsarrayobjbody: Expected NUMBER; found TOKEN no. %d instead:\n", pParams->myToken.Type);
								myShowErrorMessage(pParams, pParams->szError, 1);
								#if defined(MYDEBUG_PRINT_ALL)
								PrintToken(&(pParams->myToken), ' ', ' ', 1);
								#endif
								return 0;
							}
						}

						if ( T_QCPAREN != pParams->myToken.Type )
						{
							snprintf(pParams->szError, 8192, "ERROR widthsarrayobjbody: Expected T_QCPAREN; found TOKEN no. %d instead:\n", pParams->myToken.Type);
							myShowErrorMessage(pParams, pParams->szError, 1);
							#if defined(MYDEBUG_PRINT_ALL)
							PrintToken(&(pParams->myToken), ' ', ' ', 1);
							#endif
							return 0;
						}
					}
					break;
					case T_INT_LITERAL:
					{
						n2 = pParams->myToken.vInt;

						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
						PrintToken(&(pParams->myToken), ' ', ' ', 1);
						#endif

						GetNextToken(pParams);

						switch ( pParams->myToken.Type )
						{
							case T_INT_LITERAL:
							{
								dblWidth = (double)pParams->myToken.vInt * 0.001;

								if ( pParams->dCurrFontMaxWidth < dblWidth )
									pParams->dCurrFontMaxWidth = dblWidth;

								for ( int k = n1; k <= n2; k++ )
								{
									switch ( k )
									{
										case 32:   // space
											pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontSpaceWidth = dblWidth;
											break;
										case 109:  // m
											pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontLmWidth = dblWidth;
											break;
										case 77:   // M
											pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontUmWidth = dblWidth;
											break;
										default:
											break;
									}

									pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[k] = dblWidth;
								}

								#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
								PrintToken(&(pParams->myToken), ' ', ' ', 1);
								#endif
								GetNextToken(pParams);
								if ( T_INT_LITERAL != pParams->myToken.Type && T_REAL_LITERAL != pParams->myToken.Type )
								{
									snprintf(pParams->szError, 8192, "ERROR widthsarrayobjbody: Expected NUMBER; found TOKEN no. %d instead:\n", pParams->myToken.Type);
									myShowErrorMessage(pParams, pParams->szError, 1);
									#if defined(MYDEBUG_PRINT_ALL)
									PrintToken(&(pParams->myToken), ' ', ' ', 1);
									#endif
									return 0;
								}
								#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
								PrintToken(&(pParams->myToken), ' ', ' ', 1);
								#endif
								GetNextToken(pParams);
								if ( T_INT_LITERAL != pParams->myToken.Type && T_REAL_LITERAL != pParams->myToken.Type )
								{
									snprintf(pParams->szError, 8192, "ERROR widthsarrayobjbody: Expected NUMBER; found TOKEN no. %d instead:\n", pParams->myToken.Type);
									myShowErrorMessage(pParams, pParams->szError, 1);
									#if defined(MYDEBUG_PRINT_ALL)
									PrintToken(&(pParams->myToken), ' ', ' ', 1);
									#endif
									return 0;
								}
							}
							break;
							case T_REAL_LITERAL:
							{
								dblWidth = pParams->myToken.vDouble * 0.001;

								if ( pParams->dCurrFontMaxWidth < dblWidth )
									pParams->dCurrFontMaxWidth = dblWidth;

								for ( int k = n1; k <= n2; k++ )
								{
									switch ( k )
									{
										case 32:   // space
											pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontSpaceWidth = dblWidth;
											break;
										case 109:  // m
											pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontLmWidth = dblWidth;
											break;
										case 77:   // M
											pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontUmWidth = dblWidth;
											break;
										default:
											break;
									}

									pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[k] = dblWidth;
								}

								#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
								PrintToken(&(pParams->myToken), ' ', ' ', 1);
								#endif
								GetNextToken(pParams);
								if ( T_INT_LITERAL != pParams->myToken.Type && T_REAL_LITERAL != pParams->myToken.Type )
								{
									snprintf(pParams->szError, 8192, "ERROR widthsarrayobjbody: Expected NUMBER; found TOKEN no. %d instead:\n", pParams->myToken.Type);
									myShowErrorMessage(pParams, pParams->szError, 1);
									#if defined(MYDEBUG_PRINT_ALL)
									PrintToken(&(pParams->myToken), ' ', ' ', 1);
									#endif
									return 0;
								}
								#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
								PrintToken(&(pParams->myToken), ' ', ' ', 1);
								#endif
								GetNextToken(pParams);
								if ( T_INT_LITERAL != pParams->myToken.Type && T_REAL_LITERAL != pParams->myToken.Type )
								{
									snprintf(pParams->szError, 8192, "ERROR widthsarrayobjbody: Expected NUMBER; found TOKEN no. %d instead:\n", pParams->myToken.Type);
									myShowErrorMessage(pParams, pParams->szError, 1);
									#if defined(MYDEBUG_PRINT_ALL)
									PrintToken(&(pParams->myToken), ' ', ' ', 1);
									#endif
									return 0;
								}
							}
							break;
							default:
							{
								snprintf(pParams->szError, 8192, "ERROR widthsarrayobjbody: Expected T_INT_LITERAL or T_QOPAREN; found TOKEN no. %d instead:\n", pParams->myToken.Type);
								myShowErrorMessage(pParams, pParams->szError, 1);
								#if defined(MYDEBUG_PRINT_ALL)
								PrintToken(&(pParams->myToken), ' ', ' ', 1);
								#endif
								return 0;
							}
							break;
						}
					}
					break;
					default:
					{
						snprintf(pParams->szError, 8192, "ERROR widthsarrayobjbody: Expected T_INT_LITERAL or T_QOPAREN; found TOKEN no. %d instead:\n", pParams->myToken.Type);
						myShowErrorMessage(pParams, pParams->szError, 1);
						#if defined(MYDEBUG_PRINT_ALL)
						PrintToken(&(pParams->myToken), ' ', ' ', 1);
						#endif
						return 0;
					}
					break;
				}

				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
				PrintToken(&(pParams->myToken), ' ', ' ', 1);
				#endif

				GetNextToken(pParams);
			}
		}
		else if ( strncmp(pParams->szExtArraySizeCurrKeyName, "DW2", 1024) == 0 )
		{
			if ( T_INT_LITERAL == pParams->myToken.Type )
			{
				//dblWidth = (double)pParams->myToken. vInt;
				//pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->DW2.v = dblWidth;
			}
			else if ( T_REAL_LITERAL == pParams->myToken.Type )
			{
				//dblWidth = pParams->myToken.vDouble;
				//pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->DW2.v = dblWidth;
			}
			else
			{
				snprintf(pParams->szError, 8192, "ERROR widthsarrayobjbody: Expected T_INT_LITERAL or T_REAL_LITERAL; found TOKEN no. %d instead:\n", pParams->myToken.Type);
				myShowErrorMessage(pParams, pParams->szError, 1);
				#if defined(MYDEBUG_PRINT_ALL)
				PrintToken(&(pParams->myToken), ' ', ' ', 1);
				#endif
				return 0;
			}

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			GetNextToken(pParams);

			if ( T_INT_LITERAL == pParams->myToken.Type )
			{
				dblWidth = (double)pParams->myToken.vInt * 0.001;
				pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->DW = dblWidth;
			}
			else if ( T_REAL_LITERAL == pParams->myToken.Type )
			{
				dblWidth = pParams->myToken.vDouble * 0.001;
				pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->DW = dblWidth;
			}
			else
			{
				snprintf(pParams->szError, 8192, "ERROR widthsarrayobjbody: Expected T_INT_LITERAL or T_REAL_LITERAL; found TOKEN no. %d instead:\n", pParams->myToken.Type);
				myShowErrorMessage(pParams, pParams->szError, 1);
				#if defined(MYDEBUG_PRINT_ALL)
				PrintToken(&(pParams->myToken), ' ', ' ', 1);
				#endif
				return 0;
			}
		}

		goto uscita;
	}

	while ( T_QCPAREN != pParams->myToken.Type )
	{
		switch( pParams->myToken.Type )
		{
			case T_INT_LITERAL:
			{
				double dblWidth = (double)pParams->myToken.vInt * 0.001;

				if ( x >= pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->WidthsArraySize )
				{
					snprintf(pParams->szError, 8192, "ERROR widthsarrayobjbody: index %d out of range.\n", x);
					myShowErrorMessage(pParams, pParams->szError, 1);
					#if defined(MYDEBUG_PRINT_ALL)
					PrintToken(&(pParams->myToken), '\t', ' ', 1);
					#endif
					return 0;
				}

				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ_WIDTHS)
				wprintf(L"\twidthsarrayobjbody -> pParams->myObjsTable[%d]->pGlyphsWidths->pWidths[x] = %d\n", pParams->nCurrentParsingFontObjNum, x, pParams->myToken.vInt);
				#endif

				if ( pParams->dCurrFontMaxWidth < dblWidth )
					pParams->dCurrFontMaxWidth = dblWidth;

				switch ( x )
				{
					case 32:   // space
						pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontSpaceWidth = dblWidth;
						break;
					case 109:  // m
						pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontLmWidth = dblWidth;
						break;
					case 77:   // M
						pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontUmWidth = dblWidth;
						break;
					default:
						break;
				}

				pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[x] = dblWidth;
				x++;
			}
			break;
			case T_REAL_LITERAL:
			{
				double dblWidth = pParams->myToken.vDouble * 0.001;

				if ( x >= pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->WidthsArraySize )
				{
					snprintf(pParams->szError, 8192, "ERROR widthsarrayobjbody: index %d out of range.\n", x);
					myShowErrorMessage(pParams, pParams->szError, 1);
					#if defined(MYDEBUG_PRINT_ALL)
					PrintToken(&(pParams->myToken), '\t', ' ', 1);
					#endif
					return 0;
				}

				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ_WIDTHS)
				wprintf(L"\twidthsarrayobjbody -> pParams->myObjsTable[%d]->pGlyphsWidths->pWidths[x] = %f\n", pParams->nCurrentParsingFontObjNum, x, dblWidth);
				#endif

				if ( pParams->dCurrFontMaxWidth < dblWidth )
					pParams->dCurrFontMaxWidth = dblWidth;

				switch ( x )
				{
					case 32:   // space
						pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontSpaceWidth = dblWidth;
						break;
					case 109:  // m
						pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontLmWidth = dblWidth;
						break;
					case 77:   // M
						pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontUmWidth = dblWidth;
						break;
					default:
						break;
				}

				pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[x] = dblWidth;
				x++;
			}
			break;
			default:
			{
				snprintf(pParams->szError, 8192, "ERROR widthsarrayobjbody: expected T_INT_LITERAL or T_REAL_LITERAL; found token no. pParams->myToken.Type.\n");
				myShowErrorMessage(pParams, pParams->szError, 1);
				#if defined(MYDEBUG_PRINT_ALL)
				PrintToken(&(pParams->myToken), '\t', ' ', 1);
				#endif
				return 0;
			}
			break;
		}

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
		PrintToken(&(pParams->myToken), ' ', ' ', 1);
		#endif

		GetNextToken(pParams);
	}

	uscita:

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_QCPAREN, "widthsarrayobjbody") )
		return 0;

	return 1;
}

// ************************************************************************************************************************

// fontdescriptorobj: T INT LITERAL T INT LITERAL T KW OBJ fontdescriptorobjbody T KW ENDOBJ;
int fontdescriptorobj(Params *pParams)
{
	if ( T_INT_LITERAL != pParams->myToken.Type )
	{
		snprintf(pParams->szError, 8192, "ERROR fontdescriptorobj: expected T_INT_LITERAL; found token no. pParams->myToken.Type.\n");
		myShowErrorMessage(pParams, pParams->szError, 1);
		#if defined(MYDEBUG_PRINT_ALL)
		PrintToken(&(pParams->myToken), '\t', ' ', 1);
		#endif
		return 0;
	}
	pParams->nCurrentParsingObj = pParams->myToken.vInt;

	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->MissingWidth = 0.0;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->AvgWidth = 0.0;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->MaxWidth = 0.0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTDESCRIPTOROBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	GetNextToken(pParams);

	//if (!match(pParams, T INT LITERAL, "contentfontobj")
	// return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTDESCRIPTOROBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif
	if ( !match(pParams, T_INT_LITERAL, "fontdescriptorobj") )
		return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTDESCRIPTOROBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_KW_OBJ, "fontdescriptorobj") )
		return 0;

	if ( !fontdescriptorobjbody(pParams) )
		return 0;

	if ( !match(pParams, T_KW_ENDOBJ, "fontdescriptorobj") )
		return 0;

	return 1;
}

// fontdescriptorobjbody: T DICT BEGIN fontdescriptorobjbodydictitems T DICT END;
int fontdescriptorobjbody(Params *pParams)
{
	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTDESCRIPTOROBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_DICT_BEGIN, "fontdescriptorobjbody") )
		return 0;

	if ( !fontdescriptorobjbodydictitems(pParams) )
		return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTDESCRIPTOROBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_DICT_END, "fontdescriptorobjbody") )
		return 0;

	return 1;
}

// fontdescriptorobjbodydictitems: {T NAME fontdescriptorobjkeyvalue};
int fontdescriptorobjbodydictitems(Params *pParams)
{
	while ( pParams->myToken.Type == T_NAME )
	{
		strncpy(pParams->szCurrKeyName, pParams->myToken.vString, strnlen(pParams->myToken.vString, 4096) + 1);

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTDESCRIPTOROBJ)
		PrintToken(&(pParams->myToken), ' ', ' ', 1);
		#endif

		GetNextToken(pParams);

		if ( !fontdescriptorobjkeyvalue(pParams) )
			return 0;
	}

	return 1;
}

//fontdescriptorobjkeyvalue: T INT LITERAL [T INT LITERAL T KW R]
//                       | T_REAL_LITERAL
//                       
//                       
//                       | T_NAME
//                       | fontdescriptorobjkeyarray
//                       | T DICT BEGIN
//                       ;
int fontdescriptorobjkeyvalue(Params *pParams)
{
	int n1 = -1;
	int n2 = -1;

	switch ( pParams->myToken.Type )
	{
		case T_INT_LITERAL:
			n1 = pParams->myToken.vInt;

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTDESCRIPTOROBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			GetNextToken(pParams);

			if ( pParams->myToken.Type == T_INT_LITERAL)
			{
				n2 = pParams->myToken.vInt;

				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTDESCRIPTOROBJ)
				PrintToken(&(pParams->myToken), ' ', ' ', 1);
				#endif

				GetNextToken(pParams);

				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTDESCRIPTOROBJ)
				PrintToken(&(pParams->myToken), ' ', ' ', 1);
				#endif

				if ( !match(pParams, T_KW_R, "fontdescriptorobjkeyvalue") )
					return 0;
			}

			if ( n2 < 0 )
			{
				if ( strncmp(pParams->szCurrKeyName, "MissingWidth", 1024) == 0 )
				{
					pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->MissingWidth = (double)n1 * 0.001;
				}
				else if ( strncmp(pParams->szCurrKeyName, "AvgWidth", 1024) == 0 )
				{
					pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->AvgWidth = (double)n1 * 0.001;
				}
				else if ( strncmp(pParams->szCurrKeyName, "MaxWidth", 1024) == 0 )
				{
					pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->MaxWidth = (double)n1 * 0.001;
				}
			}

			break;
		case T_REAL_LITERAL:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTDESCRIPTOROBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			if ( strncmp(pParams->szCurrKeyName, "MissingWidth", 1024) == 0 )
			{
				pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->MissingWidth = pParams->myToken.vDouble * 0.001;
			}
			else if ( strncmp(pParams->szCurrKeyName, "AvgWidth", 1024) == 0 )
			{
				pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->AvgWidth = pParams->myToken.vDouble * 0.001;
			}
			else if ( strncmp(pParams->szCurrKeyName, "MaxWidth", 1024) == 0 )
			{
				pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->MaxWidth = pParams->myToken.vDouble * 0.001;
			}

			GetNextToken(pParams);
			break;
		case T_STRING_LITERAL:
		case T_STRING_HEXADECIMAL:
		case T_NAME:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTDESCRIPTOROBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			GetNextToken(pParams);

			break;
		case T_QOPAREN:
			if ( !fontdescriptorobjkeyarray(pParams) )
				return 0;
			break;
		case T_DICT_BEGIN:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_PAGETREEOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			GetNextToken(pParams);

			if ( !fontdescriptorobjkeydict(pParams) )
				return 0;

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_PAGETREEOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			if ( !match(pParams, T_DICT_END, "fontdescriptorobjkeyvalue") )
				return 0;
			break;
		default:
			snprintf(pParams->szError, 8192, "ERROR fontdescriptorobjkeyvalue: Expected one of these tokens: T_INT_LITERAL, T_NAME, T_QOPAREN, found TOKEN no. %d instead:\n", pParams->myToken.Type);
			myShowErrorMessage(pParams, pParams->szError, 1);
			#if defined(MYDEBUG_PRINT_ALL)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			return 0;
			break;
	}

	return 1;
}

// fontdescriptorobjkeyarray: T QOPAREN {T INT LITERAL | T REAL LITERAL} T QCPAREN;
int fontdescriptorobjkeyarray(Params *pParams)
{
	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTDESCRIPTOROBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_QOPAREN, "fontdescriptorobjkeyarray") )
	{
		return 0;
	}

	while ( pParams->myToken.Type == T_INT_LITERAL || pParams->myToken.Type == T_REAL_LITERAL )
	{
		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTDESCRIPTOROBJ)
		PrintToken(&(pParams->myToken), ' ', ' ', 1);
		#endif

		GetNextToken(pParams);
	}

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTDESCRIPTOROBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_QCPAREN, "fontdescriptorobjkeyarray") )
	{
		return 0;
	}

	return 1;
}

// fontdescriptorobjkeydict: {T NAME fontdescriptorobjkeyvalue};
int fontdescriptorobjkeydict(Params *pParams)
{
	while ( T_NAME == pParams->myToken.Type )
	{
		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_PAGETREEOBJ)
		PrintToken(&(pParams->myToken), ' ', ' ', 1);
		#endif

		GetNextToken(pParams);

		if ( !fontdescriptorobjkeyvalue(pParams) )
			return 0;
	}

	return 1;
}

// encryptobj: T INT LITERAL T INT LITERAL T KW OBJ encryptobjbody T KW ENDOBJ;
int encryptobj(Params *pParams)
{
	if ( T_INT_LITERAL != pParams->myToken.Type )
	{
		snprintf(pParams->szError, 8192, "ERROR encryptobj: expected T_INT_LITERAL; found token no. pParams->myToken.Type.\n");
		myShowErrorMessage(pParams, pParams->szError, 1);
		#if defined(MYDEBUG_PRINT_ALL)
		PrintToken(&(pParams->myToken), '\t', ' ', 1);
		#endif
		return 0;
	}
	pParams->nCurrentParsingObj = pParams->myToken.vInt;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_ENCRYPT_OBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	pParams->nCurrentObjNum = pParams->myToken.vInt;

	if ( pParams->nObjToParse != pParams->nCurrentObjNum )
	{
		snprintf(pParams->szError, 8192, "ERROR parsing encryptobj: the number %d specified in the trailer does not match the current number -> %d\n", pParams->nObjToParse, pParams->nCurrentObjNum);
		myShowErrorMessage(pParams, pParams->szError, 1);
		return 0;
	}

	GetNextToken(pParams);

	//if (!match(pParams, T INT LITERAL, "encryptobj") )
	// return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_ENCRYPT_OBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_INT_LITERAL, "encryptobj") )
		return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_ENCRYPT_OBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_KW_OBJ, "encryptobj") )
		return 0;

	if ( !encryptobjbody(pParams) )
		return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_ENCRYPT_OBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_KW_ENDOBJ, "encryptobj") )
		return 0;

	return 1;
}

// Returns the numerical value of a hexadecimal number.
static int PdfEncryptHexDigitValue(unsigned char c)
{
    if (c >= '0' && c <= '9')
        return (int)(c - '0');

    if (c >= 'A' && c <= 'F')
        return (int)(c - 'A') + 10;

    if (c >= 'a' && c <= 'f')
        return (int)(c - 'a') + 10;

    return -1;
}

// Recognizes spaces allowed in hexadecimal strings PDF.
static int IsPdfEncryptHexWhitespace(unsigned char c)
{
    return c == 0x00 || c == 0x09 || c == 0x0A ||
           c == 0x0C || c == 0x0D || c == 0x20;
}

// Copy a literal string or convert a hexadecimal string
// in real bytes, without using strlen() on binary data.
static int CopyEncryptTokenToBytes(
    const Token *pToken,
    unsigned char **ppBytes,
    size_t *pBytesLen)
{
    unsigned char *pBytes = NULL;
    size_t i;
    size_t outLen = 0;
    size_t j = 0;

    if (pToken == NULL || ppBytes == NULL || pBytesLen == NULL)
        return 0;

    if (pToken->vStringLen < 0 || pToken->vString == NULL)
        return 0;

    if (pToken->Type == T_STRING_LITERAL)
    {
        outLen = (size_t)pToken->vStringLen;

        pBytes = (unsigned char *)malloc(outLen ? outLen : 1U);
        if (pBytes == NULL)
            return 0;

        if (outLen != 0)
            memcpy(pBytes, pToken->vString, outLen);
    }
    else if (pToken->Type == T_STRING_HEXADECIMAL)
    {
        size_t digits = 0;
        int highNibble = -1;

        // First check the digits and calculate the binary length.
        for (i = 0; i < (size_t)pToken->vStringLen; ++i)
        {
            unsigned char c = (unsigned char)pToken->vString[i];

            if (IsPdfEncryptHexWhitespace(c))
                continue;

            if (PdfEncryptHexDigitValue(c) < 0)
                return 0;

            ++digits;
        }

        // An odd hexadecimal digit is completed with a zero
        // as less significant nibbles, according to the PDF syntax.
        outLen = (digits + 1U) / 2U;

        pBytes = (unsigned char *)malloc(outLen ? outLen : 1U);
        if (pBytes == NULL)
            return 0;

        for (i = 0; i < (size_t)pToken->vStringLen; ++i)
        {
            unsigned char c = (unsigned char)pToken->vString[i];
            int nibble;

            if (IsPdfEncryptHexWhitespace(c))
                continue;

            nibble = PdfEncryptHexDigitValue(c);

            if (highNibble < 0)
            {
                highNibble = nibble;
            }
            else
            {
                pBytes[j++] =
                    (unsigned char)((highNibble << 4) | nibble);

                highNibble = -1;
            }
        }

        if (highNibble >= 0)
            pBytes[j++] = (unsigned char)(highNibble << 4);

        if (j != outLen)
        {
            free(pBytes);
            return 0;
        }
    }
    else
    {
        return 0;
    }

    *ppBytes = pBytes;
    *pBytesLen = outLen;

    return 1;
}

// Record in PdfCryptoParams the value of the current main key.
static int StoreEncryptTopLevelValue(Params *pParams, const char *pszKey)
{
    PdfCryptoParams *cp;
    unsigned char **ppOwned = NULL;
    const unsigned char **ppCrypto = NULL;
    size_t *pCryptoLen = NULL;
    unsigned char *pNewBytes = NULL;
    size_t newLen = 0;

    if (pParams == NULL || pszKey == NULL ||
        pParams->pCryptoParams == NULL)
        return 0;

    cp = pParams->pCryptoParams;

    // These fields belong to the main /Encrypt dictionary.
    if (strcmp(pszKey, "R") == 0 ||
        strcmp(pszKey, "V") == 0 ||
        strcmp(pszKey, "Length") == 0 ||
        strcmp(pszKey, "P") == 0)
    {
        if (pParams->myToken.Type != T_INT_LITERAL)
            goto valore_non_valido;

        if (strcmp(pszKey, "R") == 0)
            cp->R = pParams->myToken.vInt;
        else if (strcmp(pszKey, "V") == 0)
            cp->V = pParams->myToken.vInt;
        else if (strcmp(pszKey, "Length") == 0)
            cp->keyLengthBits = pParams->myToken.vInt;
        else
            cp->P = (int32_t)pParams->myToken.vInt;

        return 1;
    }

    if (strcmp(pszKey, "EncryptMetadata") == 0)
    {
        if (pParams->myToken.Type != T_KW_TRUE &&
            pParams->myToken.Type != T_KW_FALSE)
            goto valore_non_valido;

        cp->encryptMetadata =
            (pParams->myToken.Type == T_KW_TRUE) ? 1 : 0;

        cp->hasEncryptMetadata = 1;
        return 1;
    }

    // Record the selected cryptographic filter for streams.
    if (strcmp(pszKey, "StmF") == 0)
    {
        if (pParams->myToken.Type != T_NAME ||
            pParams->myToken.vString == NULL)
            goto valore_non_valido;

        // Identity indicates that streams should not be deciphered.
        if (strcmp(
                (const char *)pParams->myToken.vString,
                "Identity") == 0)
        {
            cp->streamMethod = PDF_CRYPT_NONE;
        }

        // For a name other than Identity, the /CFM method
        // was recorded during the analysis of the /CF dictionary.
        return 1;
    }

    // Select the correct buffer for binary strings.
    if (strcmp(pszKey, "O") == 0)
    {
        ppOwned = &pParams->pCryptoOwnedO;
        ppCrypto = &cp->pO;
        pCryptoLen = &cp->lenO;
    }
    else if (strcmp(pszKey, "U") == 0)
    {
        ppOwned = &pParams->pCryptoOwnedU;
        ppCrypto = &cp->pU;
        pCryptoLen = &cp->lenU;
    }
    else if (strcmp(pszKey, "OE") == 0)
    {
        ppOwned = &pParams->pCryptoOwnedOE;
        ppCrypto = &cp->pOE;
        pCryptoLen = &cp->lenOE;
    }
    else if (strcmp(pszKey, "UE") == 0)
    {
        ppOwned = &pParams->pCryptoOwnedUE;
        ppCrypto = &cp->pUE;
        pCryptoLen = &cp->lenUE;
    }
    else if (strcmp(pszKey, "Perms") == 0)
    {
        ppOwned = &pParams->pCryptoOwnedPerms;
        ppCrypto = &cp->pPerms;
        pCryptoLen = &cp->lenPerms;
    }

    // The other keys are managed by the parser, but not by this helper.
    if (ppOwned == NULL)
        return 1;

    if (pParams->myToken.Type != T_STRING_LITERAL &&
        pParams->myToken.Type != T_STRING_HEXADECIMAL)
        goto valore_non_valido;

    if (!CopyEncryptTokenToBytes(
            &pParams->myToken, &pNewBytes, &newLen))
        goto valore_non_valido;

    // Replaces the previous copy only after a successful copy.
    free(*ppOwned);

    *ppOwned = pNewBytes;
    *ppCrypto = pNewBytes;
    *pCryptoLen = newLen;

    return 1;

valore_non_valido:
    if (pNewBytes != NULL)
        free(pNewBytes);

    snprintf(
        pParams->szError,
        sizeof(pParams->szError),
        "ParseEncryptObject: invalid value or copy failed for /%s.\n",
        pszKey);

    myShowErrorMessage(pParams, pParams->szError, 1);

    return 0;
}

// encryptobjbody: T DICT BEGIN encryptobjdictitems T DICT END;
int encryptobjbody(Params *pParams)
{
	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_ENCRYPT_OBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_DICT_BEGIN, "encryptobjbody") )
		return 0;

	if ( !encryptobjdictitems(pParams) )
		return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_ENCRYPT_OBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_DICT_END, "encryptobjbody") )
		return 0;

	return 1;
}

// encryptobjdictitems: T NAME encryptobjkeyvalue
//                       { T NAME encryptobjkeyvalue
int encryptobjdictitems(Params *pParams)
{
    char szKey[128];

    while (pParams->myToken.Type == T_NAME)
    {
        if (pParams->myToken.vString == NULL)
            return 0;

        // Copy the name before moving: the lexer reuses the buffer.
        snprintf(
            szKey,
            sizeof(szKey),
            "%s",
            pParams->myToken.vString);

        #if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_ENCRYPT_OBJ)
        PrintToken(&(pParams->myToken), ' ', ' ', 1);
        #endif

        // Consume the key; the current token becomes its value.
        if (!match(pParams, T_NAME, "encryptobjdictitems"))
            return 0;

        // Record the value before encryptobjkeyvalue advance the lexer.
        if (!StoreEncryptTopLevelValue(pParams, szKey))
            return 0;

        if (!encryptobjkeyvalue(pParams))
            return 0;
    }

    return 1;
}

int encryptobjkeyvalue(Params *pParams)
{
	switch( pParams->myToken.Type )
	{
		case T_NAME:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_ENCRYPT_OBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			GetNextToken(pParams);
			break;

		case T_STRING_LITERAL:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_ENCRYPT_OBJ)
			//PrintToken(&(pParams->myToken), ', ', ', 1);
			wprintf(L"\n[DEBUG] T_STRING_LITERAL: ");
			PrintTokenHex(&(pParams->myToken));
			wprintf(L"\n");
			#endif
			GetNextToken(pParams);
			break;

		case T_STRING_HEXADECIMAL:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_ENCRYPT_OBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			GetNextToken(pParams);
			break;

		case T_INT_LITERAL:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_ENCRYPT_OBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			GetNextToken(pParams);
			break;

		case T_KW_FALSE:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_ENCRYPT_OBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			GetNextToken(pParams);
			break;

		case T_KW_TRUE:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_ENCRYPT_OBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			GetNextToken(pParams);
			break;

		case T_DICT_BEGIN:
			if ( !encryptobjkeydict(pParams) )
				return 0;
			//GetNextToken(pParams);
			break;

		default:
			snprintf(pParams->szError, 8192, "Error parsing encryptobjkeyvalue: pParams->myToken.Type = %d\n", pParams->myToken.Type);
			myShowErrorMessage(pParams, pParams->szError, 1);
			#if defined(MYDEBUG_PRINT_ALL)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			return 0;
			break;
	}

	return 1;
}

// encryptobjkeydict: T DICT BEGIN {T NAME encryptobjkeyvalue } T DICT END;
int encryptobjkeydict(Params *pParams)
{
    PdfCryptoParams *cp = NULL;

    if (pParams == NULL)
        return 0;

    cp = pParams->pCryptoParams;

    #if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_ENCRYPT_OBJ)
    PrintToken(&(pParams->myToken), ' ', ' ', 1);
    #endif

    if (!match(pParams, T_DICT_BEGIN, "encryptobjkeydict"))
        return 0;

    // Each element of the dictionary is composed of:
    // T NAME (key) + encryptobjkeyvalue (value).
    while (pParams->myToken.Type == T_NAME)
    {
        int bKeyIsCFM = 0;

        // Stores if the current key is CFM before consuming it.
        if (pParams->myToken.vString != NULL &&
            strcmp((const char *)pParams->myToken.vString, "CFM") == 0)
        {
            bKeyIsCFM = 1;
        }

        #if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_ENCRYPT_OBJ)
        PrintToken(&(pParams->myToken), ' ', ' ', 1);
        #endif

        // Consume the dictionary key.
        if (!match(pParams, T_NAME, "encryptobjkeydict"))
            return 0;

        // After match(), myToken contains the value associated with the key.
        if (bKeyIsCFM)
        {
            const char *pszCFM = NULL;

            if (cp == NULL ||
                pParams->myToken.Type != T_NAME ||
                pParams->myToken.vString == NULL)
            {
                snprintf(
                    pParams->szError,
                    sizeof(pParams->szError),
                    "ParseEncryptObject: invalid value for /CFM.\n");

                myShowErrorMessage(pParams, pParams->szError, 1);
                return 0;
            }

            pszCFM = (const char *)pParams->myToken.vString;

            // Method indicated by crypt filter.
            if (strcmp(pszCFM, "None") == 0)
                cp->streamMethod = PDF_CRYPT_NONE;
            else if (strcmp(pszCFM, "V2") == 0)
                cp->streamMethod = PDF_CRYPT_RC4;
            else if (strcmp(pszCFM, "AESV2") == 0)
                cp->streamMethod = PDF_CRYPT_AESV2;
            else if (strcmp(pszCFM, "AESV3") == 0)
                cp->streamMethod = PDF_CRYPT_AESV3;
            else
            {
                snprintf(
                    pParams->szError,
                    sizeof(pParams->szError),
                    "ParseEncryptObject: unsupported /CFM method: /%s.\n",
                    pszCFM);

                myShowErrorMessage(pParams, pParams->szError, 1);
                return 0;
            }
        }

        // Analyze the value associated with the key.
        if (!encryptobjkeyvalue(pParams))
            return 0;
    }

    #if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_ENCRYPT_OBJ)
    PrintToken(&(pParams->myToken), ' ', ' ', 1);
    #endif

    if (!match(pParams, T_DICT_END, "encryptobjkeydict"))
        return 0;

    return 1;
}

// contentfontobj: T INT LITERAL T INT LITERAL T KW OBJ contentfontobjbody T KW ENDOBJ
int contentfontobj(Params *pParams)
{
	int k = 0;
	char szFontType[128];

	double dblWidth = -1.0;
	int nCurrCharIndex = 0;

	MyPredefinedCMapDef myData1;
	MyPredefinedCMapDef myData2;
	MyPredefinedCMapDef *pmyData1;
	MyPredefinedCMapDef *pmyData2;
	uint32_t myData1Size = 0;
	uint32_t myData2Size = 0;

	double dblCumWidths = 0.0;
	int nCountWidthsGEZero = 0;

	pParams->nCurrentFontSubtype = FONT_SUBTYPE_Unknown;

	pmyData1 = &myData1;
	pmyData2 = &myData2;

	pParams->szExtArraySizeCurrKeyName[0] = '\0';

	pParams->bEncodigArrayAlreadyInit = 0;
	pParams->bCurrentFontHasDirectEncodingArray = 0;
	pParams->nCurrentEncodingObj = 0;
	pParams->nToUnicodeStreamObjRef = 0;
	pParams->szTemp[0] = '\0';

	pParams->nCurrentUseCMapRef = 0;
	pParams->szUseCMap[0] = '\0';

	pParams->nCurrentFontCodeSpacesNum = 0;

	pParams->nCurrFontDescriptorRef = 0;
	pParams->szBaseFont[0] = '\0';

	pParams->szCIDOrdering[0] = '\0';

	pParams->nDescendantFontRef = 0;

	pParams->dCurrFontSpaceWidth = 0.0;
	pParams->dCurrFontSpaceWidthScaled = 0.0;
	pParams->dCurrFontAvgWidth = 0.0;
	pParams->dCurrFontMaxWidth = -1.0;

	pParams->dCurrFontLmWidth = 0.0;
	pParams->dCurrFontLmWidthScaled = 0.0;
	pParams->dCurrFontUmWidth = 0.0;
	pParams->dCurrFontUmWidthScaled = 0.0;

	pParams->bWisPresent = 0;

	for ( k = 0; k < 256; k++ )
		pParams->paCustomizedFont_CharSet[k] = 0;

	if ( T_INT_LITERAL != pParams->myToken.Type )
	{
		snprintf(pParams->szError, 8192, "ERROR contentfontobj: expected T_INT_LITERAL; found token no. pParams->myToken.Type.\n");
		myShowErrorMessage(pParams, pParams->szError, 1);
		#if defined(MYDEBUG_PRINT_ALL)
		PrintToken(&(pParams->myToken), '\t', ' ', 1);
		#endif
		return 0;
	}
	pParams->nCurrentParsingObj = pParams->myToken.vInt;

	pParams->nCurrentParsingFontObjNum = pParams->myToken.vInt;
	
    // Cleaning up the sequences from the previous font
    if (pParams->sequences != NULL)
    {
        for (int s = 0; s < 0x10000; s++)
        {
            if (pParams->sequences[s] != NULL)
            {
                free(pParams->sequences[s]);
                pParams->sequences[s] = NULL;
            }
        }
    }
    else
    {
        pParams->sequences = (wchar_t**)calloc(0x10000, sizeof(wchar_t*));
        if (pParams->sequences == NULL)
        {
            snprintf(pParams->szError, 8192, "ERROR contentfontobj: calloc failed for pParams->sequences.\n");
            myShowErrorMessage(pParams, pParams->szError, 1);
            return 0;
        }
    }

	if ( NULL != pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths )
	{
		if ( NULL != pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths )
		{
			free(pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths);
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths = NULL;
		}

		free(pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths);
		pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths = NULL;
	}

	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths = (GlyphsWidths*)malloc(sizeof(GlyphsWidths));
	if ( NULL == pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths )
	{
		snprintf(pParams->szError, 8192, "ERROR contentfontobj: malloc failed for pParams->myObjsTable[%d]->pGlyphsWidths.\n", pParams->nCurrentParsingFontObjNum);
		myShowErrorMessage(pParams, pParams->szError, 1);
		wprintf(L"ERROR contentfontobj: malloc failed for pParams->myObjsTable[%d]->pGlyphsWidths.\n", pParams->nCurrentParsingFontObjNum);
		return 0;
	}
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths = NULL;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->WidthsArraySize = 0;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->WidthsPhysSize = 0;

	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->FirstChar = -1;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->LastChar = -1;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->MissingWidth = 0.0;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->AvgWidth = 0.0;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->MaxWidth = 0.0;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontSpaceWidth = -1.0;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontLmWidth = 0.0;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontUmWidth = 0.0;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->WritingMode = WRITING_MODE_HORIZONTAL;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->DW = 1.0; // PDF default (1000/1000); Type0 fonts reset it

	pParams->nCurrFontWritingMode = WRITING_MODE_HORIZONTAL;

	pParams->nCurrentParsingFontWidthsArrayRef = 0;

	pParams->bFontWidthsArrayState = 0;

	pParams->nCurrentBaseFont = BASEFONT_NoPredef;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	GetNextToken(pParams);

	//if (!match(pParams, T INT LITERAL, "contentfontobj")
	// return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif
	if ( !match(pParams, T_INT_LITERAL, "contentfontobj") )
		return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_KW_OBJ, "contentfontobj") )
		return 0;

	if ( !contentfontobjbody(pParams) )
		return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_KW_ENDOBJ, "contentfontobj") )
		return 0;

	pParams->bHasCodeSpaceTwoByte = 0;
	pParams->bHasCodeSpaceOneByte = 1;

	switch ( pParams->nCurrentFontSubtype )
	{
		case FONT_SUBTYPE_Type0:
			strncpy(szFontType, "Type0", 6);
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ) || defined(MYDEBUG_PRINT_ON_ManageContent_PrintStrings_HEXADECIMAL)
			wprintf(L"\n\n***** FONT Type0 ***** <<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<\n");
			#endif
			break;
		case FONT_SUBTYPE_Type1:
			strncpy(szFontType, "Type1", 6);
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ) || defined(MYDEBUG_PRINT_ON_ManageContent_PrintStrings_HEXADECIMAL)
			wprintf(L"\n\n***** FONT Type1 ***** <<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<\n");
			#endif
			break;
		case FONT_SUBTYPE_MMType1:
			strncpy(szFontType, "MMType1", 8);
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ) || defined(MYDEBUG_PRINT_ON_ManageContent_PrintStrings_HEXADECIMAL)
			wprintf(L"\n\n***** FONT MMType1 ***** <<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<\n");
			#endif
			break;
		case FONT_SUBTYPE_Type3:
			strncpy(szFontType, "Type3", 6);
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ) || defined(MYDEBUG_PRINT_ON_ManageContent_PrintStrings_HEXADECIMAL)
			wprintf(L"\n\n***** FONT Type3 *****\n <<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<\n");
			#endif
			break;
		case FONT_SUBTYPE_TrueType:
			strncpy(szFontType, "TrueType", 9);
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ) || defined(MYDEBUG_PRINT_ON_ManageContent_PrintStrings_HEXADECIMAL)
			wprintf(L"\n\n***** FONT TrueType ***** <<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<\n");
			#endif
			break;
		case FONT_SUBTYPE_CIDFontType0:
			strncpy(szFontType, "CIDFontType0", 13);
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ) || defined(MYDEBUG_PRINT_ON_ManageContent_PrintStrings_HEXADECIMAL)
			wprintf(L"\n\n***** FONT CIDFontType0 ***** <<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<\n");
			#endif
			break;
		case FONT_SUBTYPE_CIDFontType2:
			strncpy(szFontType, "CIDFontType2", 13);
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ) || defined(MYDEBUG_PRINT_ON_ManageContent_PrintStrings_HEXADECIMAL)
			wprintf(L"\n\n***** FONT CIDFontType2 ***** <<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<\n");
			#endif
			break;
		default:
			szFontType[0] = '\0';
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ) || defined(MYDEBUG_PRINT_ON_ManageContent_PrintStrings_HEXADECIMAL)
			wprintf(L"\n\n***** EHI!!! UNKNOWN FONT ***** <<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<\n");
			#endif
			break;
	}

	if ( FONT_SUBTYPE_Type0 == pParams->nCurrentFontSubtype && pParams->nToUnicodeStreamObjRef <= 0 )
	{
		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
		wprintf(L"\t***** 1 pParams->nToUnicodeStreamObjRef = %d, pParams->nCurrentUseCMapRef = %d *****\n", pParams->nToUnicodeStreamObjRef, pParams->nCurrentUseCMapRef);
		#endif

		if ( pParams->nCurrentEncodingObj > 0 )
		{
			for ( int i = 0; i < pParams->dimCustomizedFont_CharSet; i++ )
				pParams->paCustomizedFont_CharSet[i] = pParams->pArrayUnicode[i];

			for ( int j = pParams->dimCustomizedFont_CharSet; j < 0xFFFF; j++ )
				pParams->paCustomizedFont_CharSet[j] = 0xFFFD;

			pParams->pCurrentEncodingArray = &(pParams->paCustomizedFont_CharSet[0]);

			if ( pParams->nCurrentUseCMapRef > 0 )
			{
				pParams->bEncodigArrayAlreadyInit = 0;

				pParams->bStreamType = STREAM_TYPE_CMAP;
				if ( !ParseCMapObject(pParams, pParams->nCurrentUseCMapRef) )
					return 0;

				pParams->bEncodigArrayAlreadyInit = 1;
			}
			else if ( pParams->szUseCMap[0] != '\0' )   // 
			{
				// Identity-H Identity-V
				if ( strncmp(pParams->szUseCMap, "Identity-H", strnlen(pParams->szUseCMap, 4096) + 1) == 0 )
				{
					pParams->pCurrentEncodingArray = &(pParams->pArrayUnicode[0]);

					pParams->bHasCodeSpaceOneByte = 0;
					pParams->bHasCodeSpaceTwoByte = 1;

					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
					wprintf(L"\t***** USECMAP DEFAULT 0 -> '%s'. OK! *****\n\n", pParams->szUseCMap);
					#endif

					goto uscita;
					//return 1;
				}
				else if ( strncmp(pParams->szUseCMap, "Identity-V", strnlen(pParams->szUseCMap, 4096) + 1) == 0 )
				{
					pParams->pCurrentEncodingArray = &(pParams->pArrayUnicode[0]);

					pParams->bHasCodeSpaceOneByte = 0;
					pParams->bHasCodeSpaceTwoByte = 1;

					pParams->nCurrFontWritingMode = WRITING_MODE_VERTICAL;

					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
					wprintf(L"\t***** USECMAP DEFAULT 0 -> '%s'. OK! *****\n\n", pParams->szUseCMap);
					#endif

					goto uscita;
					//return 1;
				}
				else
				{
					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
					wprintf(L"\t***** USECMAP DEFAULT 1 -> '%s' *****\n\n", pParams->szUseCMap);
					#endif

					pParams->pCurrentEncodingArray = &(pParams->paCustomizedFont_CharSet[0]);

					myData1.szUseCMap[0] = '\0';
					myData1.pszDecodedStream = NULL;
					myData1.DecodedStreamSize = 0;

					myData2.szUseCMap[0] = '\0';
					myData2.pszDecodedStream = NULL;
					myData2.DecodedStreamSize = 0;

					pmyData1 = &myData1;
					pmyData2 = &myData2;

					if ( !pParams->bCMapHTInitialized ) { if ( !InitCMapHT(pParams) ) return 0; pParams->bCMapHTInitialized = 1; }
					if ( !pParams->bCMapHTInitialized ) { if ( !InitCMapHT(pParams) ) return 0; pParams->bCMapHTInitialized = 1; }
				if ( genhtFind(&(pParams->myCMapHT), pParams->szUseCMap, sizeof(pParams->szUseCMap), (void**)&pmyData1, &myData1Size ) >= 0 )
					{
						pParams->bEncodigArrayAlreadyInit = 0;
						pParams->bStreamType = STREAM_TYPE_CMAP;

						if ( '\0' != myData1.szUseCMap[0] )
						{
							if ( genhtFind(&(pParams->myCMapHT), myData1.szUseCMap, sizeof(myData1.szUseCMap), (void**)&pmyData2, &myData2Size ) >= 0 )
							{
								if ( !ParseCMapStream(pParams, 1000000, myData2.pszDecodedStream, myData2.DecodedStreamSize ) )
									return 0;
								pParams->bEncodigArrayAlreadyInit = 1;
							}
							#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
							else
							{
								wprintf(L"\t***** PREDEFINED CMAP 2 -> '%s', NOT FOUND!!! *****\n\n", myData1.szUseCMap);
							}
							#endif
						}

						if ( !ParseCMapStream(pParams, 1000000, myData1.pszDecodedStream, myData1.DecodedStreamSize ) )
							return 0;
						pParams->bEncodigArrayAlreadyInit = 1;
					}
					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
					else
					{
						wprintf(L"\t***** PREDEFINED CMAP 1 -> '%s', NOT FOUND!!! *****\n\n", pParams->szUseCMap);
					}
					#endif
				}
			}

			pParams->bStreamType = STREAM_TYPE_CMAP;
			if ( !ParseCMapObject(pParams, pParams->nCurrentEncodingObj) )
				return 0;

			pParams->pCurrentEncodingArray = &(pParams->paCustomizedFont_CharSet[0]);
		}
		else
		{
			pParams->pCurrentEncodingArray = &(pParams->paCustomizedFont_CharSet[0]);

			// Identity-H Identity-V
			if ( strncmp(pParams->szTemp, "Identity-H", strnlen(pParams->szTemp, 4096) + 1) == 0 )
			{
				pParams->pCurrentEncodingArray = &(pParams->pArrayUnicode[0]);

				pParams->bHasCodeSpaceOneByte = 0;
				pParams->bHasCodeSpaceTwoByte = 1;

				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
				wprintf(L"\t***** USECMAP USECMAP DEFAULT -> '%s'. OK! *****\n\n", pParams->szTemp);
				#endif
				goto uscita;
				//return 1;
			}
			else if ( strncmp(pParams->szTemp, "Identity-V", strnlen(pParams->szTemp, 4096) + 1) == 0 )
			{
				pParams->pCurrentEncodingArray = &(pParams->pArrayUnicode[0]);

				pParams->bHasCodeSpaceOneByte = 0;
				pParams->bHasCodeSpaceTwoByte = 1;

				pParams->nCurrFontWritingMode = WRITING_MODE_VERTICAL;

				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
				wprintf(L"\t***** USECMAP USECMAP DEFAULT -> '%s'. OK! *****\n\n", pParams->szTemp);
				#endif
				goto uscita;
				//return 1;
			}
			else
			{
				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
				wprintf(L"\t***** USECMAP DEFAULT 2 -> '%s' *****\n\n", pParams->szTemp);
				#endif

				pParams->pCurrentEncodingArray = &(pParams->paCustomizedFont_CharSet[0]);

				myData1.szUseCMap[0] = '\0';
				myData1.pszDecodedStream = NULL;
				myData1.DecodedStreamSize = 0;

				myData2.szUseCMap[0] = '\0';
				myData2.pszDecodedStream = NULL;
				myData2.DecodedStreamSize = 0;

				if ( !pParams->bCMapHTInitialized ) { if ( !InitCMapHT(pParams) ) return 0; pParams->bCMapHTInitialized = 1; }
				if ( genhtFind(&(pParams->myCMapHT), pParams->szTemp, sizeof(pParams->szTemp), (void**)&pmyData1, &myData1Size ) >= 0 )
				{
					pParams->bEncodigArrayAlreadyInit = 0;
					pParams->bStreamType = STREAM_TYPE_CMAP;

					if ( '\0' != myData1.szUseCMap[0] )
					{
						if ( genhtFind(&(pParams->myCMapHT), myData1.szUseCMap, sizeof(myData1.szUseCMap), (void**)&pmyData2, &myData2Size ) >= 0 )
						{
							if ( !ParseCMapStream(pParams, 1000000, myData2.pszDecodedStream, myData2.DecodedStreamSize ) )
								return 0;
							pParams->bEncodigArrayAlreadyInit = 1;
						}
						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
						else
						{
							wprintf(L"\t***** PREDEFINED CMAP 2 -> '%s', NOT FOUND!!! *****\n\n", myData1.szUseCMap);
						}
						#endif
					}

					if ( !ParseCMapStream(pParams, 1000000, myData1.pszDecodedStream, myData1.DecodedStreamSize ) )
						return 0;
					pParams->bEncodigArrayAlreadyInit = 1;
				}
				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
				else
				{
					wprintf(L"\t***** PREDEFINED CMAP 1 -> '%s', NOT FOUND!!! *****\n\n", pParams->szTemp);
				}
				#endif
			}
		}

		goto uscita;
		//return 1;
	}
	
    if ( pParams->nToUnicodeStreamObjRef > 0 )
    {
        wmemset(pParams->paCustomizedFont_CharSet, 0xFFFD, 0x10000);
        
		pParams->pCurrentEncodingArray = &(pParams->paCustomizedFont_CharSet[0]);

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
		wprintf(L"\t***** 2 pParams->nToUnicodeStreamObjRef = %d, pParams->nCurrentUseCMapRef = %d *****\n", pParams->nToUnicodeStreamObjRef, pParams->nCurrentUseCMapRef);
		#endif

		if ( pParams->nCurrentEncodingObj > 0 )
		{
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
			wprintf(L"\t***** 2 pParams->nCurrentEncodingObj = %d *****\n\n", pParams->nCurrentEncodingObj);
			#endif

			if ( FONT_SUBTYPE_Type0 != pParams->nCurrentFontSubtype )
				ParseEncodingObject(pParams, pParams->nCurrentEncodingObj);
		}

		if ( pParams->nCurrentUseCMapRef > 0 )
		{
			pParams->bEncodigArrayAlreadyInit = 0;

			pParams->bStreamType = STREAM_TYPE_TOUNICODE;
			if ( !ParseCMapObject(pParams, pParams->nCurrentUseCMapRef) )
				return 0;

			pParams->bEncodigArrayAlreadyInit = 1;
		}
		else if ( pParams->szUseCMap[0] != '\0' )
		{
			// Identity-H Identity-V
			if ( strncmp(pParams->szUseCMap, "Identity-H", strnlen(pParams->szUseCMap, 4096) + 1) == 0 )
			{
				pParams->pCurrentEncodingArray = &(pParams->pArrayUnicode[0]);

				pParams->bHasCodeSpaceOneByte = 0;
				pParams->bHasCodeSpaceTwoByte = 1;

				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
				wprintf(L"\t***** USECMAP TOUNICODE DEFAULT -> '%s'. OK! *****\n\n", pParams->szUseCMap);
				#endif

				goto uscita;
				//return 1;
			}
			else if ( strncmp(pParams->szUseCMap, "Identity-V", strnlen(pParams->szUseCMap, 4096) + 1) == 0 )
			{
				pParams->pCurrentEncodingArray = &(pParams->pArrayUnicode[0]);

				pParams->bHasCodeSpaceOneByte = 0;
				pParams->bHasCodeSpaceTwoByte = 1;

				pParams->nCurrFontWritingMode = WRITING_MODE_VERTICAL;

				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
				wprintf(L"\t***** USECMAP TOUNICODE DEFAULT -> '%s'. OK! *****\n\n", pParams->szUseCMap);
				#endif

				goto uscita;
				//return 1;
			}
			else
			{
				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
				wprintf(L"\t***** USECMAP TOUNICODE DEFAULT -> '%s' *****\n\n", pParams->szUseCMap);
				#endif

				pParams->pCurrentEncodingArray = &(pParams->paCustomizedFont_CharSet[0]);

				myData1.szUseCMap[0] = '\0';
				myData1.pszDecodedStream = NULL;
				myData1.DecodedStreamSize = 0;

				myData2.szUseCMap[0] = '\0';
				myData2.pszDecodedStream = NULL;
				myData2.DecodedStreamSize = 0;

				if ( genhtFind(&(pParams->myCMapHT), pParams->szUseCMap, sizeof(pParams->szUseCMap), (void**)&pmyData1, &myData1Size ) >= 0 )
				{
					pParams->bEncodigArrayAlreadyInit = 0;
					pParams->bStreamType = STREAM_TYPE_CMAP;

					if ( '\0' != myData1.szUseCMap[0] )
					{
						if ( genhtFind(&(pParams->myCMapHT), myData1.szUseCMap, sizeof(myData1.szUseCMap), (void**)&pmyData2, &myData2Size ) >= 0 )
						{
							if ( !ParseCMapStream(pParams, 1000000, myData2.pszDecodedStream, myData2.DecodedStreamSize ) )
								return 0;
							pParams->bEncodigArrayAlreadyInit = 1;
						}
						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
						else
						{
							wprintf(L"\t***** PREDEFINED TOUNICODE CMAP 2 -> '%s', NOT FOUND!!! *****\n\n", myData1.szUseCMap);
						}
						#endif
					}

					if ( !ParseCMapStream(pParams, 1000000, myData1.pszDecodedStream, myData1.DecodedStreamSize ) )
						return 0;
					pParams->bEncodigArrayAlreadyInit = 1;
				}
				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
				else
				{
					wprintf(L"\t***** PREDEFINED TOUNICODE CMAP 1 -> '%s', NOT FOUND!!! *****\n\n", pParams->szUseCMap);
				}
				#endif
			}
		}

		pParams->bStreamType = STREAM_TYPE_TOUNICODE;
		if ( !ParseCMapObject(pParams, pParams->nToUnicodeStreamObjRef) )
			return 0;

		pParams->pCurrentEncodingArray = &(pParams->paCustomizedFont_CharSet[0]);
	}
	else if ( pParams->nCurrentEncodingObj > 0 )
	{
		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
		wprintf(L"\t***** pParams->nCurrentEncodingObj = %d *****\n\n", pParams->nCurrentEncodingObj);
		#endif

		if ( !ParseEncodingObject(pParams, pParams->nCurrentEncodingObj) )
			return 0;
	}
	else if ( pParams->bCurrentFontHasDirectEncodingArray )
	{
		int k;

		// MacRomanEncoding, MacExpertEncoding, or WinAnsiEncoding
		if ( strncmp(pParams->szTemp, "WinAnsiEncoding", strnlen(pParams->szTemp, 4096) + 1) == 0 )
		{
			for ( k = 0; k < 256; k++ )
			{
				if ( pParams->paCustomizedFont_CharSet[k] == 0 )
				{
					pParams->paCustomizedFont_CharSet[k] = pParams->aWIN_CharSet[k];
				}
			}

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
			wprintf(L"\t***** FONT 'WinAnsiEncoding'. OK! *****\n\n");
			#endif
		}
		else if ( strncmp(pParams->szTemp, "MacRomanEncoding", strnlen(pParams->szTemp, 4096) + 1) == 0 )
		{
			for ( k = 0; k < 256; k++ )
			{
				if ( pParams->paCustomizedFont_CharSet[k] == 0 )
					pParams->paCustomizedFont_CharSet[k] = pParams->aMAC_CharSet[k];
			}

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
			wprintf(L"\t***** FONT 'MacRomanEncoding'. OK! *****\n\n");
			#endif
		}
		else if ( strncmp(pParams->szTemp, "MacExpertEncoding", strnlen(pParams->szTemp, 4096) + 1) == 0 )
		{
			for ( k = 0; k < 256; k++ )
			{
				if ( pParams->paCustomizedFont_CharSet[k] == 0 )
					pParams->paCustomizedFont_CharSet[k] = pParams->aMACEXP_CharSet[k];
			}

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
			wprintf(L"\t***** FONT 'MacExpertEncoding'. OK! *****\n\n");
			#endif
		}
		else
		{
			for ( k = 0; k < 256; k++ )
			{
				if ( pParams->paCustomizedFont_CharSet[k] == 0 )
					pParams->paCustomizedFont_CharSet[k] = pParams->aSTD_CharSet[k];
			}

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
			wprintf(L"\t***** FONT 'PDF STANDARD'. OK! *****\n\n");
			#endif
		}

		pParams->pCurrentEncodingArray = &(pParams->paCustomizedFont_CharSet[0]);
	}
	else
	{

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
		wprintf(L"\tcontentfontobj ENCODING -> '%s'\n", pParams->szTemp);
		#endif

		// MacRomanEncoding, MacExpertEncoding, or WinAnsiEncoding
		if ( strncmp(pParams->szTemp, "WinAnsiEncoding", 16) == 0 )
		{
			pParams->pCurrentEncodingArray = &(pParams->aWIN_CharSet[0]);

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
			wprintf(L"\t***** FONT 'WinAnsiEncoding'. OK! *****\n\n");
			#endif
		}
		else if ( strncmp(pParams->szTemp, "MacRomanEncoding", 17) == 0 )
		{
			pParams->pCurrentEncodingArray = &(pParams->aMAC_CharSet[0]);

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
			wprintf(L"\t***** FONT 'MacRomanEncoding'. OK! *****\n\n");
			#endif
		}
		else if ( strncmp(pParams->szTemp, "MacExpertEncoding", 18) == 0 )
		{
			pParams->pCurrentEncodingArray = &(pParams->aMACEXP_CharSet[0]);

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
			wprintf(L"\t***** FONT 'MacExpertEncoding'. OK! *****\n\n");
			#endif
		}
		else
		{
			if ( pParams->nCurrentFontSubtype == FONT_SUBTYPE_TrueType )
			{
				pParams->pCurrentEncodingArray = &(pParams->aWIN_CharSet[0]);

				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
				wprintf(L"\t***** FONT 'TrueType senza Encoding -> WinAnsiEncoding'. OK! *****\n\n");
				#endif
			}
			else
			{
				pParams->pCurrentEncodingArray = &(pParams->aSTD_CharSet[0]);

				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
				wprintf(L"\t***** FONT 'PDF STANDARD'. OK! *****\n\n");
				#endif
			}
		}
	}

uscita:

	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->WritingMode = pParams->nCurrFontWritingMode;

	if ( FONT_SUBTYPE_Type0 != pParams->nCurrentFontSubtype )
	{
		if ( pParams->nCurrentBaseFont >= 1 && pParams->nCurrentBaseFont <= 14 )
		{
			pParams->pCurrentEncodingArray = &(pParams->aSTD_CharSet[0]);

			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->FirstChar = 0;

			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->LastChar = 255;
		}

		pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->WidthsArraySize = pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->LastChar - pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->FirstChar + 1;

		if ( pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->WidthsArraySize <= 0 )
		{
			snprintf(pParams->szError, 8192, "ERROR contentfontobj: WidthsArraySize = %d -> pParams->myObjsTable[%d]->pGlyphsWidths->FirstChar = %d; pParams->myObjsTable[%d]->pGlyphsWidths->LastChar = %d.\n", pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->WidthsArraySize, pParams->nCurrentParsingFontObjNum, pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->FirstChar, pParams->nCurrentParsingFontObjNum, pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->LastChar);
			myShowErrorMessage(pParams, pParams->szError, 1);
			return 0;
		}

		pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths = (double*)malloc(sizeof(double) * pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->WidthsArraySize);
		pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->WidthsPhysSize = pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->WidthsArraySize;
		if ( NULL == pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths )
		{
			snprintf(pParams->szError, 8192, "ERROR contentfontobj: malloc failed for pParams->myObjsTable[%d]->pGlyphsWidths->pWidths.\n", pParams->nCurrentParsingFontObjNum);
			myShowErrorMessage(pParams, pParams->szError, 1);
			wprintf(L"ERROR contentfontobj: malloc failed for pParams->myObjsTable[%d]->pGlyphsWidths->pWidths.\n", pParams->nCurrentParsingFontObjNum);
			return 0;
		}

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ_WIDTHS)
		wprintf(L"\tpParams->myObjsTable[%d]->pGlyphsWidths->WidthsArraySize = %d\n", pParams->nCurrentParsingFontObjNum, pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->WidthsArraySize);
		#endif

		pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->MissingWidth = 0.0;
		pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->AvgWidth = 0.0;
		pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->MaxWidth = 0.0;

		if ( pParams->nCurrFontDescriptorRef > 0 )
			ParseFontDescriptorObject(pParams, pParams->nCurrFontDescriptorRef);

		for ( int k = 0; k < pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->WidthsArraySize; k++ )
		{
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[k] = -1.0;
		}

		if ( pParams->nCurrentParsingFontWidthsArrayRef > 0 )
		{
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ_WIDTHS)
			wchar_t cTemp;
			#endif

			if ( !ParseFontWidthsArray(pParams, pParams->nCurrentParsingFontWidthsArrayRef) )
			{
				free(pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths);
				pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths = NULL;
				return 0;
			}

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ_WIDTHS)
			for ( int k = 0; k < pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->WidthsArraySize; k++ )
			{
				wprintf(L"\tcontentfontobj -> STACK POP(nCurrCharIndex = %d) -> pParams->myObjsTable[%d]->pGlyphsWidths->pWidths[%d] = %f\n", nCurrCharIndex, pParams->nCurrentParsingFontObjNum, nCurrCharIndex, pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[nCurrCharIndex]);
				cTemp = pParams->pCurrentEncodingArray[k + pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->FirstChar];
				if ( (cTemp >= 32 && cTemp <= 126) || (cTemp >= 128 && cTemp != 129 && cTemp != 141 && cTemp != 143 && cTemp != 144 && cTemp != 157 && cTemp != 160 && cTemp != 173) )
				{
					wprintf(L"\tc = '%lc'(%d) -> Width = %f\n", cTemp, cTemp, dblWidth);
				}
				else
				{
					wprintf(L"\tc = '<%X>'(%d) -> Width = %f\n", cTemp, cTemp, dblWidth);
				}
			}
			#endif
		}
		else
		{
			if ( BASEFONT_NoPredef == pParams->nCurrentBaseFont )
			{
				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ_WIDTHS)
				wchar_t cTemp;
				#endif

				nCurrCharIndex = pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->LastChar;
				nCurrCharIndex -= pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->FirstChar;

				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ_WIDTHS)
				wprintf(L"\tcontentfontobj -> FirstChar = %d; LastChar = %d; nCurrCharIndex = %d\n", pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->FirstChar, pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->LastChar, nCurrCharIndex);
				#endif

				while ( mynumstacklist_Pop(&(pParams->myCurrFontWidthsStack), &dblWidth) )
				{
					pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[nCurrCharIndex] = dblWidth;

					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ_WIDTHS)
					wprintf(L"\tcontentfontobj -> STACK POP(nCurrCharIndex = %d) -> pParams->myObjsTable[%d]->pGlyphsWidths->pWidths[%d] = %f\n", nCurrCharIndex, pParams->nCurrentParsingFontObjNum, nCurrCharIndex, pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[nCurrCharIndex]);
					cTemp = pParams->pCurrentEncodingArray[nCurrCharIndex + pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->FirstChar];
					if ( (cTemp >= 32 && cTemp <= 126) || (cTemp >= 128 && cTemp != 129 && cTemp != 141 && cTemp != 143 && cTemp != 144 && cTemp != 157 && cTemp != 160 && cTemp != 173) )
					{
						wprintf(L"\tc = '%lc'(%d) -> Width = %f\n", cTemp, cTemp, dblWidth);
					}
					else
					{
						wprintf(L"\tc = '<%X>'(%d) -> Width = %f\n", cTemp, cTemp, dblWidth);
					}
					#endif

					switch ( pParams->pCurrentEncodingArray[nCurrCharIndex + pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->FirstChar] )
					{
						case L' ':
							pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontSpaceWidth = dblWidth;
							break;
						case L'm':
							pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontLmWidth = dblWidth;
							break;
						case L'M':
							pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontUmWidth = dblWidth;
							break;
						default:
							break;
					}

					nCurrCharIndex--;
				}
			}
			else
			{
				setPredefFontsWidthsArray(pParams);

				nCurrCharIndex = pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->LastChar;
				nCurrCharIndex -= pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->FirstChar;

				while ( nCurrCharIndex >= 0 )
				{
					dblWidth = pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[nCurrCharIndex];

					if ( pParams->dCurrFontMaxWidth < dblWidth )
						pParams->dCurrFontMaxWidth = dblWidth;

					nCurrCharIndex--;
				}
			}
		}

		dblCumWidths = 0.0;
		nCountWidthsGEZero = 0;
		for ( int k = 0; k < pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->WidthsArraySize; k++ )
		{
			if ( pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[k] == 0.0 )
				pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[k] = pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->MissingWidth;

			if ( pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[k] >= 0.0 )
			{
				dblCumWidths += (pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[k]);
				nCountWidthsGEZero++;
			}
		}
		if ( nCountWidthsGEZero <= 0 )
			nCountWidthsGEZero = 1;
		
		pParams->dCurrFontAvgWidth = dblCumWidths / nCountWidthsGEZero;

		if ( pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->AvgWidth <= 0.0 )
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->AvgWidth = pParams->dCurrFontAvgWidth;

		if ( pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->MaxWidth <= 0.0 )
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->MaxWidth = pParams->dCurrFontMaxWidth;
	}
	else
	{
		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ_WIDTHS)
		wchar_t cTemp;
		#endif

		if ( 0 == pParams->nDescendantFontRef )
		{
			snprintf(pParams->szError, 8192, "ERROR contentfontobj: pParams->nDescendantFontRef = 0 for Type0 Font.\n");
			myShowErrorMessage(pParams, pParams->szError, 1);
			return 0;
		}

		pParams->bCurrParsingFontIsCIDFont = 1;

		if ( WRITING_MODE_HORIZONTAL == pParams->nCurrFontWritingMode )
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->DW = 1.0;
		else
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->DW = -1.0;

		if ( !ParseCIDFontObject(pParams, pParams->nDescendantFontRef) )
			return 0;

		if ( pParams->bCidFontArrayInsteadDict )
		{
			if ( !ParseCIDFontObject(pParams, pParams->nDescendantFontRef) )
				return 0;
		}

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ_WIDTHS)
		for ( int k = 0; k < pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->WidthsArraySize; k++ )
		{
			wprintf(L"\tcontentfontobj -> STACK POP(nCurrCharIndex = %d) -> pParams->myObjsTable[%d]->pGlyphsWidths->pWidths[%d] = %f\n", nCurrCharIndex, pParams->nCurrentParsingFontObjNum, nCurrCharIndex, pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[nCurrCharIndex]);
			cTemp = pParams->pCurrentEncodingArray[k + pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->FirstChar];
			if ( (cTemp >= 32 && cTemp <= 126) || (cTemp >= 128 && cTemp != 129 && cTemp != 141 && cTemp != 143 && cTemp != 144 && cTemp != 157 && cTemp != 160 && cTemp != 173) )
			{
				wprintf(L"\tc = '%lc'(%d) -> Width = %f\n", cTemp, cTemp, dblWidth);
			}
			else
			{
				wprintf(L"\tc = '<%X>'(%d) -> Width = %f\n", cTemp, cTemp, dblWidth);
			}
			if ( k >= 256 )
				break;
		}
		#endif
	}

	if ( pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontSpaceWidth < 0.0 )
	{
		pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontSpaceWidth = 0.0;

		pParams->bCurrFontSpaceWidthIsZero = 1;

		if ( pParams->bCurrParsingFontIsCIDFont && !(pParams->bWisPresent) )
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontSpaceWidth = pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->DW;
	}
	else
	{
		pParams->bCurrFontSpaceWidthIsZero = 0;
	}

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ_WIDTHS)
	wprintf(L"\tcontentfontobj -> pParams->myObjsTable[%d]->pGlyphsWidths->dFontSpaceWidth = %f; pParams->myObjsTable[%d]->pGlyphsWidths->AvgWidth = %f; pParams->myObjsTable[%d]->pGlyphsWidths->MaxWidth = %f; pParams->myObjsTable[%d]->pGlyphsWidths->MissingWidth = %f; pParams->myObjsTable[%d]->pGlyphsWidths->dFontLmWidth = %f; pParams->myObjsTable[%d]->pGlyphsWidths->dFontUmWidth = %f;\n\n",
			pParams->nCurrentParsingFontObjNum,
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontSpaceWidth,
			pParams->nCurrentParsingFontObjNum,
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->AvgWidth,
			pParams->nCurrentParsingFontObjNum,
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->MaxWidth,
			pParams->nCurrentParsingFontObjNum,
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->MissingWidth,
			pParams->nCurrentParsingFontObjNum,
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontLmWidth,
			pParams->nCurrentParsingFontObjNum,
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontUmWidth
			);
	#endif

	return 1;
}

// contentfontobjbody: T DICT BEGIN fontobjstreamdictitems T DICT END;
int contentfontobjbody(Params *pParams)
{
	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_DICT_BEGIN, "contentfontobjbody") )
		return 0;

	if ( !fontobjstreamdictitems(pParams) )
		return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_DICT_END, "contentfontobjbody") )
		return 0;

	return 1;
}

// fontobjstreamdictitems: {T NAME fontobjcontentkeyvalue};
int fontobjstreamdictitems(Params *pParams)
{
	while ( pParams->myToken.Type == T_NAME )
	{
		strncpy(pParams->szCurrKeyName, pParams->myToken.vString, strnlen(pParams->myToken.vString, 4096) + 1);

		if ( strncmp(pParams->szCurrKeyName, "Widths", 1024) == 0 )
			pParams->bFontWidthsArrayState = 1;

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
		PrintToken(&(pParams->myToken), ' ', ' ', 1);
		#endif

		GetNextToken(pParams);

		if ( !fontobjcontentkeyvalue(pParams) )
			return 0;
	}

	return 1;
}

//T INT LITERAL [T INT LITERAL]
//                       | T_NAME
//                       | fontobjcontentkeyarray
//                       | fontobjcontentkeydict
//                       ;
int fontobjcontentkeyvalue(Params *pParams)
{
	int n1 = -1;
	int n2 = -1;

	switch ( pParams->myToken.Type )
	{
		case T_INT_LITERAL:
			n1 = pParams->myToken.vInt;

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			GetNextToken(pParams);

			if ( pParams->myToken.Type == T_INT_LITERAL)
			{
				n2 = pParams->myToken.vInt;

				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
				PrintToken(&(pParams->myToken), ' ', ' ', 1);
				#endif

				GetNextToken(pParams);

				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
				PrintToken(&(pParams->myToken), ' ', ' ', 1);
				#endif

				if ( !match(pParams, T_KW_R, "fontobjcontentkeyvalue") )
					return 0;
			}

			if ( n2 >= 0 )
			{
				if ( strncmp(pParams->szCurrKeyName, "Encoding", 1024) == 0 )
				{
					pParams->nCurrentEncodingObj = n1;
				}
				else if ( strncmp(pParams->szCurrKeyName, "ToUnicode", 1024) == 0 )
				{
					pParams->nToUnicodeStreamObjRef = n1;
				}
				else if ( strncmp(pParams->szCurrKeyName, "FontDescriptor", 1024) == 0 )
				{
					pParams->nCurrFontDescriptorRef = n1;
				}
				else if ( strncmp(pParams->szCurrKeyName, "Widths", 1024) == 0 )
				{
					strncpy(pParams->szExtArraySizeCurrKeyName, pParams->szCurrKeyName, strnlen(pParams->szCurrKeyName, MAX_STRLEN));
					pParams->nCurrentParsingFontWidthsArrayRef = n1;
				}
				else if ( strncmp(pParams->szCurrKeyName, "DescendantFonts", 1024) == 0 )
				{
					pParams->nDescendantFontRef= n1;
				}
			}
			else
			{
				if ( strncmp(pParams->szCurrKeyName, "FirstChar", 1024) == 0 )
				{
					pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->FirstChar = n1;
				}
				else if ( strncmp(pParams->szCurrKeyName, "LastChar", 1024) == 0 )
				{
					pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->LastChar = n1;
				}
			}

			break;
		case T_NAME:
			if (strncmp(pParams->szCurrKeyName, "Encoding", 1024) == 0)
			{
				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
				wprintf(L"\tWARNING TRIS 2: fontobjcontentkeyvalue ENCODING -> pParams->szTemp = '%s' <> n1 = %d, n2 = %d\n", pParams->szTemp, n1, n2);
				#endif

				strncpy(pParams->szTemp, pParams->myToken.vString, strnlen(pParams->myToken.vString, 4096) + 1);

				pParams->nCurrentEncodingObj = 0;

				pParams->bCurrentFontIdentityH = (strcmp(pParams->myToken.vString, "Identity-H") == 0);

				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
				wprintf(L"\tWARNING TRIS 3: fontobjcontentkeyvalue ENCODING -> pParams->szTemp = '%s' <> n1 = %d, n2 = %d\n", pParams->szTemp, n1, n2);
				#endif
			}
			else if ( strncmp(pParams->szCurrKeyName, "Subtype", 1024) == 0 )
			{
				if ( strncmp(pParams->myToken.vString, "Type1", strnlen(pParams->myToken.vString, 4096) + 1) == 0 )
					pParams->nCurrentFontSubtype = FONT_SUBTYPE_Type1;
				else if ( strncmp(pParams->myToken.vString, "Type0", strnlen(pParams->myToken.vString, 4096) + 1) == 0 )
					pParams->nCurrentFontSubtype = FONT_SUBTYPE_Type0;
				else if ( strncmp(pParams->myToken.vString, "Type3", strnlen(pParams->myToken.vString, 4096) + 1) == 0 )
					pParams->nCurrentFontSubtype = FONT_SUBTYPE_Type3;
				else if ( strncmp(pParams->myToken.vString, "MMType1", strnlen(pParams->myToken.vString, 4096) + 1) == 0 )
					pParams->nCurrentFontSubtype = FONT_SUBTYPE_MMType1;
				else if ( strncmp(pParams->myToken.vString, "TrueType", strnlen(pParams->myToken.vString, 4096) + 1) == 0 )
					pParams->nCurrentFontSubtype = FONT_SUBTYPE_TrueType;
				else if ( strncmp(pParams->myToken.vString, "CIDFontType0", strnlen(pParams->myToken.vString, 4096) + 1) == 0 )
					pParams->nCurrentFontSubtype = FONT_SUBTYPE_CIDFontType0;
				else if ( strncmp(pParams->myToken.vString, "CIDFontType2", strnlen(pParams->myToken.vString, 4096) + 1) == 0 )
					pParams->nCurrentFontSubtype = FONT_SUBTYPE_CIDFontType2;
				else
					pParams->nCurrentFontSubtype = FONT_SUBTYPE_Unknown;
			}
			else if ( strncmp(pParams->szCurrKeyName, "BaseFont", 1024) == 0 )
			{
				char *psz;

				strncpy(pParams->szBaseFont, pParams->myToken.vString, strnlen(pParams->myToken.vString, 4096) + 1);

				psz = &(pParams->szBaseFont[1]);

				switch ( pParams->szBaseFont[0] )
				{
					case 'C':
						if ( strncmp(psz, "ourier", 1024) == 0 )
							pParams->nCurrentBaseFont = BASEFONT_Courier;
						else if ( strncmp(psz, "ourier-Bold", 1024) == 0 )
							pParams->nCurrentBaseFont = BASEFONT_Courier_Bold;
						else if ( strncmp(psz, "ourier-BoldOblique", 1024) == 0 )
							pParams->nCurrentBaseFont = BASEFONT_Courier_BoldOblique;
						else if ( strncmp(psz, "ourier-Oblique", 1024) == 0 )
							pParams->nCurrentBaseFont = BASEFONT_Courier_Oblique;
						else
							pParams->nCurrentBaseFont = BASEFONT_NoPredef;
						break;
					case 'H':
						if ( strncmp(psz, "elvetica", 1024) == 0 )
							pParams->nCurrentBaseFont = BASEFONT_Helvetica;
						else if ( strncmp(psz, "elvetica-Bold", 1024) == 0 )
							pParams->nCurrentBaseFont = BASEFONT_Helvetica_Bold;
						else if ( strncmp(psz, "elvetica-BoldOblique", 1024) == 0 )
							pParams->nCurrentBaseFont = BASEFONT_Helvetica_BoldOblique;
						else if ( strncmp(psz, "elvetica-Oblique", 1024) == 0 )
							pParams->nCurrentBaseFont = BASEFONT_Helvetica_Oblique;
						else
							pParams->nCurrentBaseFont = BASEFONT_NoPredef;
						break;
					case 'T':
						if ( strncmp(psz, "imes-Bold", 1024) == 0 )
							pParams->nCurrentBaseFont = BASEFONT_Times_Bold;
						else if ( strncmp(psz, "imes-BoldItalic", 1024) == 0 )
							pParams->nCurrentBaseFont = BASEFONT_Times_BoldItalic;
						else if ( strncmp(psz, "imes-Italic", 1024) == 0 )
							pParams->nCurrentBaseFont = BASEFONT_Times_Italic;
						else if ( strncmp(psz, "imes-Roman", 1024) == 0 )
							pParams->nCurrentBaseFont = BASEFONT_Times_Roman;
						else
							pParams->nCurrentBaseFont = BASEFONT_NoPredef;
						break;
					case 'S':
						if ( strncmp(psz, "ymbol", 1024) == 0 )
							pParams->nCurrentBaseFont = BASEFONT_Symbol;
						else
							pParams->nCurrentBaseFont = BASEFONT_NoPredef;
						break;
					case 'Z':
						if ( strncmp(psz, "apfDingbats", 1024) == 0 )
							pParams->nCurrentBaseFont = BASEFONT_ZapfDingbats;
						else
							pParams->nCurrentBaseFont = BASEFONT_NoPredef;
						break;
					default:
						pParams->nCurrentBaseFont = BASEFONT_NoPredef;
						break;
				}
			}

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			GetNextToken(pParams);

			break;
		case T_QOPAREN:
			if ( !fontobjcontentkeyarray(pParams) )
				return 0;
			break;
		case T_DICT_BEGIN:
			if ( strncmp(pParams->szCurrKeyName, "Encoding", 1024) == 0 )
			{
				pParams->nCurrentEncodingObj = -1;
			}
			if ( !fontobjcontentkeydict(pParams) )
				return 0;
			break;
		default:
			snprintf(pParams->szError, 8192, "ERROR fontobjcontentkeyvalue: Expected one of these tokens: T_INT_LITERAL, T_NAME, T_QOPAREN, TDICT_BEGIN; found TOKEN no. %d instead:\n", pParams->myToken.Type);
			myShowErrorMessage(pParams, pParams->szError, 1);
			#if defined(MYDEBUG_PRINT_ALL)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			return 0;
			break;
	}

	return 1;
}

//encodingobjarray: T QOPAREN {T INT LITERAL T NAME {T NAME} T QCPAREN;
int fontdirectencodingobjarray(Params *pParams)
{
	int keyValue;
	int nRes;
	uint32_t nData;
	uint32_t nDataSize;
	uint32_t bContentAlreadyProcessed;
	size_t len;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_QOPAREN, "fontdirectencodingobjarray") )
	{
		return 0;
	}

	while ( pParams->myToken.Type == T_INT_LITERAL )
	{
		keyValue = pParams->myToken.vInt;

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
		PrintToken(&(pParams->myToken), ' ', ' ', 1);
		#endif

		GetNextToken(pParams);

		if ( pParams->myToken.Type != T_NAME )
		{
			snprintf(pParams->szError, 8192, "ERROR fontdirectencodingobjarray: Expected T_NAME, found TOKEN no. %d instead:\n", pParams->myToken.Type);
			myShowErrorMessage(pParams, pParams->szError, 1);
			#if defined(MYDEBUG_PRINT_ALL)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			return 0;
		}

		len = strnlen(pParams->myToken.vString, 4096);
		nRes = htFind(&(pParams->myCharSetHashTable), pParams->myToken.vString, len + sizeof(char), (void*)&nData, &nDataSize, &bContentAlreadyProcessed);
		if ( nRes >= 0 ) // FOUND
		{
			pParams->paCustomizedFont_CharSet[keyValue] = nData;

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
			wprintf(L"\tfontdirectencodingobjarray KEY -> '%s' -> Value = %d -> char = '%lc'\n", pParams->myToken.vString, keyValue, (wchar_t)pParams->paCustomizedFont_CharSet[keyValue]);
			#endif
		}
		else
		{
			pParams->paCustomizedFont_CharSet[keyValue] = L' ';
		}

		GetNextToken(pParams);

		while ( pParams->myToken.Type == T_NAME )
		{
			keyValue++;

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			len = strnlen(pParams->myToken.vString, 4096);
			nRes = htFind(&(pParams->myCharSetHashTable), pParams->myToken.vString, len + sizeof(char), (void*)&nData, &nDataSize, &bContentAlreadyProcessed);
			if ( nRes >= 0 ) // FOUND
			{
				pParams->paCustomizedFont_CharSet[keyValue] = nData;

				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
				wprintf(L"\tfontdirectencodingobjarray KEY -> '%s' -> Value = %d -> char = '%lc'\n", pParams->myToken.vString, keyValue, (wchar_t)pParams->paCustomizedFont_CharSet[keyValue]);
				#endif
			}
			else
			{
				pParams->paCustomizedFont_CharSet[keyValue] = L' ';
			}

			GetNextToken(pParams);
		}
	}

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_QCPAREN, "fontdirectencodingobjarray") )
	{
		return 0;
	}

	return 1;
}

int fontobjcontentkeyarray(Params *pParams)
{
	int n1 = -1;
	int n2 = -1;
	double dblWidth = 0.0;

	if ( strncmp(pParams->szCurrKeyName, "Encoding", 1024) == 0 )
	{
		pParams->bCurrentFontHasDirectEncodingArray = 1;
		return fontdirectencodingobjarray(pParams);
	}

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_QOPAREN, "fontobjcontentkeyarray") )
	{
		return 0;
	}

	while ( pParams->myToken.Type == T_INT_LITERAL || pParams->myToken.Type == T_REAL_LITERAL )
	{
		if ( T_INT_LITERAL == pParams->myToken.Type )
		{
			if ( strncmp(pParams->szCurrKeyName, "Widths", 1024) == 0 )
			{
				dblWidth = (double)pParams->myToken.vInt * 0.001;

				if ( pParams->dCurrFontMaxWidth < dblWidth )
					pParams->dCurrFontMaxWidth = dblWidth;

				mynumstacklist_Push(&(pParams->myCurrFontWidthsStack), dblWidth);

				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ_WIDTHS)
				wprintf(L"\tcontentfontobj -> STACK PUSH(pParams->myCurrFontWidthsStack.count = %d) -> %d\n", pParams->myCurrFontWidthsStack.count, pParams->myToken.vInt);
				#endif
			}

			n1 = pParams->myToken.vInt;
		}
		else
		{
			dblWidth = pParams->myToken.vDouble * 0.001;

			if ( strncmp(pParams->szCurrKeyName, "Widths", 1024) == 0 )
			{
				if ( pParams->dCurrFontMaxWidth < dblWidth )
					pParams->dCurrFontMaxWidth = dblWidth;

				mynumstacklist_Push(&(pParams->myCurrFontWidthsStack), dblWidth);

				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ_WIDTHS)
				wprintf(L"\tcontentfontobj -> STACK PUSH(pParams->myCurrFontWidthsStack.count = %d) -> %f\n", pParams->myCurrFontWidthsStack.count, pParams->myToken.vDouble);
				#endif
			}

			n1 = n2 = -1;
		}

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
		PrintToken(&(pParams->myToken), ' ', ' ', 1);
		#endif

		GetNextToken(pParams);

		if ( !(pParams->bFontWidthsArrayState) && n1 > 0 && pParams->myToken.Type == T_INT_LITERAL )
		{
			n2 = pParams->myToken.vInt;

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			GetNextToken(pParams);

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			if ( n2 >= 0 )
			{
				if ( pParams->myToken.Type == T_KW_R )
				{
					if ( strncmp(pParams->szCurrKeyName, "DescendantFonts", 1024) == 0 )
					{
						pParams->nDescendantFontRef = n1;
					}

					GetNextToken(pParams);
				}
			}
		}
		else
		{
			n2 = -1;
		}
	}

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_QCPAREN, "fontobjcontentkeyarray") )
	{
		return 0;
	}

	pParams->bFontWidthsArrayState = 0;

	return 1;
}

int fontobjcontentkeydict(Params *pParams)
{
	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	// Needless to match here. Already matchd in fontobjcontentkeyvalue
	//if (!match(pParams, T DICT BEGIN, "fontobjcontentkeydict")
	//{
	// return 0;
	//}
	
	GetNextToken(pParams);

	while ( pParams->myToken.Type == T_NAME )
	{
		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
		PrintToken(&(pParams->myToken), ' ', ' ', 1);
		#endif

		GetNextToken(pParams);

		if ( !fontobjcontentkeyvalue(pParams) )
			return 0;
	}

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_DICT_END, "fontobjcontentkeydict") )
	{
		return 0;
	}

	return 1;
}

// ************************************************************************************************************************

// T INT LITERAL T INT LITERAL T KW OBJ cidfontobjbody T KW ENDOBJ
int cidfontobj(Params *pParams)
{
	char szFontType[128];

	double dblCumWidths;
	int nCountWidthsGEZero;

	pParams->nCurrentCIDFontSubtype = FONT_SUBTYPE_Unknown;

	pParams->bCidFontArrayInsteadDict = 0;

	pParams->szExtArraySizeCurrKeyName[0] = '\0';

	pParams->nCurrentParsingFontWidthsArrayRef = 0;
	pParams->nCurrentParsingFontDW2WidthsArrayRef = 0;

	pParams->nCurrFontDescriptorRef = 0;
	pParams->szBaseFont[0] = '\0';

	pParams->dCurrFontSpaceWidth = 0.0;
	pParams->dCurrFontSpaceWidthScaled = 0.0;
	pParams->dCurrFontAvgWidth = 0.0;
	pParams->dCurrFontMaxWidth = -1.0;

	if ( T_INT_LITERAL != pParams->myToken.Type )
	{
		snprintf(pParams->szError, 8192, "ERROR cidfontobj: expected T_INT_LITERAL; found token no. pParams->myToken.Type.\n");
		myShowErrorMessage(pParams, pParams->szError, 1);
		#if defined(MYDEBUG_PRINT_ALL)
		PrintToken(&(pParams->myToken), '\t', ' ', 1);
		#endif
		return 0;
	}
	pParams->nCurrentParsingObj = pParams->myToken.vInt;

	pParams->nCurrentParsingCIDFontObjNum = pParams->myToken.vInt;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	GetNextToken(pParams);

	//if (!match(pParams, T INT LITERAL, "contentfontobj")
	// return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif
	if ( !match(pParams, T_INT_LITERAL, "cidfontobj") )
		return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_KW_OBJ, "cidfontobj") )
		return 0;

	if ( !cidfontobjbody(pParams) )
		return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_KW_ENDOBJ, "cidfontobj") )
		return 0;

	switch ( pParams->nCurrentCIDFontSubtype )
	{
		case FONT_SUBTYPE_Type0:
			strncpy(szFontType, "Type0", 6);
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ) || defined(MYDEBUG_PRINT_ON_ManageContent_PrintStrings_HEXADECIMAL)
			wprintf(L"\n\n***** FONT Type0 ***** <<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<\n");
			#endif
			break;
		case FONT_SUBTYPE_Type1:
			strncpy(szFontType, "Type1", 6);
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ) || defined(MYDEBUG_PRINT_ON_ManageContent_PrintStrings_HEXADECIMAL)
			wprintf(L"\n\n***** FONT Type1 ***** <<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<\n");
			#endif
			break;
		case FONT_SUBTYPE_MMType1:
			strncpy(szFontType, "MMType1", 8);
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ) || defined(MYDEBUG_PRINT_ON_ManageContent_PrintStrings_HEXADECIMAL)
			wprintf(L"\n\n***** FONT MMType1 ***** <<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<\n");
			#endif
			break;
		case FONT_SUBTYPE_Type3:
			strncpy(szFontType, "Type3", 6);
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ) || defined(MYDEBUG_PRINT_ON_ManageContent_PrintStrings_HEXADECIMAL)
			wprintf(L"\n\n***** FONT Type3 *****\n <<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<\n");
			#endif
			break;
		case FONT_SUBTYPE_TrueType:
			strncpy(szFontType, "TrueType", 9);
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ) || defined(MYDEBUG_PRINT_ON_ManageContent_PrintStrings_HEXADECIMAL)
			wprintf(L"\n\n***** FONT TrueType ***** <<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<\n");
			#endif
			break;
		case FONT_SUBTYPE_CIDFontType0:
			strncpy(szFontType, "CIDFontType0", 13);
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ) || defined(MYDEBUG_PRINT_ON_ManageContent_PrintStrings_HEXADECIMAL)
			wprintf(L"\n\n***** FONT CIDFontType0 ***** <<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<\n");
			#endif
			break;
		case FONT_SUBTYPE_CIDFontType2:
			strncpy(szFontType, "CIDFontType2", 13);
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ) || defined(MYDEBUG_PRINT_ON_ManageContent_PrintStrings_HEXADECIMAL)
			wprintf(L"\n\n***** FONT CIDFontType2 ***** <<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<\n");
			#endif
			break;
		default:
			szFontType[0] = '\0';
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ) || defined(MYDEBUG_PRINT_ON_ManageContent_PrintStrings_HEXADECIMAL)
			wprintf(L"\n\n***** EHI!!! UNKNOWN FONT ***** <<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<<\n");
			#endif
			break;
	}

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ_WIDTHS)
	wprintf(L"\tpParams->myObjsTable[%d]->pGlyphsWidths->WidthsArraySize = %d\n", pParams->nCurrentParsingFontObjNum, pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->WidthsArraySize);
	#endif

	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->MissingWidth = 0.0;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->AvgWidth = 0.0;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->MaxWidth = 0.0;

	if ( pParams->nCurrFontDescriptorRef > 0 )
		ParseFontDescriptorObject(pParams, pParams->nCurrFontDescriptorRef);

	if ( pParams->nCurrentParsingFontWidthsArrayRef > 0 )
	{
		if ( !ParseFontWidthsArray(pParams, pParams->nCurrentParsingFontWidthsArrayRef) )
		{
			free(pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths);
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths = NULL;
			return 0;
		}
	}

	if ( pParams->nCurrentParsingFontDW2WidthsArrayRef > 0 )
	{
		pParams->szExtArraySizeCurrKeyName[0] = 'D';
		pParams->szExtArraySizeCurrKeyName[0] = 'W';
		pParams->szExtArraySizeCurrKeyName[0] = '2';
		pParams->szExtArraySizeCurrKeyName[0] = '\0';
		if ( !ParseFontWidthsArray(pParams, pParams->nCurrentParsingFontDW2WidthsArrayRef) )
		{
			free(pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths);
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths = NULL;
			return 0;
		}
	}

	dblCumWidths = 0.0;
	nCountWidthsGEZero = 0;
	if ( pParams->bWisPresent )
	{
		for ( int k = 0; k < pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->WidthsArraySize; k++ )
		{
			if ( pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[k] == 0.0 )
				pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[k] = pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->MissingWidth;

			if ( pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[k] >= 0.0 )
			{
				dblCumWidths += (pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[k]);
				nCountWidthsGEZero++;
			}
		}
		
		if ( nCountWidthsGEZero <= 0 )
			nCountWidthsGEZero = 1;
		pParams->dCurrFontAvgWidth = dblCumWidths / nCountWidthsGEZero;
	}
	else
	{
		pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontSpaceWidth = pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->DW;

		pParams->dCurrFontAvgWidth = pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->DW;
	}

	// The array of CID font widths is sized for 0x10000 CIDs, but it typically uses only a few; we truncate it
	// at the last element that has a value. Beyond WidthsPhysSize, the logical value remains -1.0 (see getCurrCharWidth).
	if ( NULL != pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths && pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->WidthsPhysSize > 0 )
	{
		int nLastUsed = pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->WidthsPhysSize - 1;
		while ( nLastUsed >= 0 && pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[nLastUsed] == -1.0 )
			nLastUsed--;

		if ( nLastUsed + 1 < pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->WidthsPhysSize )
		{
			double *pWidthsNew = (double*)realloc(pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths, sizeof(double) * ( (nLastUsed + 1) > 0 ? (nLastUsed + 1) : 1 ));
			if ( NULL != pWidthsNew )
			{
				pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths = pWidthsNew;
				pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->WidthsPhysSize = nLastUsed + 1;
			}
		}
	}

	if ( pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->AvgWidth <= 0.0 )
		pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->AvgWidth = pParams->dCurrFontAvgWidth;

	if ( pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->MaxWidth <= 0.0 )
		pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->MaxWidth = pParams->dCurrFontMaxWidth;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ_WIDTHS)
	wprintf(L"\tcidfontobj -> pParams->myObjsTable[%d]->pGlyphsWidths->dFontSpaceWidth = %f; pParams->myObjsTable[%d]->pGlyphsWidths->AvgWidth = %f; pParams->myObjsTable[%d]->pGlyphsWidths->MaxWidth = %f; pParams->myObjsTable[%d]->pGlyphsWidths->MissingWidth = %f; pParams->myObjsTable[%d]->pGlyphsWidths->dFontLmWidth = %f; pParams->myObjsTable[%d]->pGlyphsWidths->dFontUmWidth = %f;\n\n",
			pParams->nCurrentParsingFontObjNum,
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontSpaceWidth,
			pParams->nCurrentParsingFontObjNum,
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->AvgWidth,
			pParams->nCurrentParsingFontObjNum,
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->MaxWidth,
			pParams->nCurrentParsingFontObjNum,
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->MissingWidth,
			pParams->nCurrentParsingFontObjNum,
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontLmWidth,
			pParams->nCurrentParsingFontObjNum,
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontUmWidth
			);
	#endif

	//output:

	return 1;
}

// cidfontobjbody: T DICT BEGIN cidfontobjdictitems T DICT END;
int cidfontobjbody(Params *pParams)
{
	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( T_DICT_BEGIN != pParams->myToken.Type )
	{
		if ( T_QOPAREN != pParams->myToken.Type )
			return 0;

		pParams->bCidFontArrayInsteadDict = 1;

		GetNextToken(pParams);

		if ( T_INT_LITERAL != pParams->myToken.Type )
			return 0;

		pParams->nDescendantFontRef = pParams->myToken.vInt;

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
		PrintToken(&(pParams->myToken), ' ', ' ', 1);
		#endif

		GetNextToken(pParams);

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
		PrintToken(&(pParams->myToken), ' ', ' ', 1);
		#endif

		if ( !match(pParams, T_INT_LITERAL, "cidfontobjbody") )
			return 0;

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
		PrintToken(&(pParams->myToken), ' ', ' ', 1);
		#endif

		if ( !match(pParams, T_KW_R, "cidfontobjbody") )
			return 0;

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
		PrintToken(&(pParams->myToken), ' ', ' ', 1);
		#endif

		if ( !match(pParams, T_QCPAREN, "cidfontobjbody") )
			return 0;

		return 1;
	}

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	GetNextToken(pParams);

	if ( !cidfontobjdictitems(pParams) )
		return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_DICT_END, "cidfontobjbody") )
		return 0;

	return 1;
}

// cidfontobjdictitems:
int cidfontobjdictitems(Params *pParams)
{
	pParams->bParsingCIDSystemInfo = 0;

	while ( pParams->myToken.Type == T_NAME )
	{
		strncpy(pParams->szCurrKeyName, pParams->myToken.vString, strnlen(pParams->myToken.vString, 4096) + 1);

		if ( strncmp(pParams->szCurrKeyName, "W", 1024) == 0 )
		{
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->FirstChar = 0;
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->LastChar = 0x10000;
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->WidthsArraySize = pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->LastChar - pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->FirstChar + 1;

			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths = (double*)malloc(sizeof(double) * pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->WidthsArraySize);
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->WidthsPhysSize = pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->WidthsArraySize;
			if ( NULL == pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths )
			{
				snprintf(pParams->szError, 8192, "ERROR cidfontobjdictitems: malloc failed for pParams->myObjsTable[%d]->pGlyphsWidths->pWidths.\n", pParams->nCurrentParsingFontObjNum);
				myShowErrorMessage(pParams, pParams->szError, 1);
				wprintf(L"ERROR cidfontobjdictitems: malloc failed for pParams->myObjsTable[%d]->pGlyphsWidths->pWidths.\n", pParams->nCurrentParsingFontObjNum);
				return 0;
			}
			for ( int k = 0; k < pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->WidthsArraySize; k++ )
			{
				pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[k] = -1.0;
			}

			pParams->bFontWidthsArrayState = 1;
			pParams->bWisPresent = 1;
		}
		else if ( strncmp(pParams->szCurrKeyName, "W2", 1024) == 0 )
		{
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->FirstChar = 0;
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->LastChar = 0x10000;
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->WidthsArraySize = pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->LastChar - pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->FirstChar + 1;

			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths = (double*)malloc(sizeof(double) * pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->WidthsArraySize);
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->WidthsPhysSize = pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->WidthsArraySize;
			if ( NULL == pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths )
			{
				snprintf(pParams->szError, 8192, "ERROR cidfontobjdictitems: malloc failed for pParams->myObjsTable[%d]->pGlyphsWidths->pWidths.\n", pParams->nCurrentParsingFontObjNum);
				myShowErrorMessage(pParams, pParams->szError, 1);
				wprintf(L"ERROR cidfontobjdictitems: malloc failed for pParams->myObjsTable[%d]->pGlyphsWidths->pWidths.\n", pParams->nCurrentParsingFontObjNum);
				return 0;
			}
			for ( int k = 0; k < pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->WidthsArraySize; k++ )
			{
				pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[k] = -1.0;
			}

			pParams->bFontWidthsArrayState = 1;
			pParams->bWisPresent = 1;
		}

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
		PrintToken(&(pParams->myToken), ' ', ' ', 1);
		#endif

		GetNextToken(pParams);

		if ( !cidfontobjkeyvalue(pParams) )
			return 0;
	}

	return 1;
}

//T INT LITERAL [T INT LITERAL]
//                       | T_NAME
//                       
//                       
//                       | fontobjcontentkeyarray
//                       | fontobjcontentkeydict
//                       ;
int cidfontobjkeyvalue(Params *pParams)
{
	int n1 = -1;
	int n2 = -1;

	switch ( pParams->myToken.Type )
	{
		case T_INT_LITERAL:
			n1 = pParams->myToken.vInt;

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			GetNextToken(pParams);

			if ( pParams->myToken.Type == T_INT_LITERAL)
			{
				n2 = pParams->myToken.vInt;

				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
				PrintToken(&(pParams->myToken), ' ', ' ', 1);
				#endif

				GetNextToken(pParams);

				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
				PrintToken(&(pParams->myToken), ' ', ' ', 1);
				#endif

				if ( !match(pParams, T_KW_R, "cidfontobjkeyvalue") )
					return 0;
			}

			if ( n2 >= 0 )
			{
				if ( strncmp(pParams->szCurrKeyName, "FontDescriptor", 1024) == 0 )
				{
					pParams->nCurrFontDescriptorRef = n1;
				}
				else if ( strncmp(pParams->szCurrKeyName, "W", 1024) == 0 || strncmp(pParams->szCurrKeyName, "W2", 1024) == 0 )
				{
					pParams->szExtArraySizeCurrKeyName[0] = pParams->szCurrKeyName[0];
					pParams->szExtArraySizeCurrKeyName[1] = pParams->szCurrKeyName[1];
					if ( '\0' != pParams->szCurrKeyName[1] )
						pParams->szExtArraySizeCurrKeyName[2] = '\0';
					pParams->nCurrentParsingFontWidthsArrayRef = n1;

				}
				else if ( strncmp(pParams->szCurrKeyName, "DW2", 1024) == 0 )
				{
					pParams->nCurrentParsingFontDW2WidthsArrayRef = n1;
				}
			}
			else
			{
				if ( strncmp(pParams->szCurrKeyName, "DW", 1024) == 0 )
				{
					pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->DW = (double)n1 * 0.001;
				}
			}

			break;
		case T_NAME:
			if ( strncmp(pParams->szCurrKeyName, "Subtype", 1024) == 0 )
			{
				if ( strncmp(pParams->myToken.vString, "Type1", strnlen(pParams->myToken.vString, 4096) + 1) == 0 )
					pParams->nCurrentCIDFontSubtype = FONT_SUBTYPE_Type1;
				else if ( strncmp(pParams->myToken.vString, "Type0", strnlen(pParams->myToken.vString, 4096) + 1) == 0 )
					pParams->nCurrentCIDFontSubtype = FONT_SUBTYPE_Type0;
				else if ( strncmp(pParams->myToken.vString, "Type3", strnlen(pParams->myToken.vString, 4096) + 1) == 0 )
					pParams->nCurrentCIDFontSubtype = FONT_SUBTYPE_Type3;
				else if ( strncmp(pParams->myToken.vString, "MMType1", strnlen(pParams->myToken.vString, 4096) + 1) == 0 )
					pParams->nCurrentCIDFontSubtype = FONT_SUBTYPE_MMType1;
				else if ( strncmp(pParams->myToken.vString, "TrueType", strnlen(pParams->myToken.vString, 4096) + 1) == 0 )
					pParams->nCurrentCIDFontSubtype = FONT_SUBTYPE_TrueType;
				else if ( strncmp(pParams->myToken.vString, "CIDFontType0", strnlen(pParams->myToken.vString, 4096) + 1) == 0 )
					pParams->nCurrentCIDFontSubtype = FONT_SUBTYPE_CIDFontType0;
				else if ( strncmp(pParams->myToken.vString, "CIDFontType2", strnlen(pParams->myToken.vString, 4096) + 1) == 0 )
					pParams->nCurrentCIDFontSubtype = FONT_SUBTYPE_CIDFontType2;
				else
					pParams->nCurrentCIDFontSubtype = FONT_SUBTYPE_Unknown;
			}
			else if ( strncmp(pParams->szCurrKeyName, "BaseFont", 1024) == 0 )
			{
				char *psz;

				strncpy(pParams->szBaseFont, pParams->myToken.vString, strnlen(pParams->myToken.vString, 4096) + 1);

				psz = &(pParams->szBaseFont[1]);
				switch ( pParams->szBaseFont[0] )
				{
					case 'C':
						if ( strncmp(psz, "ourier", 1024) == 0 )
							pParams->nCurrentBaseFont = BASEFONT_Courier;
						else if ( strncmp(psz, "ourier-Bold", 1024) == 0 )
							pParams->nCurrentBaseFont = BASEFONT_Courier_Bold;
						else if ( strncmp(psz, "ourier-BoldOblique", 1024) == 0 )
							pParams->nCurrentBaseFont = BASEFONT_Courier_BoldOblique;
						else if ( strncmp(psz, "ourier-Oblique", 1024) == 0 )
							pParams->nCurrentBaseFont = BASEFONT_Courier_Oblique;
						else
							pParams->nCurrentBaseFont = BASEFONT_NoPredef;
						break;
					case 'H':
						if ( strncmp(psz, "elvetica", 1024) == 0 )
							pParams->nCurrentBaseFont = BASEFONT_Helvetica;
						else if ( strncmp(psz, "elvetica-Bold", 1024) == 0 )
							pParams->nCurrentBaseFont = BASEFONT_Helvetica_Bold;
						else if ( strncmp(psz, "elvetica-BoldOblique", 1024) == 0 )
							pParams->nCurrentBaseFont = BASEFONT_Helvetica_BoldOblique;
						else if ( strncmp(psz, "elvetica-Oblique", 1024) == 0 )
							pParams->nCurrentBaseFont = BASEFONT_Helvetica_Oblique;
						else
							pParams->nCurrentBaseFont = BASEFONT_NoPredef;
						break;
					case 'T':
						if ( strncmp(psz, "imes-Bold", 1024) == 0 )
							pParams->nCurrentBaseFont = BASEFONT_Times_Bold;
						else if ( strncmp(psz, "imes-BoldItalic", 1024) == 0 )
							pParams->nCurrentBaseFont = BASEFONT_Times_BoldItalic;
						else if ( strncmp(psz, "imes-Italic", 1024) == 0 )
							pParams->nCurrentBaseFont = BASEFONT_Times_Italic;
						else if ( strncmp(psz, "imes-Roman", 1024) == 0 )
							pParams->nCurrentBaseFont = BASEFONT_Times_Roman;
						else
							pParams->nCurrentBaseFont = BASEFONT_NoPredef;
						break;
					case 'S':
						if ( strncmp(psz, "ymbol", 1024) == 0 )
							pParams->nCurrentBaseFont = BASEFONT_Symbol;
						else
							pParams->nCurrentBaseFont = BASEFONT_NoPredef;
						break;
					case 'Z':
						if ( strncmp(psz, "apfDingbats", 1024) == 0 )
							pParams->nCurrentBaseFont = BASEFONT_ZapfDingbats;
						else
							pParams->nCurrentBaseFont = BASEFONT_NoPredef;
						break;
					default:
						pParams->nCurrentBaseFont = BASEFONT_NoPredef;
						break;
				}
			}

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			GetNextToken(pParams);

			break;
		case T_STRING_LITERAL:
		case T_STRING_HEXADECIMAL:
			if ( pParams->bParsingCIDSystemInfo )
			{
				if ( strncmp(pParams->szCurrKeyName, "Ordering", 1024) == 0 )
				{
					strncpy(pParams->szCIDOrdering, pParams->myToken.vString,
							strnlen(pParams->myToken.vString, 63));
					pParams->szCIDOrdering[63] = '\0';
				}
			}
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			GetNextToken(pParams);

		// GetNextToken(pParams);
			break;
		case T_QOPAREN:
			if ( !cidfontobjkeyarray(pParams) )
				return 0;
			break;
		case T_DICT_BEGIN:
			if ( strncmp(pParams->szCurrKeyName, "CIDSystemInfo", 1024) == 0 )
				pParams->bParsingCIDSystemInfo = 1;
			if ( !cidfontobjkeydict(pParams) )
				return 0;
			if ( strncmp(pParams->szCurrKeyName, "CIDSystemInfo", 1024) == 0 )
				pParams->bParsingCIDSystemInfo = 0;
			break;
		default:
			snprintf(pParams->szError, 8192, "ERROR cidfontobjkeyvalue: Expected one of these tokens: T_INT_LITERAL, T_NAME, T_STRING_LITERAL, T_STRING_HEXADECIMAL, T_QOPAREN, TDICT_BEGIN; found TOKEN no. %d instead:\n", pParams->myToken.Type);
			myShowErrorMessage(pParams, pParams->szError, 1);
			#if defined(MYDEBUG_PRINT_ALL)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			return 0;
			break;
	}

	return 1;
}

int cidfontobjkeyarray(Params *pParams)
{
	int n1 = -1;
	int n2 = -1;
	double dblWidth = 0.0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_QOPAREN, "cidfontobjkeyarray") )
	{
		return 0;
	}

	if ( strncmp(pParams->szCurrKeyName, "W", 1024) == 0 )
	{
		while ( pParams->myToken.Type == T_INT_LITERAL )
		{
			n1 = pParams->myToken.vInt;

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			GetNextToken(pParams);

			switch ( pParams->myToken.Type )
			{
				case T_QOPAREN:
				{
					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
					PrintToken(&(pParams->myToken), ' ', ' ', 1);
					#endif

					GetNextToken(pParams);

					while ( pParams->myToken.Type == T_INT_LITERAL || pParams->myToken.Type == T_REAL_LITERAL )
					{
						switch ( pParams->myToken.Type )
						{
							case T_INT_LITERAL:
							{
								dblWidth = (double)pParams->myToken.vInt * 0.001;

								if ( pParams->dCurrFontMaxWidth < dblWidth )
									pParams->dCurrFontMaxWidth = dblWidth;

								switch ( n1 )
								{
									case 32:   // space
										pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontSpaceWidth = dblWidth;
										break;
									case 109:  // m
										pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontLmWidth = dblWidth;
										break;
									case 77:   // M
										pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontUmWidth = dblWidth;
										break;
									default:
										break;
								}

								pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[n1] = dblWidth;
								n1++;
							}
							break;
							case T_REAL_LITERAL:
							{
								dblWidth = pParams->myToken.vDouble * 0.001;

								if ( pParams->dCurrFontMaxWidth < dblWidth )
									pParams->dCurrFontMaxWidth = dblWidth;

								switch ( n1 )
								{
									case 32:   // space
										pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontSpaceWidth = dblWidth;
										break;
									case 109:  // m
										pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontLmWidth = dblWidth;
										break;
									case 77:   // M
										pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontUmWidth = dblWidth;
										break;
									default:
										break;
								}

								pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[n1] = dblWidth;
								n1++;
							}
							break;
							default:
							{
								;
							}
							break;
						}

						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
						PrintToken(&(pParams->myToken), ' ', ' ', 1);
						#endif

						GetNextToken(pParams);
					}

					if ( T_QCPAREN != pParams->myToken.Type )
					{
						snprintf(pParams->szError, 8192, "ERROR cidfontobjkeyarray: Expected T_QCPAREN; found TOKEN no. %d instead:\n", pParams->myToken.Type);
						myShowErrorMessage(pParams, pParams->szError, 1);
						#if defined(MYDEBUG_PRINT_ALL)
						PrintToken(&(pParams->myToken), ' ', ' ', 1);
						#endif
						return 0;
					}
				}
				break;
				case T_INT_LITERAL:
				{
					n2 = pParams->myToken.vInt;

					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
					PrintToken(&(pParams->myToken), ' ', ' ', 1);
					#endif

					GetNextToken(pParams);

					switch ( pParams->myToken.Type )
					{
						case T_INT_LITERAL:
						{
							dblWidth = (double)pParams->myToken.vInt * 0.001;

							if ( pParams->dCurrFontMaxWidth < dblWidth )
								pParams->dCurrFontMaxWidth = dblWidth;

							for ( int k = n1; k <= n2; k++ )
							{
								switch ( k )
								{
									case 32:   // space
										pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontSpaceWidth = dblWidth;
										break;
									case 109:  // m
										pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontLmWidth = dblWidth;
										break;
									case 77:   // M
										pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontUmWidth = dblWidth;
										break;
									default:
										break;
								}

								pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[k] = dblWidth;
							}
						}
						break;
						case T_REAL_LITERAL:
						{
							dblWidth = pParams->myToken.vDouble * 0.001;

							if ( pParams->dCurrFontMaxWidth < dblWidth )
								pParams->dCurrFontMaxWidth = dblWidth;

							for ( int k = n1; k <= n2; k++ )
							{
								switch ( k )
								{
									case 32:   // space
										pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontSpaceWidth = dblWidth;
										break;
									case 109:  // m
										pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontLmWidth = dblWidth;
										break;
									case 77:   // M
										pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontUmWidth = dblWidth;
										break;
									default:
										break;
								}

								pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[k] = dblWidth;
							}
						}
						break;
						default:
						{
							snprintf(pParams->szError, 8192, "ERROR cidfontobjkeyarray: Expected T_INT_LITERAL or T_QOPAREN; found TOKEN no. %d instead:\n", pParams->myToken.Type);
							myShowErrorMessage(pParams, pParams->szError, 1);
							#if defined(MYDEBUG_PRINT_ALL)
							PrintToken(&(pParams->myToken), ' ', ' ', 1);
							#endif
							return 0;
						}
						break;
					}
				}
				break;
				default:
				{
					snprintf(pParams->szError, 8192, "ERROR cidfontobjkeyarray: Expected T_INT_LITERAL or T_QOPAREN; found TOKEN no. %d instead:\n", pParams->myToken.Type);
					myShowErrorMessage(pParams, pParams->szError, 1);
					#if defined(MYDEBUG_PRINT_ALL)
					PrintToken(&(pParams->myToken), ' ', ' ', 1);
					#endif
					return 0;
				}
				break;
			}

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			GetNextToken(pParams);
		}
	}
	else if ( strncmp(pParams->szCurrKeyName, "W2", 1024) == 0 )
	{
		while ( pParams->myToken.Type == T_INT_LITERAL )
		{
			n1 = pParams->myToken.vInt;

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			GetNextToken(pParams);

			switch ( pParams->myToken.Type )
			{
				case T_QOPAREN:
				{
					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
					PrintToken(&(pParams->myToken), ' ', ' ', 1);
					#endif

					GetNextToken(pParams);

					while ( pParams->myToken.Type == T_INT_LITERAL || pParams->myToken.Type == T_REAL_LITERAL )
					{
						switch ( pParams->myToken.Type )
						{
							case T_INT_LITERAL:
							{
								dblWidth = (double)pParams->myToken.vInt * 0.001;

								if ( pParams->dCurrFontMaxWidth < dblWidth )
									pParams->dCurrFontMaxWidth = dblWidth;

								switch ( n1 )
								{
									case 32:   // space
										pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontSpaceWidth = dblWidth;
										break;
									case 109:  // m
										pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontLmWidth = dblWidth;
										break;
									case 77:   // M
										pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontUmWidth = dblWidth;
										break;
									default:
										break;
								}

								pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[n1] = dblWidth;
								n1++;
							}
							break;
							case T_REAL_LITERAL:
							{
								dblWidth = pParams->myToken.vDouble * 0.001;

								if ( pParams->dCurrFontMaxWidth < dblWidth )
									pParams->dCurrFontMaxWidth = dblWidth;

								switch ( n1 )
								{
									case 32:   // space
										pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontSpaceWidth = dblWidth;
										break;
									case 109:  // m
										pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontLmWidth = dblWidth;
										break;
									case 77:   // M
										pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontUmWidth = dblWidth;
										break;
									default:
										break;
								}

								pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[n1] = dblWidth;
								n1++;
							}
							break;
							default:
							{
								;
							}
							break;
						}

						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
						PrintToken(&(pParams->myToken), ' ', ' ', 1);
						#endif
						GetNextToken(pParams);
						if ( T_INT_LITERAL != pParams->myToken.Type && T_REAL_LITERAL != pParams->myToken.Type )
						{
							snprintf(pParams->szError, 8192, "ERROR cidfontobjkeyarray: Expected NUMBER; found TOKEN no. %d instead:\n", pParams->myToken.Type);
							myShowErrorMessage(pParams, pParams->szError, 1);
							#if defined(MYDEBUG_PRINT_ALL)
							PrintToken(&(pParams->myToken), ' ', ' ', 1);
							#endif
							return 0;
						}
						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
						PrintToken(&(pParams->myToken), ' ', ' ', 1);
						#endif
						GetNextToken(pParams);
						if ( T_INT_LITERAL != pParams->myToken.Type && T_REAL_LITERAL != pParams->myToken.Type )
						{
							snprintf(pParams->szError, 8192, "ERROR cidfontobjkeyarray: Expected NUMBER; found TOKEN no. %d instead:\n", pParams->myToken.Type);
							myShowErrorMessage(pParams, pParams->szError, 1);
							#if defined(MYDEBUG_PRINT_ALL)
							PrintToken(&(pParams->myToken), ' ', ' ', 1);
							#endif
							return 0;
						}
					}

					if ( T_QCPAREN != pParams->myToken.Type )
					{
						snprintf(pParams->szError, 8192, "ERROR cidfontobjkeyarray: Expected T_QCPAREN; found TOKEN no. %d instead:\n", pParams->myToken.Type);
						myShowErrorMessage(pParams, pParams->szError, 1);
						#if defined(MYDEBUG_PRINT_ALL)
						PrintToken(&(pParams->myToken), ' ', ' ', 1);
						#endif
						return 0;
					}
				}
				break;
				case T_INT_LITERAL:
				{
					n2 = pParams->myToken.vInt;

					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
					PrintToken(&(pParams->myToken), ' ', ' ', 1);
					#endif

					GetNextToken(pParams);

					switch ( pParams->myToken.Type )
					{
						case T_INT_LITERAL:
						{
							dblWidth = (double)pParams->myToken.vInt * 0.001;

							if ( pParams->dCurrFontMaxWidth < dblWidth )
								pParams->dCurrFontMaxWidth = dblWidth;

							for ( int k = n1; k <= n2; k++ )
							{
								switch ( k )
								{
									case 32:   // space
										pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontSpaceWidth = dblWidth;
										break;
									case 109:  // m
										pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontLmWidth = dblWidth;
										break;
									case 77:   // M
										pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontUmWidth = dblWidth;
										break;
									default:
										break;
								}

								pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[k] = dblWidth;
							}

							#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
							PrintToken(&(pParams->myToken), ' ', ' ', 1);
							#endif
							GetNextToken(pParams);
							if ( T_INT_LITERAL != pParams->myToken.Type && T_REAL_LITERAL != pParams->myToken.Type )
							{
								snprintf(pParams->szError, 8192, "ERROR cidfontobjkeyarray: Expected NUMBER; found TOKEN no. %d instead:\n", pParams->myToken.Type);
								myShowErrorMessage(pParams, pParams->szError, 1);
								#if defined(MYDEBUG_PRINT_ALL)
								PrintToken(&(pParams->myToken), ' ', ' ', 1);
								#endif
								return 0;
							}
							#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
							PrintToken(&(pParams->myToken), ' ', ' ', 1);
							#endif
							GetNextToken(pParams);
							if ( T_INT_LITERAL != pParams->myToken.Type && T_REAL_LITERAL != pParams->myToken.Type )
							{
								snprintf(pParams->szError, 8192, "ERROR cidfontobjkeyarray: Expected NUMBER; found TOKEN no. %d instead:\n", pParams->myToken.Type);
								myShowErrorMessage(pParams, pParams->szError, 1);
								#if defined(MYDEBUG_PRINT_ALL)
								PrintToken(&(pParams->myToken), ' ', ' ', 1);
								#endif
								return 0;
							}
						}
						break;
						case T_REAL_LITERAL:
						{
							dblWidth = pParams->myToken.vDouble * 0.001;

							if ( pParams->dCurrFontMaxWidth < dblWidth )
								pParams->dCurrFontMaxWidth = dblWidth;

							for ( int k = n1; k <= n2; k++ )
							{
								switch ( k )
								{
									case 32:   // space
										pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontSpaceWidth = dblWidth;
										break;
									case 109:  // m
										pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontLmWidth = dblWidth;
										break;
									case 77:   // M
										pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontUmWidth = dblWidth;
										break;
									default:
										break;
								}

								pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[k] = dblWidth;
							}

							#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
							PrintToken(&(pParams->myToken), ' ', ' ', 1);
							#endif
							GetNextToken(pParams);
							if ( T_INT_LITERAL != pParams->myToken.Type && T_REAL_LITERAL != pParams->myToken.Type )
							{
								snprintf(pParams->szError, 8192, "ERROR cidfontobjkeyarray: Expected NUMBER; found TOKEN no. %d instead:\n", pParams->myToken.Type);
								myShowErrorMessage(pParams, pParams->szError, 1);
								#if defined(MYDEBUG_PRINT_ALL)
								PrintToken(&(pParams->myToken), ' ', ' ', 1);
								#endif
								return 0;
							}
							#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
							PrintToken(&(pParams->myToken), ' ', ' ', 1);
							#endif
							GetNextToken(pParams);
							if ( T_INT_LITERAL != pParams->myToken.Type && T_REAL_LITERAL != pParams->myToken.Type )
							{
								snprintf(pParams->szError, 8192, "ERROR cidfontobjkeyarray: Expected NUMBER; found TOKEN no. %d instead:\n", pParams->myToken.Type);
								myShowErrorMessage(pParams, pParams->szError, 1);
								#if defined(MYDEBUG_PRINT_ALL)
								PrintToken(&(pParams->myToken), ' ', ' ', 1);
								#endif
								return 0;
							}
						}
						break;
						default:
						{
							snprintf(pParams->szError, 8192, "ERROR cidfontobjkeyarray: Expected T_INT_LITERAL or T_QOPAREN; found TOKEN no. %d instead:\n", pParams->myToken.Type);
							myShowErrorMessage(pParams, pParams->szError, 1);
							#if defined(MYDEBUG_PRINT_ALL)
							PrintToken(&(pParams->myToken), ' ', ' ', 1);
							#endif
							return 0;
						}
						break;
					}
				}
				break;
				default:
				{
					snprintf(pParams->szError, 8192, "ERROR cidfontobjkeyarray: Expected T_INT_LITERAL or T_QOPAREN; found TOKEN no. %d instead:\n", pParams->myToken.Type);
					myShowErrorMessage(pParams, pParams->szError, 1);
					#if defined(MYDEBUG_PRINT_ALL)
					PrintToken(&(pParams->myToken), ' ', ' ', 1);
					#endif
					return 0;
				}
				break;
			}

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			GetNextToken(pParams);
		}
	}
	else if ( strncmp(pParams->szCurrKeyName, "DW2", 1024) == 0 )
	{
		if ( T_INT_LITERAL == pParams->myToken.Type )
		{
			//dblWidth = (double)pParams->myToken. vInt;
			//pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->DW2.v = dblWidth;
		}
		else if ( T_REAL_LITERAL == pParams->myToken.Type )
		{
			//dblWidth = pParams->myToken.vDouble;
			//pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->DW2.v = dblWidth;
		}
		else
		{
			snprintf(pParams->szError, 8192, "ERROR cidfontobjkeyarray: Expected T_INT_LITERAL or T_REAL_LITERAL; found TOKEN no. %d instead:\n", pParams->myToken.Type);
			myShowErrorMessage(pParams, pParams->szError, 1);
			#if defined(MYDEBUG_PRINT_ALL)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			return 0;
		}

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
		PrintToken(&(pParams->myToken), ' ', ' ', 1);
		#endif

		GetNextToken(pParams);

		if ( T_INT_LITERAL == pParams->myToken.Type )
		{
			dblWidth = (double)pParams->myToken.vInt * 0.001;
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->DW = dblWidth;
		}
		else if ( T_REAL_LITERAL == pParams->myToken.Type )
		{
			dblWidth = pParams->myToken.vDouble * 0.001;
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->DW = dblWidth;
		}
		else
		{
			snprintf(pParams->szError, 8192, "ERROR cidfontobjkeyarray: Expected T_INT_LITERAL or T_REAL_LITERAL; found TOKEN no. %d instead:\n", pParams->myToken.Type);
			myShowErrorMessage(pParams, pParams->szError, 1);
			#if defined(MYDEBUG_PRINT_ALL)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			return 0;
		}
	}

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_QCPAREN, "cidfontobjkeyarray") )
	{
		return 0;
	}

	pParams->bFontWidthsArrayState = 0;

	return 1;
}

// T DICT BEGIN {T NAME cidfontobjkeyvalue } T DICT END;
int cidfontobjkeydict(Params *pParams)
{
	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	// Needless to match here. Already matchd in fontobjcontentkeyvalue
	//if (!match(pParams, T DICT BEGIN, "fontobjcontentkeydict")
	//{
	// return 0;
	//}
	GetNextToken(pParams);

	while ( pParams->myToken.Type == T_NAME )
	{
		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
		PrintToken(&(pParams->myToken), ' ', ' ', 1);
		#endif

		strncpy(pParams->szCurrKeyName, pParams->myToken.vString, strnlen(pParams->myToken.vString, 4096) + 1);

		GetNextToken(pParams);

		if ( !cidfontobjkeyvalue(pParams) )
			return 0;
	}

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_FONTOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_DICT_END, "cidfontobjkeydict") )
	{
		return 0;
	}

	return 1;
}

//encodingobj: T INT LITERAL T INT LITERAL T KW OBJ encodingobjbody T KW ENDOBJ;
int encodingobj(Params *pParams)
{
	int k;

	pParams->nCurrentEncodingObj = 0;
	pParams->szTemp[0] = '\0';

	for ( k = 0; k < 256; k++ )
		pParams->paCustomizedFont_CharSet[k] = 0;


	if ( T_INT_LITERAL != pParams->myToken.Type )
	{
		snprintf(pParams->szError, 8192, "ERROR encodingobj: expected T_INT_LITERAL; found token no. pParams->myToken.Type.\n");
		myShowErrorMessage(pParams, pParams->szError, 1);
		#if defined(MYDEBUG_PRINT_ALL)
		PrintToken(&(pParams->myToken), '\t', ' ', 1);
		#endif
		return 0;
	}
	pParams->nCurrentParsingObj = pParams->myToken.vInt;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_ENCODINGOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	GetNextToken(pParams);

	//if (!match(pParams, T INT LITERAL, "encodingobj")
	// return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_ENCODINGOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_INT_LITERAL, "encodingobj") )
		return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_ENCODINGOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_KW_OBJ, "encodingobj") )
		return 0;

	if ( !encodingobjbody(pParams) )
		return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_ENCODINGOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_KW_ENDOBJ, "encodingobj") )
		return 0;

	// MacRomanEncoding, MacExpertEncoding, or WinAnsiEncoding
	if ( strncmp(pParams->szTemp, "WinAnsiEncoding", strnlen(pParams->szTemp, 4096) + 1) == 0 )
	{
		for ( k = 0; k < 256; k++ )
		{
			if ( pParams->paCustomizedFont_CharSet[k] == 0 )
			{
				pParams->paCustomizedFont_CharSet[k] = pParams->aWIN_CharSet[k];
			}
		}
	}
	else if ( strncmp(pParams->szTemp, "MacRomanEncoding", strnlen(pParams->szTemp, 4096) + 1) == 0 )
	{
		for ( k = 0; k < 256; k++ )
		{
			if ( pParams->paCustomizedFont_CharSet[k] == 0 )
				pParams->paCustomizedFont_CharSet[k] = pParams->aMAC_CharSet[k];
		}
	}
	else if ( strncmp(pParams->szTemp, "MacExpertEncoding", strnlen(pParams->szTemp, 4096) + 1) == 0 )
	{
		for ( k = 0; k < 256; k++ )
		{
			if ( pParams->paCustomizedFont_CharSet[k] == 0 )
				pParams->paCustomizedFont_CharSet[k] = pParams->aMACEXP_CharSet[k];
		}
	}
	else
	{
		for ( k = 0; k < 256; k++ )
		{
			if ( pParams->paCustomizedFont_CharSet[k] == 0 )
				pParams->paCustomizedFont_CharSet[k] = pParams->aSTD_CharSet[k];
		}
	}

	pParams->pCurrentEncodingArray = &(pParams->paCustomizedFont_CharSet[0]);

	return 1;
}

//encodingobjbody: T NAME | T DICT BEGIN encodingobjdictitems T DICT END;
int encodingobjbody(Params *pParams)
{
	if ( pParams->myToken.Type == T_NAME )
	{
		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_ENCODINGOBJ)
		PrintToken(&(pParams->myToken), ' ', ' ', 1);
		#endif

		// MacRomanEncoding, MacExpertEncoding, or WinAnsiEncoding
		if ( strncmp(pParams->szTemp, "WinAnsiEncoding", strnlen(pParams->myToken.vString, 4096) + 1) == 0 )
		{
			pParams->pCurrentEncodingArray = &(pParams->aWIN_CharSet[0]);
		}
		else if ( strncmp(pParams->szTemp, "MacRomanEncoding", strnlen(pParams->myToken.vString, 4096) + 1) == 0 )
		{
			pParams->pCurrentEncodingArray = &(pParams->aMAC_CharSet[0]);
		}
		else if ( strncmp(pParams->szTemp, "MacExpertEncoding", strnlen(pParams->myToken.vString, 4096) + 1) == 0 )
		{
			pParams->pCurrentEncodingArray = &(pParams->aMACEXP_CharSet[0]);
		}
		else
		{
			pParams->pCurrentEncodingArray = &(pParams->aSTD_CharSet[0]);
		}

		GetNextToken(pParams);
	}
	else if ( pParams->myToken.Type == T_DICT_BEGIN )
	{
		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_ENCODINGOBJ)
		PrintToken(&(pParams->myToken), ' ', ' ', 1);
		#endif

		GetNextToken(pParams);

		pParams->szTemp[0] = '\0';
		if ( !encodingobjdictitems(pParams) )
			return 0;

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_ENCODINGOBJ)
		PrintToken(&(pParams->myToken), ' ', ' ', 1);
		#endif

		if ( !match(pParams, T_DICT_END, "encodingobjbody") )
		{
			return 0;
		}
	}
	else
	{
		snprintf(pParams->szError, 8192, "ERROR encodingobjbody: Expected one of these tokens: T_NAME, TDICT_BEGIN; found TOKEN no. %d instead:\n", pParams->myToken.Type);
		myShowErrorMessage(pParams, pParams->szError, 1);
		#if defined(MYDEBUG_PRINT_ALL)
		PrintToken(&(pParams->myToken), ' ', ' ', 1);
		#endif
		return 0;
	}

	return 1;
}

int encodingobjdictitems(Params *pParams)
{
	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_ENCODINGOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	while ( pParams->myToken.Type == T_NAME )
	{
		strncpy(pParams->szCurrKeyName, pParams->myToken.vString, strnlen(pParams->myToken.vString, 4096) + 1);

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_ENCODINGOBJ)
		wprintf(L"\tencodingobjdictitems -> pParams->szCurrKeyName = <%s>\n", pParams->szCurrKeyName);
		#endif

		GetNextToken(pParams);

		if ( !encodingobjdictitemskeyvalues(pParams) )
			return 0;
	}

	return 1;
}

//encodingobjdictitemskeyvalues: T NAME
//                              | T_INT_LITERAL
//                              | encodingobjarray
//                              ;
int encodingobjdictitemskeyvalues(Params *pParams)
{
	if ( T_NAME == pParams->myToken.Type )
	{
		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_ENCODINGOBJ)
		PrintToken(&(pParams->myToken), ' ', ' ', 1);
		#endif

		if ( strncmp(pParams->szCurrKeyName, "BaseEncoding", 1024) == 0 )
		{
			strncpy(pParams->szTemp, pParams->myToken.vString, strnlen(pParams->myToken.vString, 4096) + 1);
		}

		GetNextToken(pParams);
	}
	else if (T_INT_LITERAL == pParams->myToken.Type || T_REAL_LITERAL == pParams->myToken.Type)
	{
		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_ENCODINGOBJ)
		PrintToken(&(pParams->myToken), ' ', ' ', 1);
		#endif

		GetNextToken(pParams);
	}
	else
	{
		if ( !encodingobjarray(pParams) )
			return 0;
	}

	return 1;
}

//encodingobjarray: T QOPAREN {T INT LITERAL T NAME {T NAME} T QCPAREN;
int encodingobjarray(Params *pParams)
{
	int keyValue;
	int nRes;
	uint32_t nData;
	uint32_t nDataSize;
	uint32_t bContentAlreadyProcessed;
	size_t len;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_ENCODINGOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_QOPAREN, "encodingobjarray") )
	{
		return 0;
	}

	while ( pParams->myToken.Type == T_INT_LITERAL )
	{
		keyValue = pParams->myToken.vInt;

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_ENCODINGOBJ)
		PrintToken(&(pParams->myToken), ' ', ' ', 1);
		#endif

		GetNextToken(pParams);

		if ( pParams->myToken.Type != T_NAME )
		{
			snprintf(pParams->szError, 8192, "ERROR encodingobjarray: Expected T_NAME, found TOKEN no. %d instead:\n", pParams->myToken.Type);
			myShowErrorMessage(pParams, pParams->szError, 1);
			#if defined(MYDEBUG_PRINT_ALL)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			return 0;
		}

		len = strnlen(pParams->myToken.vString, 4096);
		nRes = htFind(&(pParams->myCharSetHashTable), pParams->myToken.vString, len + sizeof(char), (void*)&nData, &nDataSize, &bContentAlreadyProcessed);
		if ( nRes >= 0 ) // FOUND
		{
			pParams->paCustomizedFont_CharSet[keyValue] = nData;

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_ENCODINGOBJ)
			wprintf(L"\tencodingobjarray KEY -> '%s' -> Value = %d -> char = '%lc'\n", pParams->myToken.vString, keyValue, (wchar_t)pParams->paCustomizedFont_CharSet[keyValue]);
			#endif
		}
		else
		{
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_ENCODINGOBJ)
			wprintf(L"encodingobjarray -> WARNING: KEY '%s' NOT FOUND\n", pParams->myToken.vString);
			#endif
			pParams->paCustomizedFont_CharSet[keyValue] = L' ';
		}

		GetNextToken(pParams);

		while ( pParams->myToken.Type == T_NAME )
		{
			keyValue++;

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_ENCODINGOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			len = strnlen(pParams->myToken.vString, 4096);
			nRes = htFind(&(pParams->myCharSetHashTable), pParams->myToken.vString, len + sizeof(char), (void*)&nData, &nDataSize, &bContentAlreadyProcessed);
			if ( nRes >= 0 ) // TROVATO
			{
				pParams->paCustomizedFont_CharSet[keyValue] = nData;

				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_ENCODINGOBJ)
				wprintf(L"\tencodingobjarray KEY -> '%s' -> Value = %d -> char = '%lc'\n", pParams->myToken.vString, keyValue, (wchar_t)pParams->paCustomizedFont_CharSet[keyValue]);
				#endif
			}
			else
			{
				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_ENCODINGOBJ)
				wprintf(L"encodingobjarray -> WARNING: KEY(%d) '%s' NOT FOUND\n", keyValue, pParams->myToken.vString);
				#endif
				pParams->paCustomizedFont_CharSet[keyValue] = L' ';
			}

			GetNextToken(pParams);
		}
	}

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_ENCODINGOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_QCPAREN, "encodingobjarray") )
	{
		return 0;
	}

	return 1;
}

//xrefstream obj: T INT LITERAL T INT LITERAL T KW OBJ xrefstream objbody T KW ENDOBJ
int xrefstream_obj(Params *pParams)
{
	pParams->nCountDecodeParams = pParams->nCountFilters = 0;

	pParams->myPdfTrailer.Prev = 0;
	//pParams->myPdfTrailer. Root.Number = 0;
	//pParams->myPdfTrailer. Root.Generation = 0;
	//pParams->myPdfTrailer. Size = 0;

	pParams->trailerW1 = -1;
	pParams->trailerW2 = -1;
	pParams->trailerW3 = -1;

	if ( T_INT_LITERAL != pParams->myToken.Type )
	{
		snprintf(pParams->szError, 8192, "ERROR xrefstream_obj: expected T_INT_LITERAL; found token no. pParams->myToken.Type.\n");
		myShowErrorMessage(pParams, pParams->szError, 1);
		#if defined(MYDEBUG_PRINT_ALL)
		PrintToken(&(pParams->myToken), '\t', ' ', 1);
		#endif
		return 0;
	}
	pParams->nCurrentParsingObj = pParams->myToken.vInt;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	GetNextToken(pParams);

	//if (!match(pParams, T INT LITERAL, "xrefstream obj")
	// return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_INT_LITERAL, "xrefstream_obj") )
		return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_KW_OBJ, "xrefstream_obj") )
		return 0;

	if ( !xrefstream_objbody(pParams) )
		return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_KW_ENDOBJ, "xrefstream_obj") )
		return 0;


	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
	wprintf(L"\n\n");
	#endif

	if ( !(pParams->bStreamLengthIsPresent) )
	{
		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
		wprintf(L"ERROR xrefstream_obj: the 'Lenght' key is missing.\n");
		#endif

		snprintf(pParams->szError, 8192, "ERROR xrefstream_obj: the 'Length' key is missing.\n");
		myShowErrorMessage(pParams, pParams->szError, 1);
		return 0;
	}

	if ( NULL != pParams->myDataDecodeParams.pszKey )
	{
		free(pParams->myDataDecodeParams.pszKey);
		pParams->myDataDecodeParams.pszKey = NULL;
	}


	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
	wprintf(L"\n\nOK xrefstream_obj, STARTING TO SET THE DATA...\n\n");
	#endif


	if ( pParams->queueTrailerW.count != 3 )
	{
		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
		wprintf(L"ERROR xrefstream_obj: the 'W' key is missing.\n");
		#endif

		snprintf(pParams->szError, 8192, "ERROR xrefstream_obj: the 'W' key is missing.\n");
		myShowErrorMessage(pParams, pParams->szError, 1);
		return 0;
	}
	myintqueuelist_Dequeue(&(pParams->queueTrailerW), &(pParams->trailerW3) );
	myintqueuelist_Dequeue(&(pParams->queueTrailerW), &(pParams->trailerW2) );
	myintqueuelist_Dequeue(&(pParams->queueTrailerW), &(pParams->trailerW1) );

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
	wprintf(L"\txrefstream_obj: pParams->trailerW1 = %d, pParams->trailerW2 = %d, pParams->trailerW3 = %d\n", pParams->trailerW1, pParams->trailerW2, pParams->trailerW3);
	wprintf(L"\txrefstream_obj: pParams->queueTrailerIndex.count = %d\n", pParams->queueTrailerIndex.count);

	wprintf(L"[DUMP Before Index] Size=%d, queueTrailerIndex.count=%d\n", pParams->myPdfTrailer.Size, pParams->queueTrailerIndex.count);
	#endif

	if ( pParams->queueTrailerIndex.count <= 0 )
	{
		pParams->myPdfTrailer.indexArraySize = 1;
		if ( NULL != pParams->myPdfTrailer.pIndexArray )
		{
			free(pParams->myPdfTrailer.pIndexArray);
			pParams->myPdfTrailer.pIndexArray = NULL;
		}

		pParams->myPdfTrailer.pIndexArray = (TrailerIndex**)malloc(sizeof(TrailerIndex*));
		if ( NULL == pParams->myPdfTrailer.pIndexArray )
		{
			snprintf(pParams->szError, 8192, "ERROR refstream_obj: unable to allocate memory for pParams->myPdfTrailer.pIndexArray.\n");
			myShowErrorMessage(pParams, pParams->szError, 1);
			return 0;
		}

		pParams->myPdfTrailer.pIndexArray[0] = (TrailerIndex*)malloc(sizeof(TrailerIndex));
		if ( NULL == pParams->myPdfTrailer.pIndexArray[0] )
		{
			snprintf(pParams->szError, 8192, "ERROR refstream_obj: unable to allocate memory for pParams->myPdfTrailer.pIndexArray[0].\n");
			myShowErrorMessage(pParams, pParams->szError, 1);
			return 0;
		}
		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
		else
		{
			wprintf(L"\tSUCCESSFULLY ALLOCATED %lu BYTES FOR pParams->myPdfTrailer.pIndexArray[0]\n", sizeof(TrailerIndex));
		}
		#endif

		pParams->myPdfTrailer.pIndexArray[0]->FirstObjNumber = 0;
		pParams->myPdfTrailer.pIndexArray[0]->NumberOfEntries = pParams->myPdfTrailer.Size;

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
		wprintf(L"\txrefstream_obj: pParams->myPdfTrailer.pIndexArray[0]->FirstObjNumber = %d, pParams->myPdfTrailer.pIndexArray[0]->NumberOfEntries = %d\n", pParams->myPdfTrailer.pIndexArray[0]->FirstObjNumber, pParams->myPdfTrailer.pIndexArray[0]->NumberOfEntries);
		wprintf(L"[DUMP After Index] First=%d, NumberOfEntries=%d\n",
				pParams->myPdfTrailer.pIndexArray[0]->FirstObjNumber,
				pParams->myPdfTrailer.pIndexArray[0]->NumberOfEntries);
		#endif
	}
	else
	{
		int num1;
		int num2;
		int myIdx;

		if ( pParams->queueTrailerIndex.count % 2 != 0 )
		{
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
			wprintf(L"ERROR refstream_obj: pParams->myPdfTrailer.pIndexArray must contain an even number of integer pairs.\n");
			#endif

			snprintf(pParams->szError, 8192, "ERROR refstream_obj: pParams->myPdfTrailer.pIndexArray must contain an even number of integer pairs.\n");
			myShowErrorMessage(pParams, pParams->szError, 1);
			return 0;
		}

		pParams->myPdfTrailer.indexArraySize = pParams->queueTrailerIndex.count / 2;

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
		wprintf(L"\txrefstream_obj: pParams->myPdfTrailer.indexArraySize(2) = %d\n", pParams->myPdfTrailer.indexArraySize);
		#endif

		if ( NULL != pParams->myPdfTrailer.pIndexArray )
		{
			free(pParams->myPdfTrailer.pIndexArray);
			pParams->myPdfTrailer.pIndexArray = NULL;
		}

		pParams->myPdfTrailer.pIndexArray = (TrailerIndex**)malloc(sizeof(TrailerIndex*) * pParams->myPdfTrailer.indexArraySize);
		if ( NULL == pParams->myPdfTrailer.pIndexArray )
		{
			snprintf(pParams->szError, 8192, "ERROR refstream_obj 1: unable to allocate memory for pParams->myPdfTrailer.pIndexArray.\n");
			myShowErrorMessage(pParams, pParams->szError, 1);
			return 0;
		}
		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
		else
		{
			wprintf(L"\tSUCCESSFULLY ALLOCATED %lu BYTES FOR pParams->myPdfTrailer.pIndexArray\n", sizeof(TrailerIndex*) * pParams->myPdfTrailer.indexArraySize);
		}
		#endif

		myIdx = 0;
		while ( myintqueuelist_Dequeue( &(pParams->queueTrailerIndex), &num2) )
		{
			myintqueuelist_Dequeue( &(pParams->queueTrailerIndex), &num1);

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
			wprintf(L"\txrefstream_obj: myIdx = %d -> num1 = %d, num2 = %d\n", myIdx, num1, num2);
			#endif

			pParams->myPdfTrailer.pIndexArray[myIdx] = (TrailerIndex*)malloc(sizeof(TrailerIndex));
			if ( NULL == pParams->myPdfTrailer.pIndexArray[myIdx] )
			{
				snprintf(pParams->szError, 8192, "ERROR refstream_obj 2: unable to allocate memory for pParams->myPdfTrailer.pIndexArray.\n");
				myShowErrorMessage(pParams, pParams->szError, 1);
				return 0;
			}
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
			else
			{
				wprintf(L"\tSUCCESSFULLY ALLOCATED %lu BYTES FOR pParams->myPdfTrailer.pIndexArray[%d]\n", sizeof(TrailerIndex), myIdx);
			}
			#endif

			pParams->myPdfTrailer.pIndexArray[myIdx]->FirstObjNumber = num2;
			pParams->myPdfTrailer.pIndexArray[myIdx]->NumberOfEntries = num1;

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
			wprintf(L"\txrefstream_obj: pParams->myPdfTrailer.pIndexArray[%d]->FirstObjNumber = %d, pParams->myPdfTrailer.pIndexArray[%d]->NumberOfEntries = %d\n", myIdx, pParams->myPdfTrailer.pIndexArray[myIdx]->FirstObjNumber, myIdx, pParams->myPdfTrailer.pIndexArray[myIdx]->NumberOfEntries);
			#endif

			myIdx++;
		}
	}

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
	wprintf(L"\n=== xrefstream_obj DEBUG ===\n");
	wprintf(L"Size = %d\n", pParams->myPdfTrailer.Size);
	wprintf(L"queueTrailerIndex.count = %d\n", pParams->queueTrailerIndex.count);
	wprintf(L"W = [%d %d %d]\n", pParams->trailerW1, pParams->trailerW2, pParams->trailerW3);
	for ( int i = 0; i < pParams->myPdfTrailer.indexArraySize; i++ )
	{
		wprintf(L"  Index[%d]: First=%d, NumberOfEntries=%d\n",
				i,
				pParams->myPdfTrailer.pIndexArray[i]->FirstObjNumber,
				pParams->myPdfTrailer.pIndexArray[i]->NumberOfEntries);
	}
	wprintf(L"=== END DEBUG ===\n\n");
	#endif

	myintqueuelist_Free( &(pParams->queueTrailerIndex) );
	myintqueuelist_Free( &(pParams->queueTrailerW) );

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
	wprintf(L"\n\nOK xrefstream_obj, OK, ALL DATA SET CORRECTLY:\n");
	wprintf(L"\tpParams->myPdfTrailer.Prev = %d\n", pParams->myPdfTrailer.Prev);
	wprintf(L"\tpParams->myPdfTrailer.Root.Number = %d\n", pParams->myPdfTrailer.Root.Number);
	wprintf(L"\tpParams->myPdfTrailer.Root.Generation = %d\n", pParams->myPdfTrailer.Root.Generation);
	wprintf(L"\tpParams->myPdfTrailer.Size = %d\n\n", pParams->myPdfTrailer.Size);

	wprintf(L"[DUMP End xrefstream_obj] Size=%d, Index[0].First=%d, Index[0].NumberOfEntries=%d\n",
			pParams->myPdfTrailer.Size,
			pParams->myPdfTrailer.pIndexArray[0]->FirstObjNumber,
			pParams->myPdfTrailer.pIndexArray[0]->NumberOfEntries);
	#endif

	return 1;
}

// xrefstream objbody: T DICT BEGIN xrefstream streamdictitems T DICT END T KW STREAM T STREAM T KW ENDSTREAM;
int xrefstream_objbody(Params *pParams)
{
	int retValue = 1;

	pParams->CurrentContent.bExternalFile = 0;
	pParams->CurrentContent.Offset = 0;
	pParams->CurrentContent.LengthFromPdf = 0;
	pParams->bStreamLengthIsPresent = 0;

	pParams->myDataDecodeParams.numFilter = 0;
	pParams->myDataDecodeParams.pszKey = NULL;

	mystringqueuelist_Init(&(pParams->CurrentContent.queueFilters));

	mydictionaryqueuelist_Init(&(pParams->CurrentContent.decodeParms), 1, 1);

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_DICT_BEGIN, "xrefstream_objbody") )
	{
		retValue = 0;
		goto uscita;
	}

	if ( !xrefstream_streamdictitems(pParams) )
	{
		retValue = 0;
		goto uscita;
	}

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_DICT_END, "xrefstream_objbody") )
	{
		retValue = 0;
		goto uscita;
	}

	if ( pParams->myToken.Type != T_KW_STREAM )
	{
		snprintf(pParams->szError, 8192, "ERROR xrefstream_objbody: Expected token T_KW_STREAM, found TOKEN no. %d\n", pParams->myToken.Type);
		myShowErrorMessage(pParams, pParams->szError, 1);
		#if defined(MYDEBUG_PRINT_ALL)
		PrintToken(&(pParams->myToken), ' ', ' ', 1);
		#endif
		retValue = 0;
		goto uscita;
	}

	pParams->CurrentContent.Offset = pParams->nNumBytesReadFromCurrentStream;
	pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.StreamOffset = pParams->CurrentContent.Offset;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	//GetNextToken(pParams);
	if ( fseek(pParams->fp, pParams->CurrentContent.Offset + pParams->CurrentContent.LengthFromPdf, SEEK_SET) != 0 )
	{
		snprintf(pParams->szError, 8192, "ERROR xrefstream_objbody: fseek\n");
		myShowErrorMessage(pParams, pParams->szError, 1);
		retValue = 0;
		goto uscita;
	}

	pParams->blockLen = (pParams->pMyBlockSrc = NULL, fread(pParams->myBlock, 1, BLOCK_SIZE, pParams->fp));
	if ( pParams->blockLen == 0 )
	{
		pParams->myToken.Type = T_EOF;
		retValue = 0;
		goto uscita;
	}
	pParams->blockCurPos = 0;

	GetNextToken(pParams);

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_KW_ENDSTREAM, "xrefstream_objbody") )
	{
		retValue = 0;
		goto uscita;
	}

	if ( pParams->nCountDecodeParams > 0 )
	{
		if ( pParams->nCountDecodeParams != pParams->nCountFilters )
		{
			snprintf(pParams->szError, 8192, "ERROR parsing xrefstream_objbody: the number of DecodeParams(%d) does not match the number of Filters(%d)\n", pParams->nCountDecodeParams, pParams->nCountFilters);
			myShowErrorMessage(pParams, pParams->szError, 1);
			retValue = 0;
			goto uscita;
		}
	}

uscita:

	return retValue;
}

// xrefstream streamdictitems: {T NAME xrefstream keyvalue};
int xrefstream_streamdictitems(Params *pParams)
{
	while ( pParams->myToken.Type ==  T_NAME )
	{
		strncpy(pParams->szCurrKeyName, pParams->myToken.vString, strnlen(pParams->myToken.vString, 4096) + 1);

		if ( strncmp(pParams->szCurrKeyName, "Length", 1024) == 0 )
			pParams->bStreamLengthIsPresent = 1;

		if ( strncmp(pParams->szCurrKeyName, "F", 1024) == 0 )
			pParams->CurrentContent.bExternalFile = 1;

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
		PrintToken(&(pParams->myToken), ' ', ' ', 1);
		#endif

		GetNextToken(pParams);

		if ( !xrefstream_keyvalue(pParams) )
			return 0;
	}

	return 1;
}

/*
xrefstream_keyvalue : T_INT_LITERAL [ T_INT_LITERAL T_KW_R ]
                | T_NAME
                | T_STRING_LITERAL
                | T_STRING_HEXADECIMAL
                | TSTRING
                | xrefstream_keyarray
                | xrefstream_keydict
                ;
*/
int xrefstream_keyvalue(Params *pParams)
{
	int n1 = -1;
	int n2 = -1;

	switch ( pParams->myToken.Type )
	{
		case T_INT_LITERAL:
			n1 = pParams->myToken.vInt;

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			GetNextToken(pParams);

			if ( pParams->myToken.Type == T_INT_LITERAL)
			{
				n2 = pParams->myToken.vInt;

				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
				PrintToken(&(pParams->myToken), ' ', ' ', 1);
				#endif

				GetNextToken(pParams);

				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
				PrintToken(&(pParams->myToken), ' ', ' ', 1);
				#endif

				if ( !match(pParams, T_KW_R, "xrefstream_keyvalue") )
					return 0;
			}
			if ( n2 < 0 )
			{
				if ( strncmp(pParams->szCurrKeyName, "Length", 1024) == 0 )
				{
					pParams->CurrentContent.LengthFromPdf = n1;
				}
				else if ( strncmp(pParams->szCurrKeyName, "Prev", 1024) == 0 )
				{
					pParams->myPdfTrailer.Prev = n1;
				}
				else if ( strncmp(pParams->szCurrKeyName, "Size", 1024) == 0 )
				{
					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
					wprintf(L"[DUMP Size] n1=%d, bIsLastTrailer=%d, SizeFirst=%d\n",
							n1, pParams->bIsLastTrailer, pParams->myPdfTrailer.Size);
					#endif
					if ( pParams->bIsLastTrailer )
					{
						pParams->myPdfTrailer.Size = n1;
						#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
						wprintf(L"[DUMP Size] SizeFollow=%d\n", pParams->myPdfTrailer.Size);
						#endif
					}
				}
			}
			else
			{
				if ( strncmp(pParams->szCurrKeyName, "Length", 1024) == 0 )
				{
					pParams->CurrentContent.LengthFromPdf = 0;

					if ( !ParseLengthObject(pParams, n1) )
					{
						snprintf(pParams->szError, 8192, "ERROR xrefstream_keyvalue: ParseLengthObject: streamobj number %d\n", n1);
						myShowErrorMessage(pParams, pParams->szError, 1);
						return 0;
					}

					pParams->CurrentContent.LengthFromPdf = pParams->nCurrentStreamLenghtFromObjNum;
				}
				else if ( strncmp(pParams->szCurrKeyName, "Root", 1024) == 0 )
				{
					pParams->myPdfTrailer.Root.Number = n1;
					pParams->myPdfTrailer.Root.Generation = n2;
				}
				else if ( strncmp(pParams->szCurrKeyName, "Info", 1024) == 0 )
				{
					if ( pParams->myPdfTrailer.Info.Number <= 0 )
					{
						pParams->myPdfTrailer.Info.Number = n1;
						pParams->myPdfTrailer.Info.Generation = n2;
					}
				}
			}
			break;
		case T_NAME:
			if ( (strncmp(pParams->szCurrKeyName, "Filter", 1024) == 0) || (strncmp(pParams->szCurrKeyName, "FFilter", 1024) == 0) )
			{
				if ( strncmp(pParams->myToken.vString, "FlateDecode", 1024) != 0 )
				{
					snprintf(pParams->szError, 8192, "ERROR xrefstream_keyvalue(bStreamStateToUnicode): Filters other than FlateDecode are not supported in this version of the program.\n");
					myShowErrorMessage(pParams, pParams->szError, 1);
					return 0;
				}

				mystringqueuelist_Enqueue(&(pParams->CurrentContent.queueFilters), pParams->myToken.vString);
				if ( (strncmp(pParams->szCurrKeyName, "FFilter", 1024) == 0) )
					pParams->CurrentContent.bExternalFile = 1;
				pParams->nCountFilters++;
			}

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			GetNextToken(pParams);
			break;
		case T_STRING_LITERAL: 
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			// LET'S IGNORE
			GetNextToken(pParams);
			break;
		case T_STRING_HEXADECIMAL: 
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			// LET'S IGNORE
			GetNextToken(pParams);
			break;
		case T_STRING: 
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			// LET'S IGNORE
			GetNextToken(pParams);
			break;
		case T_KW_TRUE:        
		case T_KW_FALSE:       
		case T_REAL_LITERAL:   
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			// LET'S IGNORE
			GetNextToken(pParams);
			break;
		case T_QOPAREN:
			if ( !xrefstream_keyarray(pParams) )
				return 0;
			break;
		case T_DICT_BEGIN:
			if ( !xrefstream_keydict(pParams) )
				return 0;
			if ( (strncmp(pParams->szCurrKeyName, "DecodeParms", 1024) == 0) || (strncmp(pParams->szCurrKeyName, "FDecodeParms", 1024) == 0) )
				pParams->nCountDecodeParams++;
			break;
		default:
			snprintf(pParams->szError, 8192, "ERROR xrefstream_keyvalue: Expected one of these tokens: T_INT_LITERAL, T_NAME, T_QOPAREN, TDICT_BEGIN; found TOKEN no. %d instead\n", pParams->myToken.Type);
			myShowErrorMessage(pParams, pParams->szError, 1);
			#if defined(MYDEBUG_PRINT_ALL)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			return 0;
			break;
	}

	return 1;
}

int xrefstream_keyarray(Params *pParams)
{
	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_QOPAREN, "xrefstream_keyarray") )
		return 0;

	switch ( pParams->myToken.Type )
	{
		case T_INT_LITERAL:
			while ( T_INT_LITERAL == pParams->myToken.Type )
			{
				if ( strncmp(pParams->szCurrKeyName, "Index", 1024) == 0 )
				{
					myintqueuelist_Enqueue(	&(pParams->queueTrailerIndex), pParams->myToken.vInt);
				}
				else if ( strncmp(pParams->szCurrKeyName, "W", 1024) == 0 )
				{
					myintqueuelist_Enqueue(	&(pParams->queueTrailerW), pParams->myToken.vInt);
				}

				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
				wprintf(L"xrefstream_keyarray -> ");
				PrintToken(&(pParams->myToken), ' ', ' ', 1);
				#endif

				GetNextToken(pParams);
			}
			break;
		case T_STRING_HEXADECIMAL:
				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
				PrintToken(&(pParams->myToken), ' ', ' ', 1);
				#endif

				if ( !match(pParams, T_STRING_HEXADECIMAL, "xrefstream_keyarray") )
					return 0;

				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
				PrintToken(&(pParams->myToken), ' ', ' ', 1);
				#endif

				if ( !match(pParams, T_STRING_HEXADECIMAL, "xrefstream_keyarray") )
					return 0;
			break;
		case T_NAME:
			while ( pParams->myToken.Type == T_NAME )
			{
				if ( (strncmp(pParams->szCurrKeyName, "Filter", 1024) == 0) || (strncmp(pParams->szCurrKeyName, "FFilter", 1024) == 0) )
				{
					mystringqueuelist_Enqueue(&(pParams->CurrentContent.queueFilters), pParams->myToken.vString);
					if ( (strncmp(pParams->szCurrKeyName, "FFilter", 1024) == 0) )
						pParams->CurrentContent.bExternalFile = 1;
					pParams->nCountFilters++;
				}

				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
				PrintToken(&(pParams->myToken), ' ', ' ', 1);
				#endif

				GetNextToken(pParams);
			}
			break;
		case T_KW_NULL:
		case T_DICT_BEGIN:
			while ( pParams->myToken.Type == T_KW_NULL || pParams->myToken.Type == T_DICT_BEGIN )
			{
				if ( pParams->myToken.Type == T_DICT_BEGIN )
				{
					if ( !xrefstream_keydict(pParams) )
						return 0;
					pParams->myDataDecodeParams.numFilter++;

					pParams->nCountDecodeParams++;
				}

				if (pParams->myToken.Type == T_KW_NULL)
				{
					pParams->myDataDecodeParams.tok.Type = T_KW_NULL;

					if ( NULL != pParams->myDataDecodeParams.pszKey )
					{
						free(pParams->myDataDecodeParams.pszKey);
						pParams->myDataDecodeParams.pszKey = NULL;
					}
					mydictionaryqueuelist_Enqueue(&(pParams->CurrentContent.decodeParms), &(pParams->myDataDecodeParams));

					pParams->myDataDecodeParams.numFilter++;

					pParams->nCountDecodeParams++;

					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
					PrintToken(&(pParams->myToken), ' ', ' ', 1);
					#endif

					GetNextToken(pParams);
				}
			}
			break;
		default:
			snprintf(pParams->szError, 8192, "ERROR xrefstream_keyarray: Expected one of these tokens: T_INT_LITERAL, T_NAME, T_KW_NULL, TDICT_BEGIN; found TOKEN no. %d instead\n", pParams->myToken.Type);
			myShowErrorMessage(pParams, pParams->szError, 1);
			#if defined(MYDEBUG_PRINT_ALL)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			return 0;
			break;
	}

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_QCPAREN, "xrefstream_keyarray") )
	{
		return 0;
	}

	return 1;
}

// xrefstream keydict: T DICT BEGIN T NAME xrefstream keyvaluein {ternal T NAME xrefstream keyvalueinternal} T DICT END;
int xrefstream_keydict(Params *pParams)
{
	int len = 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_DICT_BEGIN, "xrefstream_keydict") )
		return 0;

	if ( T_NAME != pParams->myToken.Type )
		return 0;

	if ( NULL != pParams->myDataDecodeParams.pszKey )
	{
		free(pParams->myDataDecodeParams.pszKey);
		pParams->myDataDecodeParams.pszKey = NULL;
	}

	len = strnlen(pParams->myToken.vString, 1024);
	pParams->myDataDecodeParams.pszKey = (char*)malloc(sizeof(char) * len + sizeof(char));
	if ( NULL == pParams->myDataDecodeParams.pszKey )
	{
		snprintf(pParams->szError, 8192, "ERROR xrefstream_keydict: unable to allocate %lu bytes of memory for pParams->myDataDecodeParams.pszKey\n", sizeof(char) * len + sizeof(char));
		myShowErrorMessage(pParams, pParams->szError, 1);
		return 0;
	}
	strncpy(pParams->myDataDecodeParams.pszKey, pParams->myToken.vString, len + sizeof(char));

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	GetNextToken(pParams);

	if ( !xrefstream_keyvalueinternal(pParams) )
		return 0;

	while ( pParams->myToken.Type == T_NAME )
	{
		if ( NULL != pParams->myDataDecodeParams.pszKey )
		{
			free(pParams->myDataDecodeParams.pszKey);
			pParams->myDataDecodeParams.pszKey = NULL;
		}
		len = strnlen(pParams->myToken.vString, 1024);
		pParams->myDataDecodeParams.pszKey = (char*)malloc(sizeof(char) * len + sizeof(char));
		if ( NULL == pParams->myDataDecodeParams.pszKey )
		{
			snprintf(pParams->szError, 8192, "ERROR xrefstream_keydict: unable to allocate %lu bytes of memory for pParams->myDataDecodeParams.pszKey\n", sizeof(char) * len + sizeof(char));
			myShowErrorMessage(pParams, pParams->szError, 1);
			return 0;
		}
		strncpy(pParams->myDataDecodeParams.pszKey, pParams->myToken.vString, len + sizeof(char));

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
		PrintToken(&(pParams->myToken), ' ', ' ', 1);
		#endif

		GetNextToken(pParams);

		if ( !xrefstream_keyvalueinternal(pParams) )
		{
			return 0;
		}
	}

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_DICT_END, "xrefstream_keydict") )
	{
		return 0;
	}

	return 1;
}

/*
xrefstream_keyvalueinternal : T_INT_LITERAL [ T_INT_LITERAL T_KW_R ]
                        | T_NAME
                        | T_STRING_LITERAL
                        | T_STRING_HEXADECIMAL
                        | TSTRING
                        | T_KW_TRUE
                        | T_KW_FALSE
                        | T_REAL_LITERAL
                        | xrefstream_keyarrayinternal
                        | xrefstream_keydict
                        ;
*/
int xrefstream_keyvalueinternal(Params *pParams)
{
	int n1 = -1;
	int n2 = -1;

	switch ( pParams->myToken.Type )
	{
		case T_INT_LITERAL:
			n1 = pParams->myToken.vInt;

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			GetNextToken(pParams);

			if ( pParams->myToken.Type == T_INT_LITERAL)
			{
				n2 = pParams->myToken.vInt;

				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
				PrintToken(&(pParams->myToken), ' ', ' ', 1);
				#endif

				GetNextToken(pParams);

				if ( !match(pParams, T_KW_R, "xrefstream_keyvalueinternal") )
					return 0;
			}
			if ( n2 < 0 )
			{
				if ( (strncmp(pParams->szCurrKeyName, "DecodeParms", 1024) == 0) || (strncmp(pParams->szCurrKeyName, "FDecodeParms", 1024) == 0) )
				{
					pParams->myDataDecodeParams.tok.Type = T_INT_LITERAL;
					pParams->myDataDecodeParams.tok.vInt = n1;
					mydictionaryqueuelist_Enqueue(&(pParams->CurrentContent.decodeParms), &(pParams->myDataDecodeParams));
				}
			}
			break;
		case T_NAME:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			GetNextToken(pParams);
			break;
		case T_STRING_LITERAL:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			// LET'S IGNORE
			GetNextToken(pParams);
			break;
		case T_STRING_HEXADECIMAL:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			// LET'S IGNORE
			GetNextToken(pParams);
			break;
		case T_STRING:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			// LET'S IGNORE
			GetNextToken(pParams);
			break;
		case T_KW_TRUE:
		case T_KW_FALSE:
		case T_REAL_LITERAL:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			// LET'S IGNORE
			GetNextToken(pParams);
			break;
		case T_QOPAREN:
			if ( !xrefstream_keyarrayinternal(pParams) )
				return 0;
			break;
		case T_DICT_BEGIN:
			if ( !xrefstream_keydict(pParams) )
				return 0;
			break;
		default:
			snprintf(pParams->szError, 8192, "ERROR xrefstream_keyvalue: Expected one of these tokens: T_INT_LITERAL, T_NAME, T_QOPAREN, TDICT_BEGIN; found TOKEN no. %d instead\n", pParams->myToken.Type);
			myShowErrorMessage(pParams, pParams->szError, 1);
			#if defined(MYDEBUG_PRINT_ALL)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			return 0;
			break;
	}

	return 1;
}

// xrefstream keyarrayinternal
int xrefstream_keyarrayinternal(Params *pParams)
{
	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_QOPAREN, "xrefstream_keyarrayinternal") )
		return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_STRING_HEXADECIMAL, "xrefstream_keyarrayinternal") )
		return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_STRING_HEXADECIMAL, "xrefstream_keyarrayinternal") )
		return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STREAMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_QCPAREN, "xrefstream_keyarrayinternal") )
		return 0;

	return 1;
}

// ************************************************************************************************************************

// Maximum limit for indirectly addressable objects (PDF 32000-1, Annex C: 8,388,607). This prevents a corrupted
// or malicious file from causing the allocation of excessively large tables.

// Expands the object table, if necessary, to accommodate 'requiredSize' elements.
// Returns 1 on success; 0 if 'requiredSize' exceeds the limit or if there is insufficient memory.
// In the event of an error, the table remains in a consistent state: 'nObjsTableSizeFromPrescanFile' reflects only the number of initialized elements.
int EnsureObjTableSize(Params *pParams, uint32_t requiredSize)
{
	uint32_t i;
	uint32_t newSize;
	PdfObjsTableItem **newTable;
	PdfObjsTableItem *pItem;

	if ( requiredSize <= pParams->nObjsTableSizeFromPrescanFile )
		return 1;

	if ( requiredSize > VLCPDF_MAX_OBJS_TABLE_SIZE )
		return 0;

	newSize = requiredSize + 10;

	newTable = (PdfObjsTableItem **)realloc(pParams->myObjsTable, (size_t)newSize * sizeof(PdfObjsTableItem*));
	if ( NULL == newTable )
		return 0;

	// From this point on, the old pointer may no longer be valid.
	pParams->myObjsTable = newTable;

	for ( i = pParams->nObjsTableSizeFromPrescanFile; i < newSize; i++ )
	{
		pItem = (PdfObjsTableItem*)calloc(1, sizeof(PdfObjsTableItem));
		if ( NULL == pItem )
		{
			pParams->nObjsTableSizeFromPrescanFile = i;
			return 0;
		}

		pItem->Obj.Type = OBJ_TYPE_UNKNOWN;
		pItem->Obj.numObjParent = -1;
		myobjreflist_Init(&(pItem->myXObjRefList));
		myobjreflist_Init(&(pItem->myFontsRefList));
		myobjreflist_Init(&(pItem->myGsRefList));
		myintqueuelist_Init(&(pItem->queueContentsObjRefs));

		newTable[i] = pItem;
	}

	pParams->nObjsTableSizeFromPrescanFile = newSize;
	return 1;
}

int getObjStmDataFromDecodedStream(Params *pParams)
{
	int retValue = 1;

	uint32_t objNum;
	uint32_t objOffset;
	uint32_t objOffsetPrev;
	int k;
	char lexeme[1024];
	int lenLexeme;
	uint32_t idx;

	unsigned char cPrev;

	PdfIndirectObject *pArray = NULL;

	lenLexeme = 0;
	objNum = 0;
	objOffset = 0;
	objOffsetPrev = 0;
	idx = 0;

	pArray = (PdfIndirectObject*)malloc(sizeof(PdfIndirectObject) * pParams->currentObjStm.N);
	if ( NULL == pArray )
	{
		snprintf(pParams->szError, 8192, "\n\nERRORE getObjStmDataFromDecodedStream(num = %u, gen = %u): malloc failed\n", pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Number, pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Generation);
		myShowErrorMessage(pParams, pParams->szError, 1);
		retValue = 0;
		goto uscita;
	}

	cPrev = pParams->currentObjStm.pszDecodedStream[0];
	if ( cPrev < '0' || cPrev > '9' )
	{
		snprintf(pParams->szError, 8192, "ERROR getObjStmDataFromDecodedStream(num = %u, gen = %u): expected T_INT_LITERAL; found character(hex) %X.\n", pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Number, pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Generation, cPrev);
		myShowErrorMessage(pParams, pParams->szError, 1);
		{ if ( NULL != pParams->fpErrors ) PrintThisObject(pParams, pParams->nCurrentParsingObj, 1, 0, pParams->fpErrors); }
		retValue = 0;
		goto uscita;
	}
	lexeme[lenLexeme++] = cPrev;

	for ( k = 1; k < pParams->currentObjStm.First; k++ )
	{
		if ( pParams->currentObjStm.pszDecodedStream[k] >= '0' && pParams->currentObjStm.pszDecodedStream[k] <= '9' )
		{
			lexeme[lenLexeme++] = pParams->currentObjStm.pszDecodedStream[k];
			cPrev = pParams->currentObjStm.pszDecodedStream[k];
		}
		else if ( pParams->currentObjStm.pszDecodedStream[k] == ' '  ||
				pParams->currentObjStm.pszDecodedStream[k] == '\n' ||
				pParams->currentObjStm.pszDecodedStream[k] == '\r' ||
				pParams->currentObjStm.pszDecodedStream[k] == '\t' ||
				pParams->currentObjStm.pszDecodedStream[k] == '\f' )
		{
			if ( cPrev == ' ' || cPrev == '\n' || cPrev == '\r' || cPrev == '\t' || cPrev == '\f' )
			{
				snprintf(pParams->szError, 8192, "ERROR getObjStmDataFromDecodedStream(num = %u, gen = %u): expected T_INT_LITERAL; found SPACE.\n", pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Number, pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Generation);
				myShowErrorMessage(pParams, pParams->szError, 1);
				
				if ( NULL != pParams->fpErrors )
					PrintThisObject(pParams, pParams->nCurrentParsingObj, 1, 0, pParams->fpErrors);
					
				retValue = 0;
				goto uscita;
			}

			cPrev = pParams->currentObjStm.pszDecodedStream[k];

			lexeme[lenLexeme] = '\0';
			if ( 0 == objNum )
			{
				objNum = atoi(lexeme);

				if ( objNum < 1 )
				{
					snprintf(pParams->szError, 8192, "Error getObjStmDataFromDecodedStream: invalid objNum -> %d\n", objNum);
					myShowErrorMessage(pParams, pParams->szError, 1);
					retValue = 0;
					goto uscita;
				}

				if ( (uint32_t)objNum >= pParams->nObjsTableSizeFromPrescanFile )
				{
					if ( !EnsureObjTableSize(pParams, (uint32_t)objNum + 1) )
					{
						snprintf(pParams->szError, 8192, "Error getObjStmDataFromDecodedStream: unable to expand the objects table for objNum -> %d\n", objNum);
						myShowErrorMessage(pParams, pParams->szError, 1);
						retValue = 0;
						goto uscita;
					}
				}
			}
			else
			{
				objOffset = atoi(lexeme);

				pParams->myObjsTable[objNum]->Obj.Type = OBJ_TYPE_STREAM;
				pParams->myObjsTable[objNum]->Obj.Number = objNum;
				pParams->myObjsTable[objNum]->Obj.Generation = idx;
				pParams->myObjsTable[objNum]->Obj.Offset = pParams->nCurrentParsingObj; // The object number of the object stream in which this object is stored. (The generation number of the object stream shall be implicitly 0.)
				pParams->myObjsTable[objNum]->Obj.StreamOffset = objOffset;
				pParams->myObjsTable[objNum]->Obj.StreamLength = objOffset - objOffsetPrev;
				pParams->myObjsTable[objNum]->Obj.numObjParent = -1;
				pParams->myObjsTable[objNum]->Obj.genObjParent = 0;

				if ( (int)idx < pParams->currentObjStm.N )
				{
					pArray[idx].Type = OBJ_TYPE_STREAM;
					pArray[idx].Number = objNum;
					pArray[idx].Generation = idx;   // The object number of the object stream in which this object is stored. (The generation number of the object stream shall be implicitly 0.)
					pArray[idx].Offset = pParams->nCurrentParsingObj;
					pArray[idx].StreamOffset = objOffset;
					pArray[idx].StreamLength = 0;
					pArray[idx].numObjParent = -1;
					pArray[idx].genObjParent = 0;
				}
				else
				{
					snprintf(pParams->szError, 8192, "ERROR getObjStmDataFromDecodedStream(num = %u, gen = %u): N = %d; idx = %u\n", pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Number, pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Generation, pParams->currentObjStm.N, idx);
					myShowErrorMessage(pParams, pParams->szError, 1);
					retValue = 0;
					goto uscita;
				}

				idx++;

				objOffsetPrev = objOffset;

				objNum = 0;
				objOffset = 0;
			}
			lenLexeme = 0;
		}
		else
		{
			// > > DUMP of the first 100 bytes to understand what is inside < <
			uint32_t dumpLen = pParams->currentObjStm.nDecodedStreamSize < 100 ? pParams->currentObjStm.nDecodedStreamSize : 100;

			wprintf(L"\n=== getObjStmDataFromDecodedStream DUMP ===\n");

			wprintf(L"N=%d First=%u nDecodedStreamSize=%lu, k=%d\n",
				pParams->currentObjStm.N, pParams->currentObjStm.First,
				(unsigned long)pParams->currentObjStm.nDecodedStreamSize, k);

			wprintf(L"HEX (primi %u byte):\n", dumpLen);

			for ( uint32_t z = 0; z < dumpLen; z++ )
			{
				wprintf(L"%02X ", pParams->currentObjStm.pszDecodedStream[z]);
				if ( (z + 1) % 16 == 0 ) wprintf(L"\n");
			}

			wprintf(L"\nASCII:\n");

			for ( uint32_t z = 0; z < dumpLen; z++ )
			{
				unsigned char cc = pParams->currentObjStm.pszDecodedStream[z];
				if ( cc >= 32 && cc < 127 ) wprintf(L"%c", cc);
				else wprintf(L".");
			}

			wprintf(L"\n=== END DUMP ===\n\n");

			snprintf(pParams->szError, 8192, "ERROR getObjStmDataFromDecodedStream(num = %u, gen = %u): expected T_INT_LITERAL or SPACE; found character(hex) %X.\n",
					pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Number,
					pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Generation,
					pParams->currentObjStm.pszDecodedStream[k]);

			myShowErrorMessage(pParams, pParams->szError, 1);

			retValue = 0;
			goto uscita;
		}
	}

	if ( objNum != 0 || objOffset != 0 )
	{
		snprintf(pParams->szError, 8192, "ERROR getObjStmDataFromDecodedStream(num = %u, gen = %u): odd numer of integer in ObjStm Decoded Stream.\n", pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Number, pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Generation);
		myShowErrorMessage(pParams, pParams->szError, 1);
		{ if ( NULL != pParams->fpErrors ) PrintThisObject(pParams, pParams->nCurrentParsingObj, 1, 0, pParams->fpErrors); }
		retValue = 0;
		goto uscita;
	}

	if ( (int)idx != pParams->currentObjStm.N )
	{
		snprintf(pParams->szError, 8192, "ERROR getObjStmDataFromDecodedStream(num = %u, gen = %u): OBJECT COUNT MISMATCH -> N = %d; idx = %u\n", pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Number, pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Generation, pParams->currentObjStm.N, idx);
		myShowErrorMessage(pParams, pParams->szError, 1);
		retValue = 0;
		goto uscita;
	}

	if ( 1 == pParams->currentObjStm.N )
	{
		pParams->myObjsTable[pArray[0].Number]->Obj.StreamLength = pParams->currentObjStm.nDecodedStreamSize - pParams->currentObjStm.First;
	}
	else if ( pParams->currentObjStm.N > 1 )
	{
		int i;
		for ( i = 0; i < pParams->currentObjStm.N - 1; i++ )
		{
			pParams->myObjsTable[pArray[i].Number]->Obj.StreamLength = pParams->myObjsTable[pArray[i + 1].Number]->Obj.StreamOffset - pParams->myObjsTable[pArray[i].Number]->Obj.StreamOffset;
		}

		pParams->myObjsTable[pArray[i].Number]->Obj.StreamLength = pParams->currentObjStm.nDecodedStreamSize - pParams->myObjsTable[pArray[i].Number]->Obj.StreamOffset - k;
	}

	for ( uint32_t i = 0; i < idx; i++ )
	{

		if ( NULL == pParams->myObjsTable[pArray[i].Number]->Obj.pszDecodedStream )
		{
			pParams->myObjsTable[pArray[i].Number]->Obj.pszDecodedStream = (unsigned char*)malloc(sizeof(unsigned char) * pParams->myObjsTable[pArray[i].Number]->Obj.StreamLength);
			if ( NULL == pParams->myObjsTable[pArray[i].Number]->Obj.pszDecodedStream )
			{
				snprintf(pParams->szError, 8192, "ERROR getObjStmDataFromDecodedStream(num = %u, gen = %u): malloc 2 failed.\n", pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Number, pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Generation);
				myShowErrorMessage(pParams, pParams->szError, 1);
				retValue = 0;
				goto uscita;
			}
			memcpy(pParams->myObjsTable[pArray[i].Number]->Obj.pszDecodedStream, pParams->currentObjStm.pszDecodedStream + pParams->myObjsTable[pArray[i].Number]->Obj.StreamOffset + k, pParams->myObjsTable[pArray[i].Number]->Obj.StreamLength);
		}

	}

uscita:

	free(pParams->currentObjStm.pszDecodedStream);
	pParams->currentObjStm.pszDecodedStream = NULL;
	pParams->currentObjStm.nDecodedStreamSize = 0;

	if ( NULL != pArray )
	{
		free(pArray);
		pArray = NULL;
	}

	return retValue;
}

int stmobj(Params *pParams)
{
	pParams->nCountDecodeParams = pParams->nCountFilters = 0;

	if ( T_INT_LITERAL != pParams->myToken.Type )
	{
		snprintf(pParams->szError, 8192, "ERROR stmobj(num = %u, gen = %u): expected T_INT_LITERAL; found token no. %d.\n", pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Number, pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Generation, pParams->myToken.Type);
		myShowErrorMessage(pParams, pParams->szError, 1);
		#if defined(MYDEBUG_PRINT_ALL)
		PrintToken(&(pParams->myToken), '\t', ' ', 1);
		#endif
		{ if ( NULL != pParams->fpErrors ) PrintThisObject(pParams, pParams->nCurrentParsingObj, 0, 0, pParams->fpErrors); }
		return 0;
	}
	pParams->nCurrentParsingObj = pParams->myToken.vInt;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STMOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	GetNextToken(pParams);

	//if (!match(pParams, T INT LITERAL, "stmobj")
	// return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STMOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_INT_LITERAL, "stmobj") )
		return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STMOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_KW_OBJ, "stmobj") )
		return 0;

	if ( !stmobjbody(pParams) )
		return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STMOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_KW_ENDOBJ, "stmobj") )
		return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STMOBJ)
	wprintf(L"\n\n");
	#endif

	if ( !(pParams->bStreamLengthIsPresent) )
	{
		snprintf(pParams->szError, 8192, "ERROR stmobj(num = %u, gne = %u): 'Length' key not found.\n", pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Number, pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Generation);
		myShowErrorMessage(pParams, pParams->szError, 1);
		
		if ( NULL != pParams->fpErrors )
			PrintThisObject(pParams, pParams->nCurrentParsingObj, 0, 0, pParams->fpErrors);
		
		return 0;
	}

	if ( 0 == pParams->currentObjStm.N )
	{
		snprintf(pParams->szError, 8192, "ERROR parsing stmobj(num = %u, gen = %u): 'N' key not found.\n", pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Number, pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Generation);
		myShowErrorMessage(pParams, pParams->szError, 1);
		{ if ( NULL != pParams->fpErrors ) PrintThisObject(pParams, pParams->nCurrentParsingObj, 0, 0, pParams->fpErrors); }
		return 0;
	}

	if ( 0 == pParams->currentObjStm.First )
	{
		snprintf(pParams->szError, 8192, "ERROR parsing stmobj(num = %u, gen = %u): 'First' key not found.\n", pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Number, pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Generation);
		myShowErrorMessage(pParams, pParams->szError, 1);
		{ if ( NULL != pParams->fpErrors ) PrintThisObject(pParams, pParams->nCurrentParsingObj, 0, 0, pParams->fpErrors); }
		return 0;
	}

	if ( NULL != pParams->myDataDecodeParams.pszKey )
	{
		free(pParams->myDataDecodeParams.pszKey);
		pParams->myDataDecodeParams.pszKey = NULL;
	}

	return 1;
}

// stmobjbody: T DICT BEGIN stmobjstreamdictitems T DICT END T KW STREAM T STREAM T KW ENDSTREAM
int stmobjbody(Params *pParams)
{
	int retValue = 1;

	pParams->CurrentContent.bExternalFile = 0;
	pParams->CurrentContent.Offset = 0;
	pParams->CurrentContent.LengthFromPdf = 0;
	pParams->bStreamLengthIsPresent = 0;

	// Stores the object identifier that contains the stream.
	pParams->CurrentContent.ObjectNumber =	pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Number;
	pParams->CurrentContent.GenerationNumber =	pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Generation;

	pParams->myDataDecodeParams.numFilter = 0;
	pParams->myDataDecodeParams.pszKey = NULL;

	pParams->currentObjStm.N = 0;
	pParams->currentObjStm.First = 0;
	pParams->currentObjStm.Extend = 0;
	if ( NULL != pParams->currentObjStm.pszDecodedStream )
	{
		free(pParams->currentObjStm.pszDecodedStream);
		pParams->currentObjStm.pszDecodedStream = NULL;
	}
	pParams->currentObjStm.nDecodedStreamSize = 0;

	mystringqueuelist_Init(&(pParams->CurrentContent.queueFilters));

	mydictionaryqueuelist_Init(&(pParams->CurrentContent.decodeParms), 1, 1);

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STMOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_DICT_BEGIN, "stmobjbody") )
	{
		retValue = 0;
		goto uscita;
	}

	if ( !stmobjstreamdictitems(pParams) )
	{
		retValue = 0;
		goto uscita;
	}

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STMOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_DICT_END, "stmobjbody") )
	{
		retValue = 0;
		goto uscita;
	}

	if ( pParams->myToken.Type != T_KW_STREAM )
	{
		snprintf(pParams->szError, 8192, "ERROR stmobjbody(OBJ num = %u, gen = %u): Expected token T_KW_STREAM, found TOKEN no. %d\n", pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Number, pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Generation, pParams->myToken.Type);
		myShowErrorMessage(pParams, pParams->szError, 1);
		#if defined(MYDEBUG_PRINT_ALL)
		PrintToken(&(pParams->myToken), ' ', ' ', 1);
		#endif
		retValue = 0;
		goto uscita;
	}

	pParams->CurrentContent.Offset = pParams->nNumBytesReadFromCurrentStream;
	pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.StreamOffset = pParams->CurrentContent.Offset;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STMOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( fseek(pParams->fp, pParams->CurrentContent.Offset + pParams->CurrentContent.LengthFromPdf, SEEK_SET) != 0 )
	{
		snprintf(pParams->szError, 8192, "ERROR stmobjbody(OBJ num = %u, gen = %u): fseek\n", pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Number, pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Generation);
		myShowErrorMessage(pParams, pParams->szError, 1);
		wprintf(L"ERROR stmobjbody(OBJ num = %lu, gen = %lu): fseek\n", pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Number, pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Generation);
		//
		retValue = 0;
		goto uscita;
	}

	pParams->blockLen = (pParams->pMyBlockSrc = NULL, fread(pParams->myBlock, 1, BLOCK_SIZE, pParams->fp));
	if ( pParams->blockLen == 0 )
	{
		pParams->myToken.Type = T_EOF;
		retValue = 0;
		goto uscita;
	}
	pParams->blockCurPos = 0;

	GetNextToken(pParams);

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STMOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_KW_ENDSTREAM, "stmobjbody") )
	{
		retValue = 0;
		goto uscita;
	}

	if ( pParams->nCountDecodeParams > 0 )
	{
		if ( pParams->nCountDecodeParams != pParams->nCountFilters )
		{
			snprintf(pParams->szError, 8192, "ERROR parsing stmobjbody(OBJ num = %u, gen = %u): the number of DecodeParams(%d) does not match the number of Filters(%d)\n", pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Number, pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Generation, pParams->nCountDecodeParams, pParams->nCountFilters);
			myShowErrorMessage(pParams, pParams->szError, 1);
			retValue = 0;
			goto uscita;
		}
	}

	pParams->currentObjStm.pszDecodedStream = getDecodedStream(pParams, &(pParams->currentObjStm.nDecodedStreamSize), &(pParams->CurrentContent));
	if ( NULL == pParams->currentObjStm.pszDecodedStream )
	{
		snprintf(pParams->szError, 8192, "ERROR parsing stmobjbody(OBJ num = %u, gen = %u): getDecodedStream failed.\n", pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Number, pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Generation);
		myShowErrorMessage(pParams, pParams->szError, 1);
		retValue = 0;
		goto uscita;
	}

	retValue = getObjStmDataFromDecodedStream(pParams);

uscita:

	return retValue;
}

// stmobjstreamdictitems:
int stmobjstreamdictitems(Params *pParams)
{
	while ( pParams->myToken.Type ==  T_NAME )
	{
		strncpy(pParams->szCurrKeyName, pParams->myToken.vString, strnlen(pParams->myToken.vString, 4096) + 1);

		if ( strncmp(pParams->szCurrKeyName, "Length", 1024) == 0 )
			pParams->bStreamLengthIsPresent = 1;

		if ( strncmp(pParams->szCurrKeyName, "F", 1024) == 0 )
			pParams->CurrentContent.bExternalFile = 1;

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STMOBJ)
		PrintToken(&(pParams->myToken), ' ', ' ', 1);
		#endif

		GetNextToken(pParams);

		if ( !stmobjkeyvalue(pParams) )
			return 0;
	}

	return 1;
}

/*
stmobjkeyvalue : T_INT_LITERAL [ T_INT_LITERAL T_KW_R ]
                | T_NAME
                | T_STRING_LITERAL
                | T_STRING_HEXADECIMAL
                | TSTRING
                | stmkeyarray
                | stmkeydict
                ;
*/
int stmobjkeyvalue(Params *pParams)
{
	int n1 = -1;
	int n2 = -1;

	switch ( pParams->myToken.Type )
	{
		case T_INT_LITERAL:
			n1 = pParams->myToken.vInt;

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STMOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			GetNextToken(pParams);

			if ( pParams->myToken.Type == T_INT_LITERAL)
			{
				n2 = pParams->myToken.vInt;

				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STMOBJ)
				PrintToken(&(pParams->myToken), ' ', ' ', 1);
				#endif

				GetNextToken(pParams);

				if ( !match(pParams, T_KW_R, "stmobjkeyvalue") )
					return 0;
			}
			if ( n2 < 0 )
			{
				if ( strncmp(pParams->szCurrKeyName, "Length", 1024) == 0 )
				{
					pParams->CurrentContent.LengthFromPdf = n1;
				}
				else if ( strncmp(pParams->szCurrKeyName, "N", 1024) == 0 )
				{
					pParams->currentObjStm.N = n1;
				}
				else if ( strncmp(pParams->szCurrKeyName, "First", 1024) == 0 )
				{
					pParams->currentObjStm.First = n1;
				}
			}
			else
			{
				if ( strncmp(pParams->szCurrKeyName, "Length", 1024) == 0 )
				{
					pParams->CurrentContent.LengthFromPdf = 0;

					if ( !ParseLengthObject(pParams, n1) )
					{
						snprintf(pParams->szError, 8192, "ERROR stmobjkeyvalue(OBJ num = %u, gen = %u) streamobj number %u\n", pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Number, pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Generation, n1);
						myShowErrorMessage(pParams, pParams->szError, 1);
						//
						//
						return 0;
					}

					pParams->CurrentContent.LengthFromPdf = pParams->nCurrentStreamLenghtFromObjNum;
				}
				else if ( strncmp(pParams->szCurrKeyName, "N", 1024) == 0 )
				{
					if ( !ParseLengthObject(pParams, n1) )
					{
						snprintf(pParams->szError, 8192, "ERROR stmobjkeyvalue(OBJ num = %u, gen = %u) streamobj number %u\n", pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Number, pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Generation, n1);
						myShowErrorMessage(pParams, pParams->szError, 1);
						//
						//
						return 0;
					}

					pParams->currentObjStm.N = pParams->nCurrentStreamLenghtFromObjNum;
				}
				else if ( strncmp(pParams->szCurrKeyName, "First", 1024) == 0 )
				{
					if ( !ParseLengthObject(pParams, n1) )
					{
						snprintf(pParams->szError, 8192, "ERROR stmobjkeyvalue(OBJ num = %u, gen = %u) streamobj number %u\n", pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Number, pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Generation, n1);
						myShowErrorMessage(pParams, pParams->szError, 1);
						//
						//
						return 0;
					}

					pParams->currentObjStm.First = pParams->nCurrentStreamLenghtFromObjNum;
				}
				else if ( strncmp(pParams->szCurrKeyName, "Extends", 1024) == 0 )
				{
					pParams->currentObjStm.Extend = n1;
				}
			}
			break;
		case T_NAME:
			if ( (strncmp(pParams->szCurrKeyName, "Filter", 1024) == 0) || (strncmp(pParams->szCurrKeyName, "FFilter", 1024) == 0) )
			{
				if ( (strncmp(pParams->myToken.vString, "FlateDecode", 1024) == 0) )
				{
					mystringqueuelist_Enqueue(&(pParams->CurrentContent.queueFilters), pParams->myToken.vString);
					if ( (strncmp(pParams->szCurrKeyName, "FFilter", 1024) == 0) )
						pParams->CurrentContent.bExternalFile = 1;
					pParams->nCountFilters++;
				}
			}

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STMOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			GetNextToken(pParams);
			break;
		case T_STRING_LITERAL: 
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STMOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			// LET'S IGNORE
			GetNextToken(pParams);
			break;
		case T_STRING_HEXADECIMAL:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STMOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			// LET'S IGNORE
			GetNextToken(pParams);
			break;
		case T_STRING:
			// LET'S IGNORE
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STMOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			GetNextToken(pParams);
			break;
		case T_QOPAREN:
			if ( !stmobjkeyarray(pParams) )
				return 0;
			break;
		case T_DICT_BEGIN:
			if ( !stmobjkeyarray(pParams) )
				return 0;
			if ( (strncmp(pParams->szCurrKeyName, "DecodeParms", 1024) == 0) || (strncmp(pParams->szCurrKeyName, "FDecodeParms", 1024) == 0) )
				pParams->nCountDecodeParams++;
			break;
		default:
			snprintf(pParams->szError, 8192, "ERROR stmobjkeyvalue(OBJ num = %u, gen = %u): Expected one of these tokens: T_INT_LITERAL, T_NAME, T_QOPAREN, TDICT_BEGIN; found TOKEN no. %d instead\n", pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Number, pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Generation, pParams->myToken.Type);
			myShowErrorMessage(pParams, pParams->szError, 1);
			#if defined(MYDEBUG_PRINT_ALL)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			return 0;
			break;
	}

	return 1;
}

int stmobjkeyarray(Params *pParams)
{
	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STMOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_QOPAREN, "stmobjkeyarray") )
		return 0;

	switch ( pParams->myToken.Type )
	{
		case T_INT_LITERAL:
			while ( T_INT_LITERAL == pParams->myToken.Type )
			{
				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
				wprintf(L"stmobjkeyarray -> ");
				PrintToken(&(pParams->myToken), ' ', ' ', 1);
				#endif

				GetNextToken(pParams);
			}
			break;
		case T_STRING_HEXADECIMAL:
				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
				PrintToken(&(pParams->myToken), ' ', ' ', 1);
				#endif

				if ( !match(pParams, T_STRING_HEXADECIMAL, "stmobjkeyarray") )
					return 0;

				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STMOBJ) || defined(MYDEBUG_PRINT_ON_PARSE_XREF_STREAMOBJ)
				PrintToken(&(pParams->myToken), ' ', ' ', 1);
				#endif

				if ( !match(pParams, T_STRING_HEXADECIMAL, "stmobjkeyarray") )
					return 0;
			break;
		case T_NAME:
			while ( pParams->myToken.Type == T_NAME )
			{
				if ( (strncmp(pParams->szCurrKeyName, "Filter", 1024) == 0) || (strncmp(pParams->szCurrKeyName, "FFilter", 1024) == 0) )
				{
					mystringqueuelist_Enqueue(&(pParams->CurrentContent.queueFilters), pParams->myToken.vString);
					if ( (strncmp(pParams->szCurrKeyName, "FFilter", 1024) == 0) )
						pParams->CurrentContent.bExternalFile = 1;
					pParams->nCountFilters++;
				}

				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STMOBJ)
				PrintToken(&(pParams->myToken), ' ', ' ', 1);
				#endif

				GetNextToken(pParams);
			}
			break;
		case T_KW_NULL:
		case T_DICT_BEGIN:
			while ( pParams->myToken.Type == T_KW_NULL || pParams->myToken.Type == T_DICT_BEGIN )
			{
				if ( pParams->myToken.Type == T_DICT_BEGIN )
				{
					if ( !stmobjkeydict(pParams) )
						return 0;
					pParams->myDataDecodeParams.numFilter++;

					pParams->nCountDecodeParams++;
				}

				if (pParams->myToken.Type == T_KW_NULL)
				{
					pParams->myDataDecodeParams.tok.Type = T_KW_NULL;

					if ( NULL != pParams->myDataDecodeParams.pszKey )
					{
						free(pParams->myDataDecodeParams.pszKey);
						pParams->myDataDecodeParams.pszKey = NULL;
					}
					mydictionaryqueuelist_Enqueue(&(pParams->CurrentContent.decodeParms), &(pParams->myDataDecodeParams));

					pParams->myDataDecodeParams.numFilter++;

					pParams->nCountDecodeParams++;

					#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STMOBJ)
					PrintToken(&(pParams->myToken), ' ', ' ', 1);
					#endif

					GetNextToken(pParams);
				}
			}
			break;
		default:
			snprintf(pParams->szError, 8192, "ERROR stmobjkeyvalue(OBJ num = %u, gen = %u): Expected one of these tokens: T_INT_LITERAL, T_NAME, T_QOPAREN, TDICT_BEGIN; found TOKEN no. %d instead\n", pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Number, pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Generation, pParams->myToken.Type);
			myShowErrorMessage(pParams, pParams->szError, 1);
			#if defined(MYDEBUG_PRINT_ALL)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			return 0;
			break;
	}

	if ( !match(pParams, T_QCPAREN, "stmobjkeyarray") )
	{
		return 0;
	}

	return 1;
}

// stmobjkeydict: T DICT BEGIN T NAME stmobjkeyvalueinternal
int stmobjkeydict(Params *pParams)
{
	int len = 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STMOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_DICT_BEGIN, "stmobjkeydict") )
		return 0;

	if ( T_NAME != pParams->myToken.Type )
		return 0;

	if ( NULL != pParams->myDataDecodeParams.pszKey )
	{
		free(pParams->myDataDecodeParams.pszKey);
		pParams->myDataDecodeParams.pszKey = NULL;
	}

	len = strnlen(pParams->myToken.vString, 1024);
	pParams->myDataDecodeParams.pszKey = (char*)malloc(sizeof(char) * len + sizeof(char));
	if ( NULL == pParams->myDataDecodeParams.pszKey )
	{
		snprintf(pParams->szError, 8192, "ERROR stmobjkeydict(OBJ num = %u, gen = %u): unable to allocate %lu bytes of memory for pParams->myDataDecodeParams.pszKey\n", pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Number, pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Generation, sizeof(char) * len + sizeof(char));
		myShowErrorMessage(pParams, pParams->szError, 1);
		return 0;
	}
	strncpy(pParams->myDataDecodeParams.pszKey, pParams->myToken.vString, len + sizeof(char));

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STMOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	GetNextToken(pParams);

	if ( !stmobjkeyvalueinternal(pParams) )
		return 0;

	while ( pParams->myToken.Type == T_NAME )
	{
		if ( NULL != pParams->myDataDecodeParams.pszKey )
		{
			free(pParams->myDataDecodeParams.pszKey);
			pParams->myDataDecodeParams.pszKey = NULL;
		}
		len = strnlen(pParams->myToken.vString, 1024);
		pParams->myDataDecodeParams.pszKey = (char*)malloc(sizeof(char) * len + sizeof(char));
		if ( NULL == pParams->myDataDecodeParams.pszKey )
		{
			snprintf(pParams->szError, 8192, "ERROR stmobjkeydict(OBJ num = %u, gen = %u): unable to allocate %lu bytes of memory for pParams->myDataDecodeParams.pszKey\n", pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Number, pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Generation, sizeof(char) * len + sizeof(char));
			myShowErrorMessage(pParams, pParams->szError, 1);
			//
			//
			return 0;
		}
		strncpy(pParams->myDataDecodeParams.pszKey, pParams->myToken.vString, len + sizeof(char));

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STMOBJ)
		PrintToken(&(pParams->myToken), ' ', ' ', 1);
		#endif

		GetNextToken(pParams);

		if ( !stmobjkeyvalueinternal(pParams) )
		{
			return 0;
		}
	}

	if ( !match(pParams, T_DICT_END, "stmobjkeydict") )
	{
		return 0;
	}

	return 1;
}

/*
stmobjkeyvalueinternal : T_INT_LITERAL [ T_INT_LITERAL T_KW_R ]
                        | T_NAME
                        | T_STRING_LITERAL
                        | T_STRING_HEXADECIMAL
                        | TSTRING
                        | T_KW_TRUE
                        | T_KW_FALSE
                        | T_REAL_LITERAL
                        | stmobjkeyarrayinternal
                        | stmobjkeydict
                        ;
*/
int stmobjkeyvalueinternal(Params *pParams)
{
	int n1 = -1;
	int n2 = -1;

	switch ( pParams->myToken.Type )
	{
		case T_INT_LITERAL:
			n1 = pParams->myToken.vInt;

			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STMOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			GetNextToken(pParams);

			if ( pParams->myToken.Type == T_INT_LITERAL)
			{
				n2 = pParams->myToken.vInt;

				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STMOBJ)
				PrintToken(&(pParams->myToken), ' ', ' ', 1);
				#endif

				GetNextToken(pParams);

				if ( !match(pParams, T_KW_R, "stmobjkeyvalueinternal") )
					return 0;
			}
			if ( n2 < 0 )
			{
				if ( (strncmp(pParams->szCurrKeyName, "DecodeParms", 1024) == 0) || (strncmp(pParams->szCurrKeyName, "FDecodeParms", 1024) == 0) )
				{
					pParams->myDataDecodeParams.tok.Type = T_INT_LITERAL;
					pParams->myDataDecodeParams.tok.vInt = n1;
					mydictionaryqueuelist_Enqueue(&(pParams->CurrentContent.decodeParms), &(pParams->myDataDecodeParams));
				}
			}
			break;
		case T_NAME:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STMOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			GetNextToken(pParams);
			break;
		case T_STRING_LITERAL: 
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STMOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			// LET'S IGNORE
			GetNextToken(pParams);
			break;
		case T_STRING_HEXADECIMAL:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STMOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			// LET'S IGNORE
			GetNextToken(pParams);
			break;
		case T_STRING:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STMOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			// LET'S IGNORE
			GetNextToken(pParams);
			break;
		case T_KW_TRUE:
		case T_KW_FALSE:
		case T_REAL_LITERAL:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STMOBJ)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			// LET'S IGNORE
			GetNextToken(pParams);
			break;
		case T_QOPAREN:
			if ( !stmobjkeyarrayinternal(pParams) )
				return 0;
			break;
		case T_DICT_BEGIN:
			if ( !stmobjkeydict(pParams) )
				return 0;
			break;
		default:
			snprintf(pParams->szError, 8192, "ERROR stmobjkeyvalue(OBJ num = %u, gen = %u): Expected one of these tokens: T_INT_LITERAL, T_NAME, T_QOPAREN, TDICT_BEGIN; found TOKEN no. %d instead\n", pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Number, pParams->myObjsTable[pParams->nCurrentParsingObj]->Obj.Generation, pParams->myToken.Type);
			myShowErrorMessage(pParams, pParams->szError, 1);
			#if defined(MYDEBUG_PRINT_ALL)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			return 0;
			break;
	}

	return 1;
}

int stmobjkeyarrayinternal(Params *pParams)
{
	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STMOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_QOPAREN, "stmobjkeyarrayinternal") )
		return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STMOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_STRING_HEXADECIMAL, "stmobjkeyarrayinternal") )
		return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STMOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_STRING_HEXADECIMAL, "stmobjkeyarrayinternal") )
		return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_STMOBJ)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	if ( !match(pParams, T_QCPAREN, "stmobjkeyarrayinternal") )
		return 0;

	return 1;
}

int cot(Params *pParams)
{
	int retValue = 1;

	pParams->nCotDictLevel = pParams->nCotArrayLevel = 0;
	pParams->nCotObjType = OBJ_TYPE_IN_USE;

	if ( T_INT_LITERAL != pParams->myToken.Type )
	{
		snprintf(pParams->szError, 8192, "ERROR cot: expected T_INT_LITERAL; found token no. %d.\n", pParams->myToken.Type);
		myShowErrorMessage(pParams, pParams->szError, 1);
		#if defined(MYDEBUG_PRINT_ALL)
		PrintToken(&(pParams->myToken), '\t', ' ', 1);
		#endif
		retValue = 0;
		goto uscita;
	}
	pParams->nCurrentParsingObj = pParams->myToken.vInt;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_COT)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	GetNextToken(pParams);

	//if (!match(pParams, T INT LITERAL, "cot")
	// return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_COT)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif
	if ( !match(pParams, T_INT_LITERAL, "cot") )
		return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_COT)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif
	if ( !match(pParams, T_KW_OBJ, "cot") )
		return 0;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_COT)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif

	//if (!match(pParams, T DICT BEGIN, "cot") )
	// return 1 // OBJ TYPE IN USE

	if ( T_DICT_BEGIN != pParams->myToken.Type )
		return 1;   // OBJ_TYPE_IN_USE

	GetNextToken(pParams);

	retValue = cot_dictbody(pParams);
	if ( !retValue )
		goto uscita;
	if ( retValue > 1 )
		goto uscita;

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_COT)
	PrintToken(&(pParams->myToken), ' ', ' ', 1);
	#endif
	if ( !match(pParams, T_DICT_END, "cot") )
		return 0;

uscita:

	#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_COT)
	wprintf(L"\n\n");
	#endif

	return retValue;
}

// cot_dictbody : {T_NAME cot_dictbodyitems}
int cot_dictbody(Params *pParams)
{
	int retValue = 1;

	while ( T_NAME == pParams->myToken.Type )
	{
		strncpy(pParams->szCurrKeyName, pParams->myToken.vString, strnlen(pParams->myToken.vString, 4096) + 1);

		#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_COT)
		PrintToken(&(pParams->myToken), ' ', ' ', 1);
		#endif
		GetNextToken(pParams);

		retValue = cot_dictbodyitems(pParams);
		if ( 2 == retValue || 0 == retValue )
			return retValue;
	}

	return retValue;
}

int cot_dictbodyitems(Params *pParams)
{
	int retValue = 1;

	switch ( pParams->myToken.Type )
	{
		case T_NAME:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_COT)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif

			if ( strncmp(pParams->szCurrKeyName, "Type", 1024) == 0 )
			{
				if ( strncmp(pParams->myToken.vString, "ObjStm", 1024) == 0 )
				{
					pParams->nCotObjType = OBJ_TYPE_STREAM;
					GetNextToken(pParams);
					return 2;
				}
				else
				{
					GetNextToken(pParams);
					return 1;
				}
			}

			GetNextToken(pParams);
			break;
		case T_INT_LITERAL:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_COT)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			GetNextToken(pParams);

			if ( T_INT_LITERAL == pParams->myToken.Type )
			{
				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_COT)
				PrintToken(&(pParams->myToken), ' ', ' ', 1);
				#endif
				GetNextToken(pParams);

				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_COT)
				PrintToken(&(pParams->myToken), ' ', ' ', 1);
				#endif
				if ( !match(pParams, T_KW_R, "cot_dictbodyitems") )
					return 0;
			}
			break;
        case T_STRING_LITERAL:
        case T_STRING_HEXADECIMAL:
        case T_REAL_LITERAL:
        case T_STRING:
        case T_KW_R:
        case T_KW_NULL:
        case T_KW_FALSE:
        case T_KW_TRUE:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_COT)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			GetNextToken(pParams);
			break;
        case T_DICT_BEGIN:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_COT)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			GetNextToken(pParams);

			pParams->nCotDictLevel++;
			while ( 1 )
			{
				if ( T_DICT_BEGIN == pParams->myToken.Type )
					pParams->nCotDictLevel++;
				else if ( T_DICT_END == pParams->myToken.Type )
					pParams->nCotDictLevel--;
				else if ( T_EOF == pParams->myToken.Type || T_ERROR == pParams->myToken.Type )
					break;

				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_COT)
				PrintToken(&(pParams->myToken), ' ', ' ', 1);
				#endif
				GetNextToken(pParams);

				if ( 0 == pParams->nCotDictLevel )
					break;
			}
			break;
        case T_QOPAREN:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_COT)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			GetNextToken(pParams);

			pParams->nCotArrayLevel++;
			while ( 1 )
			{
				if ( T_QOPAREN == pParams->myToken.Type )
					pParams->nCotArrayLevel++;
				else if ( T_QCPAREN == pParams->myToken.Type )
					pParams->nCotArrayLevel--;
				else if ( T_EOF == pParams->myToken.Type || T_ERROR == pParams->myToken.Type )
					break;

				#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_COT)
				PrintToken(&(pParams->myToken), ' ', ' ', 1);
				#endif
				GetNextToken(pParams);

				if ( 0 == pParams->nCotArrayLevel )
					break;
			}
			break;
		default:
			#if defined(MYDEBUG_PRINT_ALL) || defined(MYDEBUG_PRINT_ON_PARSE_COT)
			PrintToken(&(pParams->myToken), ' ', ' ', 1);
			#endif
			GetNextToken(pParams);
			break;
	}

	return retValue;
}

int pdf(Params *pParams)
{
	int retValue = 1;

	retValue = ReadTrailer(pParams);

	return retValue;
}

void setPredefFontsWidthsArray(Params *pParams)
{
	int k;

	switch ( pParams->nCurrentBaseFont )
	{
		case BASEFONT_Courier:
		case BASEFONT_Courier_Bold:
		case BASEFONT_Courier_BoldOblique:
		case BASEFONT_Courier_Oblique:
			for ( k = pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->FirstChar; k <= pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->LastChar; k++ )
			{
				pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[k] = 0.600;
			}
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontSpaceWidth = 0.600;
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontLmWidth = 0.600;
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontUmWidth = 0.600;
			break;
		case BASEFONT_Helvetica:
			set_Helvetica(pParams);
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontSpaceWidth = 0.278;
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontLmWidth = 0.833;
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontUmWidth = 0.833;
			break;
		case BASEFONT_Helvetica_Bold:
			set_Helvetica_Bold(pParams);
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontSpaceWidth = 0.278;
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontLmWidth = 0.889;
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontUmWidth = 0.833;
			break;
		case BASEFONT_Helvetica_BoldOblique:
			set_Helvetica_BoldOblique(pParams);
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontSpaceWidth = 0.278;
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontLmWidth = 0.889;
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontUmWidth = 0.833;
			break;
		case BASEFONT_Helvetica_Oblique:
			set_Helvetica_Oblique(pParams);
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontSpaceWidth = 0.278;
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontLmWidth = 0.833;
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontUmWidth = 0.833;
			break;
		case BASEFONT_Symbol:
			set_Symbol(pParams);
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontSpaceWidth = 0.250;
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontLmWidth = 0.0;
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontUmWidth = 0.0;
			break;
		case BASEFONT_Times_Bold:
			set_Times_Bold(pParams);
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontSpaceWidth = 0.250;
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontLmWidth = 0.833;
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontUmWidth = 0.944;
			break;
		case BASEFONT_Times_BoldItalic:
			set_Times_BoldItalic(pParams);
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontSpaceWidth = 0.250;
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontLmWidth = 0.778;
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontUmWidth = 0.889;
			break;
		case BASEFONT_Times_Italic:
			set_Times_Italic(pParams);
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontSpaceWidth = 0.250;
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontLmWidth = 0.722;
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontUmWidth = 0.833;
			break;
		case BASEFONT_Times_Roman:
			set_Times_Roman(pParams);
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontSpaceWidth = 0.250;
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontLmWidth = 0.778;
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontUmWidth = 0.889;
			break;
		case BASEFONT_ZapfDingbats:
			set_ZapfDingbats(pParams);
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontSpaceWidth = 0.278;
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontLmWidth = 0.0;
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontUmWidth = 0.0;
			break;
		default:
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontSpaceWidth = 0.250;
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontLmWidth = 0.0;
			pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->dFontUmWidth = 0.0;
			break;
	}
}

void set_Helvetica(Params *pParams)
{
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[32] = 0.278; // space ; B 0 0 0 0
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[33] = 0.278; // exclam; B 90 0 187 718;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[34] = 0.355; // B 70 463 285 718
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[35] = 0.556; // numbersign; B 28 0 529 688;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[36] = 0.556; // dollar; B 32 -115 520 775;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[37] = 0.889; // percentage; B 39 -19 850 703;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[38] = 0.667; // B 44 -15 645 718;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[39] = 0.222; // B 53 463 157 718;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[40] = 0.333; // ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[41] = 0.333; // ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[42] = 0.389; // B 39 431 349 718;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[43] = 0.584; // plus, B 39 0 545 505;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[44] = 0.278; // subparagraph; B 87 -147 191 106;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[45] = 0.333; // hyphen; B 44 232 289 322;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[46] = 0.278; // period; B 87 0 191 106;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[47] = 0.278; // Slash; B -17 -19 295 737;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[48] = 0.556; // B 37 -19 519 703;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[49] = 0.556; // one; B 101 0 359 703;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[50] = 0.556; // Two; B 26 0 507 703;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[51] = 0.556; // three; B 34 -19 522 703;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[52] = 0.556; // Four; B 25 0 523 703;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[53] = 0.556; // Five; B 32 -19 514 688;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[54] = 0.556; // 6 ; B 38 -19 518 703;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[55] = 0.556; // 7; B 37 0 523 688;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[56] = 0.556; // Eight; B 38 -19 517 703;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[57] = 0.556; // 9 ; B 42 -19 514 703;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[58] = 0.278; // B 87 0 191 516;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[59] = 0.278; // B 87 -147 191 516;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[60] = 0.584; // B 48 11 536 495;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[61] = 0.584; // B 39 115 545 390;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[62] = 0.584; // greater; B 48 11 536 495;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[63] = 0.556; // question: B 56 0 492 727;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[64] = 1.015; // at; B 147 -19 868 737;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[65] = 0.667; // A ; B 14 0 654 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[66] = 0.667; // B ; B 74 0 627 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[67] = 0.722; // C ; B 44 -19 681 737 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[68] = 0.722; // D ; B 81 0 674 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[69] = 0.667; // E ; B 86 0 616 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[70] = 0.611; // F ; B 86 0 583 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[71] = 0.778; // G ; B 48 -19 704 737 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[72] = 0.722; // H ; B 77 0 646 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[73] = 0.278; // I ; B 91 0 188 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[74] = 0.500; // J ; B 17 -19 428 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[75] = 0.667; // K ; B 76 0 663 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[76] = 0.556; // L ; B 76 0 537 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[77] = 0.833; // M ; B 73 0 761 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[78] = 0.722; // N ; B 76 0 646 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[79] = 0.778; // O ; B 39 -19 739 737 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[80] = 0.667; // P ; B 86 0 622 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[81] = 0.778; // Q ; B 39 -56 739 737 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[82] = 0.722; // R ; B 88 0 684 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[83] = 0.667; // S ; B 49 -19 620 737 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[84] = 0.611; // T ; B 14 0 597 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[85] = 0.722; // U ; B 79 -19 644 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[86] = 0.667; // V ; B 20 0 647 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[87] = 0.944; // W ; B 16 0 928 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[88] = 0.667; // X ; B 19 0 648 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[89] = 0.667; // Y ; B 14 0 653 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[90] = 0.611; // Z ; B 23 0 588 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[91] = 0.278; // B 63 -196 250 722;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[92] = 0.278; // B -17 -19 295 737;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[93] = 0.278; // bracketright; B 28 -196 215 722;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[94] = 0.469; // B -14 264 483 688;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[95] = 0.556; // B 0 -125 556 -75;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[96] = 0.222; // quotaleft; B 65 470 169 725;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[97] = 0.556; // a ; B 36 -15 530 538 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[98] = 0.556; // b ; B 58 -15 517 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[99] = 0.500; // c ; B 30 -15 477 538 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[100] = 0.556; // d ; B 35 -15 499 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[101] = 0.556; // e ; B 40 -15 516 538 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[102] = 0.278; // f; B 14 0 262 728; L fl; L fl;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[103] = 0.556; // g ; B 40 -220 499 538 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[104] = 0.556; // h ; B 65 0 491 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[105] = 0.222; // i ; B 67 0 155 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[106] = 0.222; // j ; B -16 -210 155 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[107] = 0.500; // k ; B 67 0 501 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[108] = 0.222; // l ; B 67 0 155 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[109] = 0.833; // m ; B 65 0 769 538 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[110] = 0.556; // n ; B 65 0 491 538 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[111] = 0.556; // o ; B 35 -14 521 538 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[112] = 0.556; // p ; B 58 -207 517 538 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[113] = 0.556; // q ; B 35 -207 494 538 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[114] = 0.333; // r ; B 77 0 332 538 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[115] = 0.500; // s ; B 32 -15 464 538 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[116] = 0.278; // t ; B 14 -7 257 669 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[117] = 0.556; // u ; B 68 -15 489 523 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[118] = 0.500; // v ; B 8 0 492 523 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[119] = 0.722; // w ; B 14 0 709 523 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[120] = 0.500; // x ; B 11 0 490 523 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[121] = 0.500; // y ; B 11 -214 489 523 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[122] = 0.500; // z ; B 31 0 469 523 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[123] = 0.334; // B 42 -196 292 722;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[124] = 0.260; // bar; B 94 -225 167 775;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[125] = 0.334; // B 42 -196 292 722;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[126] = 0.584; // B 61 180 523 326
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[161] = 0.333; // exclamdown; B 118 -195 215 523;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[162] = 0.556; // B 51 -115 513 623;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[163] = 0.556; // B 33-16 539 718
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[164] = 0.167; // fraction; B -166 -19 333 703;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[165] = 0.556; // B 3 0 553 688
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[166] = 0.556; // B -11 -207 501 737;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[167] = 0.556; // section; B 43 -191 512 737;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[168] = 0.556; // currency; B 28 99 528 603;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[169] = 0.191; // B 59 463 132 718
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[170] = 0.333; // B 38 470 307 725;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[171] = 0.556; // B 97 108 459 446;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[172] = 0.333; // B 88 108 245 446;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[173] = 0.333; // B 88 108 245 446;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[174] = 0.500; // B 14 0 434 728;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[175] = 0.500; // fl; B 14 0 432 728;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[177] = 0.556; // endash; B 0 240 556 313;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[178] = 0.556; // B 43 -159 514 718;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[179] = 0.556; // B 43 -159 514 718;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[180] = 0.278; // periodcentered; B 77 190 202 315;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[182] = 0.537; // Section B 18 -173 497 718;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[183] = 0.350; // B 18 202 333 517;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[184] = 0.222; // B 53 -149 157 106;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[185] = 0.333; // B 26 -149 295 106;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[186] = 0.333; // B 26 463 295 718
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[187] = 0.556; // B 97 108 459 446;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[188] = 1.000; // ellipsis; B 115 0 885 106;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[189] = 1.000; // B 7 -19 994 703;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[191] = 0.611; // questiondown; B 91 -201 527 525;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[193] = 0.333; // B 14 593 211 734;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[194] = 0.333; // B 122 593 319 734;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[195] = 0.333; // circumflex; B 21 593 312 734;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[196] = 0.333; // B -4 606 337 722;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[197] = 0.333; // macron; B 10 627 323 684;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[198] = 0.333; // B 13 595 321 731;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[199] = 0.333; // ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[200] = 0.333; // B 40 604 293 706;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[202] = 0.333; // ring; B 75 572 259 756;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[203] = 0.333; // B 45 -225 259 0;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[205] = 0.333; // B 31 593 409 734;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[206] = 0.333; // B 73 -225 287 0
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[207] = 0.333; // B 21 593 312 734;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[208] = 1.000; // B 0 240 1000 313;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[225] = 1.000; // AE; B 8 0 951 718;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[227] = 0.370; // B 24 405 346 737;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[232] = 0.556; // B -20 0 537 718
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[233] = 0.778; // Oslash, B 39 -19 740 737;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[234] = 1.000; // OE; B 36 -19 965 737;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[235] = 0.365; // B 25 405 341 737;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[241] = 0.889; // B 36 -15 847 538;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[245] = 0.278; // B 95 0 183 523;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[248] = 0.222; // B -20 0 242 718
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[249] = 0.611; // B 28 -22 537 545;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[250] = 0.944; // B 35 -15 902 538;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[251] = 0.611; // Germandbls; B 67 -15 571 728;
}

void set_Helvetica_Bold(Params *pParams)
{
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[32] = 0.278; // N space; B 0 0 0 0
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[33] = 0.333; // exclam; B 90 0 244 718;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[34] = 0.474; // B 98 447 376 718
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[35] = 0.556; // numbersign; B 18 0 538 698;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[36] = 0.556; // dollar; B 30 -115 523 775;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[37] = 0.889; // percentage; B 28 -19 861 710;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[38] = 0.722; // B 54 -19 701 718;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[39] = 0.278; // B 69 445 209 718
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[40] = 0.333; // ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[41] = 0.333; // ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[42] = 0.389; // asterisk; B 27 387 362 718;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[43] = 0.584; // plus B 40 0 544 506;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[44] = 0.278; // subparagraph; B 64 -168 214 146;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[45] = 0.333; // hyphen; B 27 215 306 345;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[46] = 0.278; // period; B 64 0 214 146;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[47] = 0.278; // Slash; B -33 -19 311 737;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[48] = 0.556; // No, B 32 -19 524 710;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[49] = 0.556; // one; B 69 0 378 710;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[50] = 0.556; // Two; B 26 0 511 710;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[51] = 0.556; // three; B 27 -19 516 710;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[52] = 0.556; // Four; B 27 0 526 710;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[53] = 0.556; // Five; B 27 -19 516 698;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[54] = 0.556; // 6 ; B 31 -19 520 710;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[55] = 0.556; // 7; B 25 0 528 698;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[56] = 0.556; // eight; B 32 -19 524 710;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[57] = 0.556; // 9 ; B 30 -19 522 710;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[58] = 0.333; // B 92 0 242 512;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[59] = 0.333; // B 92 -168 242 512;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[60] = 0.584; // B 38 -8 546 514;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[61] = 0.584; // B 40 87 544 419;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[62] = 0.584; // greater; B 38 -8 546 514;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[63] = 0.611; // question: B 60 0 556 727;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[64] = 0.975; // at; B 118 -19 856 737;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[65] = 0.722; // A ; B 20 0 702 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[66] = 0.722; // B ; B 76 0 669 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[67] = 0.722; // C ; B 44 -19 684 737 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[68] = 0.722; // D ; B 76 0 685 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[69] = 0.667; // E ; B 76 0 621 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[70] = 0.611; // F ; B 76 0 587 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[71] = 0.778; // G ; B 44 -19 713 737 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[72] = 0.722; // H ; B 71 0 651 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[73] = 0.278; // I ; B 64 0 214 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[74] = 0.556; // J ; B 22 -18 484 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[75] = 0.722; // K ; B 87 0 722 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[76] = 0.611; // L ; B 76 0 583 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[77] = 0.833; // M ; B 69 0 765 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[78] = 0.722; // N ; B 69 0 654 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[79] = 0.778; // O ; B 44 -19 734 737 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[80] = 0.667; // P ; B 76 0 627 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[81] = 0.778; // Q ; B 44 -52 737 737 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[82] = 0.722; // R ; B 76 0 677 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[83] = 0.667; // S ; B 39 -19 629 737 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[84] = 0.611; // T ; B 14 0 598 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[85] = 0.722; // U ; B 72 -19 651 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[86] = 0.667; // V ; B 19 0 648 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[87] = 0.944; // W ; B 16 0 929 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[88] = 0.667; // X ; B 14 0 653 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[89] = 0.667; // Y ; B 15 0 653 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[90] = 0.611; // Z ; B 25 0 586 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[91] = 0.333; // B 63 -196 309 722;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[92] = 0.278; // backslash; B -33 -19 311 737;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[93] = 0.333; // bracketright; B 24 -196 270 722;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[94] = 0.584; // B 62 323 522 698;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[95] = 0.556; // B 0 -125 556 -75;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[96] = 0.278; // quotaleft; B 69 454 209 727;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[97] = 0.556; // a ; B 29 -14 527 546 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[98] = 0.611; // b ; B 61 -14 578 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[99] = 0.556; // c ; B 34 -14 524 546 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[100] = 0.611; // d ; B 34 -14 551 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[101] = 0.556; // e ; B 23 -14 528 546 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[102] = 0.333; // f; B 10 0 318 727; L fl; L fl;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[103] = 0.611; // g ; B 40 -217 553 546 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[104] = 0.611; // h ; B 65 0 546 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[105] = 0.278; // i ; B 69 0 209 725 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[106] = 0.278; // j ; B 3 -214 209 725 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[107] = 0.556; // k ; B 69 0 562 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[108] = 0.278; // l ; B 69 0 209 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[109] = 0.889; // m ; B 64 0 826 546 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[110] = 0.611; // n ; B 65 0 546 546 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[111] = 0.611; // o ; B 34 -14 578 546 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[112] = 0.611; // p ; B 62 -207 578 546 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[113] = 0.611; // q ; B 34 -207 552 546 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[114] = 0.389; // r ; B 64 0 373 546 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[115] = 0.556; // s ; B 30 -14 519 546 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[116] = 0.333; // t ; B 10 -6 309 676 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[117] = 0.611; // u ; B 66 -14 545 532 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[118] = 0.556; // v ; B 13 0 543 532 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[119] = 0.778; // w ; B 10 0 769 532 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[120] = 0.556; // x ; B 15 0 541 532 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[121] = 0.556; // y ; B 10 -214 539 532 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[122] = 0.500; // z ; B 20 0 480 532 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[123] = 0.389; // B 48 -196 365 722;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[124] = 0.280; // bar; B 84 -225 196 775;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[125] = 0.389; // B 24 -196 341 722;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[126] = 0.584; // B 61 163 523 343;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[161] = 0.333; // exclamdown; B 90 -186 244 532;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[162] = 0.556; // B 34 -118 524 628;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[163] = 0.556; // B 28 -16 541 718
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[164] = 0.167; // fraction; B -170 -19 336 710;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[165] = 0.556; // Yen ; B -9 0 565 698;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[166] = 0.556; // B -10 -210 516 737 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[167] = 0.556; // section; B 34 -184 522 727;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[168] = 0.556; // currency; B -3 76 559 636;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[169] = 0.238; // B 70 447 168 718
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[170] = 0.500; // B 64 454 436 727;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[171] = 0.556; // B 88 76 468 484;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[172] = 0.333; // B 83 76 250 484
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[173] = 0.333; // B 83 76 250 484
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[174] = 0.611; // B 10 0 542 727;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[175] = 0.611; // B 10 0 542 727;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[177] = 0.556; // endash; B 0 227 556 333;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[178] = 0.556; // ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[179] = 0.556; // B 36 -171 520 718;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[180] = 0.278; // periodcentered; B 58 172 220 334;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[182] = 0.556; // Section B -8 -191 539 700;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[183] = 0.350; // bullet; B 10 194 340 524;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[184] = 0.278; // B 69 -146 209 127;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[185] = 0.500; // B 64 -146 436 127;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[186] = 0.500; // B 64 445 436 718
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[187] = 0.556; // B 88 76 468 484;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[188] = 1.000; // B 92 0 908 146
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[189] = 1.000; // B -3 -19 1003 710;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[191] = 0.611; // questiondown; B 55 -195 551 532;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[193] = 0.333; // B -23 604 225 750;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[194] = 0.333; // B 108 604 356 750;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[195] = 0.333; // circumflex ; B -10 604 343 750;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[196] = 0.333; // B -17 610 350 737;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[197] = 0.333; // macron; B -6 604 339 678;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[198] = 0.333; // B -2 604 335 750;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[199] = 0.333; // B 104 614 230 729;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[200] = 0.333; // dieresis; B 6 614 327 729;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[202] = 0.333; // B 59 568 275 776
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[203] = 0.333; // ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[205] = 0.333; // B 9 604 486 750;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[206] = 0.333; // B 71 -228 304 0;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[207] = 0.333; // B -10 604 343 750
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[208] = 1.000; // B 0 227 1000 333;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[225] = 1.000; // B 5 0 954 718
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[227] = 0.370; // B 22 401 347 737;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[232] = 0.611; // B -20 0 583 718
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[233] = 0.778; // Oslash; B 33 -27 744 745;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[234] = 1.000; // OE; B 37 -19 961 737;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[235] = 0.365; // B 6 401 360 737;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[241] = 0.889; // B 29 -14 858 546;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[245] = 0.278; // B 69 0 209 532
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[248] = 0.278; // B -18 0 296 718
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[249] = 0.611; // B 22 -29 589 560;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[250] = 0.944; // B 34 -14 912 546;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[251] = 0.611; // B 69 -14 579 731;
}

void set_Helvetica_BoldOblique(Params *pParams)
{
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[32] = 0.278; // space ; B 0 0 0 0
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[33] = 0.333; // exclam; B 94 0 397 718;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[34] = 0.474; // Sharedbl; B 193 447 529 718;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[35] = 0.556; // numbersign; B 60 0 644 698;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[36] = 0.556; // dollar; B 67 -115 622 775;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[37] = 0.889; // percentage; B 136 -19 901 710;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[38] = 0.722; // B 89 -19 732 718;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[39] = 0.278; // B 167 445 362 718;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[40] = 0.333; // ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[41] = 0.333; // ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[42] = 0.389; // B 146 387 481 718;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[43] = 0.584; // plus; B 82 0 610 506;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[44] = 0.278; // subparagraph; B 28 -168 245 146;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[45] = 0.333; // hyphen; B 73 215 379 345;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[46] = 0.278; // period; B 64 0 245 146;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[47] = 0.278; // Slash; B -37 -19 468 737;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[48] = 0.556; // No, B 86 -19 617 710;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[49] = 0.556; // one; B 173 0 529 710;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[50] = 0.556; // Two; B 26 0 619 710;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[51] = 0.556; // three; B 65 -19 608 710;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[52] = 0.556; // Four; B 60 0 598 710;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[53] = 0.556; // Five; B 64 -19 636 698;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[54] = 0.556; // Six; B 85 -19 619 710;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[55] = 0.556; // 7; B 125 0 676 698;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[56] = 0.556; // Eight; B 69 -19 616 710;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[57] = 0.556; // 9 ; B 78 -19 615 710;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[58] = 0.333; // B 92 0 351 512;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[59] = 0.333; // B 56-168 351 512;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[60] = 0.584; // B 82 -8 655 514 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[61] = 0.584; // B 58 87 633 419;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[62] = 0.584; // greater; B 36 -8 609 514;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[63] = 0.611; // question ; B 165 0 671 727;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[64] = 0.975; // at; B 186 -19 954 737;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[65] = 0.722; // A ; B 20 0 702 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[66] = 0.722; // B ; B 76 0 764 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[67] = 0.722; // 
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[68] = 0.722; // D ; B 76 0 777 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[69] = 0.667; // E ; B 76 0 757 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[70] = 0.611; // F ; B 76 0 740 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[71] = 0.778; // G ; B 108 -19 817 737 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[72] = 0.722; // H ; B 71 0 804 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[73] = 0.278; // I ; B 64 0 367 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[74] = 0.556; // J ; B 60 -18 637 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[75] = 0.722; // K ; B 87 0 858 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[76] = 0.611; // L ; B 76 0 611 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[77] = 0.833; // M ; B 69 0 918 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[78] = 0.722; // N ; B 69 0 807 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[79] = 0.778; // O ; B 107 -19 823 737 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[80] = 0.667; // P ; B 76 0 738 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[81] = 0.778; // Q ; B 107 -52 823 737 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[82] = 0.722; // R ; B 76 0 778 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[83] = 0.667; // S ; B 81 -19 718 737 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[84] = 0.611; // T ; B 140 0 751 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[85] = 0.722; // U ; B 116 -19 804 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[86] = 0.667; // V ; B 172 0 801 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[87] = 0.944; // W ; B 169 0 1082 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[88] = 0.667; // X ; B 14 0 791 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[89] = 0.667; // Y ; B 168 0 806 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[90] = 0.611; // Z ; B 25 0 737 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[91] = 0.333; // bracketleft; B 21 -196 462 722;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[92] = 0.278; // backslash; B 124 -19 307 737;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[93] = 0.333; // B -18 -196 423 722;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[94] = 0.584; // B 131 323 591 698;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[95] = 0.556; // B -27 -125 540 -75;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[96] = 0.278; // quotaleft; B 165 454 361 727;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[97] = 0.556; // a ; B 55 -14 583 546 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[98] = 0.611; // b ; B 61 -14 645 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[99] = 0.556; // c ; B 79 -14 599 546 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[100] = 0.611; // d ; B 82 -14 704 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[101] = 0.556; // e ; B 70 -14 593 546 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[102] = 0.333; // (f) B 87 0 469 727; L fl;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[103] = 0.611; // g ; B 38 -217 666 546 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[104] = 0.611; // h ; B 65 0 629 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[105] = 0.278; // i ; B 69 0 363 725 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[106] = 0.278; // j ; B -42 -214 363 725 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[107] = 0.556; // k ; B 69 0 670 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[108] = 0.278; // l ; B 69 0 362 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[109] = 0.889; // m ; B 64 0 909 546 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[110] = 0.611; // n ; B 65 0 629 546 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[111] = 0.611; // o ; B 82 -14 643 546 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[112] = 0.611; // p ; B 18 -207 645 546 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[113] = 0.611; // q ; B 80 -207 665 546 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[114] = 0.389; // r ; B 64 0 489 546 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[115] = 0.556; // s ; B 63 -14 584 546 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[116] = 0.333; // t ; B 100 -6 422 676 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[117] = 0.611; // u ; B 98 -14 658 532 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[118] = 0.556; // v ; B 126 0 656 532 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[119] = 0.778; // w ; B 123 0 882 532 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[120] = 0.556; // x ; B 15 0 648 532 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[121] = 0.556; // y ; B 42 -214 652 532 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[122] = 0.500; // z ; B 20 0 583 532 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[123] = 0.389; // B 94 -196 518 722;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[124] = 0.280; // bar; B 36 -225 361 775;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[125] = 0.389; // B -18 -196 407 722;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[126] = 0.584; // B 115 163 577 343;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[161] = 0.333; // exclamdown; B 50 -186 353 532;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[162] = 0.556; // B 79 -118 599 628;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[163] = 0.556; // B 50 -16 635 718
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[164] = 0.167; // fraction; B -174 -19 487 710;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[165] = 0.556; // B 60 0 713 698
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[166] = 0.556; // B -50 -210 669 737 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[167] = 0.556; // section; B 61 -184 598 727;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[168] = 0.556; // currency; B 27 76 680 636;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[169] = 0.238; // B 165 447 321 718;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[170] = 0.500; // B 160 454 588 727;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[171] = 0.556; // B 135 76 571 484
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[172] = 0.333; // B 130 76 353 484
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[173] = 0.333; // B 99 76 322 484
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[174] = 0.611; // B 87 0 696 727;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[175] = 0.611; // B 87 0 695 727;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[177] = 0.556; // endash; B 48 227 627 333;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[178] = 0.556; // B 118 -171 626 718;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[179] = 0.556; // B 46 -171 628 718;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[180] = 0.278; // periodcentered; B 110 172 276 334;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[182] = 0.556; // Section B 98 -191 688 700;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[183] = 0.350; // bullet; B 83 194 420 524;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[184] = 0.278; // B 41 -146 236 127;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[185] = 0.500; // B 36 -146 463 127;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[186] = 0.500; // B 162 445 589 718;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[187] = 0.556; // B 104 76 540 484
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[188] = 1.000; // B 92 0 939 146
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[189] = 1.000; // B 76 -19 1038 710;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[191] = 0.611; // questiondown; B 53 -195 559 532;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[193] = 0.333; // B 136 604 353 750;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[194] = 0.333; // B 236 604 515 750;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[195] = 0.333; // circumflex; B 118 604 471 750;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[196] = 0.333; // B 113 610 507 737;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[197] = 0.333; // macron; B 122 604 483 678;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[198] = 0.333; // B 156 604 494 750;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[199] = 0.333; // B 235 614 385 729;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[200] = 0.333; // B 137 614 482 729;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[202] = 0.333; // B 200 568 420 776
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[203] = 0.333; // ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[205] = 0.333; // B 137 604 645 750;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[206] = 0.333; // B 41 -228 264 0 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[207] = 0.333; // B 149 604 502 750;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[208] = 1.000; // B 48 227 1071 333;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[225] = 1.000; // AE; B 5 0 1100 718;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[227] = 0.370; // B 125 401 465 737;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[232] = 0.611; // Lslash; B 34 0 611 718;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[233] = 0.778; // Oslash; B 35 -27 894 745;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[234] = 1.000; // OE; B 99 -19 1114 737;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[235] = 0.365; // B 123 401 485 737;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[241] = 0.889; // B 56 -14 923 546;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[245] = 0.278; // B 69 0 322 532
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[248] = 0.278; // B 40 0 407 718
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[249] = 0.611; // B 22 -29 701 560;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[250] = 0.944; // B 82 -14 977 546;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[251] = 0.611; // B 69 -14 657 731;
}

void set_Helvetica_Oblique(Params *pParams)
{
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[32] = 0.278; // space ; B 0 0 0 0
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[33] = 0.278; // exclam; B 90 0 340 718;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[34] = 0.355; // B 168 463 438 718;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[35] = 0.556; // numbersign; B 73 0 631 688;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[36] = 0.556; // dollar; B 69 -115 617 775;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[37] = 0.889; // percentage; B 147 -19 889 703;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[38] = 0.667; // B 77 -15 647 718;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[39] = 0.222; // B 151 463 310 718;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[40] = 0.333; // ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[41] = 0.333; // ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[42] = 0.389; // B 165 431 475 718;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[43] = 0.584; // plus, B 85 0 606 505;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[44] = 0.278; // subparagraph; B 56 -147 214 106;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[45] = 0.333; // hyphen; B 93 232 357 322;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[46] = 0.278; // period B 87 0 214 106
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[47] = 0.278; // Slash; B -21 -19 452 737;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[48] = 0.556; // B 93 -19 608 703;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[49] = 0.556; // one; B 207 0 508 703;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[50] = 0.556; // Two; B 26 0 617 703;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[51] = 0.556; // three; B 75 -19 610 703;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[52] = 0.556; // Four; B 61 0 576 703;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[53] = 0.556; // Five; B 68 -19 621 688;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[54] = 0.556; // B 91 -19 615 703 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[55] = 0.556; // 7; B 137 0 669 688;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[56] = 0.556; // Eight; B 74 -19 607 703;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[57] = 0.556; // 9 ; B 82 -19 609 703;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[58] = 0.278; // B 87 0 301 516;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[59] = 0.278; // B 56 -147 301 516;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[60] = 0.584; // B 94 11 641 495;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[61] = 0.584; // B 63 115 628 390;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[62] = 0.584; // greater; B 50 11 597 495;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[63] = 0.556; // question ; B 161 0 610 727;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[64] = 1.015; // at; B 215 -19 965 737;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[65] = 0.667; // A ; B 14 0 654 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[66] = 0.667; // B ; B 74 0 712 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[67] = 0.722; // C ; B 108 -19 782 737 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[68] = 0.722; // D ; B 81 0 764 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[69] = 0.667; // E ; B 86 0 762 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[70] = 0.611; // F ; B 86 0 736 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[71] = 0.778; // G ; B 111 -19 799 737 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[72] = 0.722; // H ; B 77 0 799 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[73] = 0.278; // I ; B 91 0 341 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[74] = 0.500; // J ; B 47 -19 581 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[75] = 0.667; // K ; B 76 0 808 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[76] = 0.556; // L ; B 76 0 555 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[77] = 0.833; // M ; B 73 0 914 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[78] = 0.722; // N ; B 76 0 799 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[79] = 0.778; // O ; B 105 -19 826 737 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[80] = 0.667; // P ; B 86 0 737 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[81] = 0.778; // Q ; B 105 -56 826 737 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[82] = 0.722; // R ; B 88 0 773 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[83] = 0.667; // S ; B 90 -19 713 737 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[84] = 0.611; // T ; B 148 0 750 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[85] = 0.722; // U ; B 123 -19 797 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[86] = 0.667; // V ; B 173 0 800 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[87] = 0.944; // W ; B 169 0 1081 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[88] = 0.667; // X ; B 19 0 790 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[89] = 0.667; // Y ; B 167 0 806 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[90] = 0.611; // Z ; B 23 0 741 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[91] = 0.278; // bracketleft; B 21 -196 403 722;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[92] = 0.278; // backslash; B 140 -19 291 737;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[93] = 0.278; // B -14 -196 368 722;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[94] = 0.469; // B 42 264 539 688;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[95] = 0.556; // B -27 -125 540 -75;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[96] = 0.222; // quotaleft; B 165 470 323 725;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[97] = 0.556; // a ; B 61 -15 559 538 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[98] = 0.556; // b ; B 58 -15 584 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[99] = 0.500; // c ; B 74 -15 553 538 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[100] = 0.556; // d ; B 84 -15 652 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[101] = 0.556; // e ; B 84 -15 578 538 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[102] = 0.278; // f; B 86 0 416 728; L fl; L fl;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[103] = 0.556; // g ; B 42 -220 610 538 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[104] = 0.556; // h ; B 65 0 573 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[105] = 0.222; // i ; B 67 0 308 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[106] = 0.222; // j ; B -60 -210 308 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[107] = 0.500; // k ; B 67 0 600 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[108] = 0.222; // l ; B 67 0 308 718 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[109] = 0.833; // m ; B 65 0 852 538 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[110] = 0.556; // n ; B 65 0 573 538 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[111] = 0.556; // o ; B 83 -14 585 538 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[112] = 0.556; // p ; B 14 -207 584 538 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[113] = 0.556; // q ; B 84 -207 605 538 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[114] = 0.333; // r ; B 77 0 446 538 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[115] = 0.500; // s ; B 63 -15 529 538 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[116] = 0.278; // t ; B 102 -7 368 669 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[117] = 0.556; // u ; B 94 -15 600 523 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[118] = 0.500; // v ; B 119 0 603 523 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[119] = 0.722; // w ; B 125 0 820 523 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[120] = 0.500; // x ; B 11 0 594 523 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[121] = 0.500; // y ; B 15 -214 600 523 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[122] = 0.500; // z ; B 31 0 571 523 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[123] = 0.334; // B 92 -196 445 722;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[124] = 0.260; // bar; B 46 -225 332 775;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[125] = 0.334; // B 0-196 354 722;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[126] = 0.584; // B 111 180 580 326
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[161] = 0.333; // exclamdown; B 77 -195 326 523;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[162] = 0.556; // B 95 -115 584 623;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[163] = 0.556; // B 49 -16 634 718
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[164] = 0.167; // fraction; B -170 -19 482 703;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[165] = 0.556; // B 81 0 699 688
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[166] = 0.556; // B -52 -207 654 737;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[167] = 0.556; // section; B 76 -191 584 737;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[168] = 0.556; // currency; B 60 99 646 603;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[169] = 0.191; // B 157 463 285 718;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[170] = 0.333; // B 138 470 461 725;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[171] = 0.556; // guillemotleft; B 146 108 554 446;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[172] = 0.333; // B 137 108 340 446;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[173] = 0.333; // B 111 108 314 446
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[174] = 0.500; // B 86 0 587 728
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[175] = 0.500; // B 86 0 585 728
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[177] = 0.556; // endash; B 51 240 623 313;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[178] = 0.556; // B 135 -159 622 718;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[179] = 0.556; // B 52 -159 623 718;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[180] = 0.278; // periodcentered; B 129 190 257 315;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[182] = 0.537; // Section B 126 -173 650 718;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[183] = 0.350; // B 91 202 413 517;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[184] = 0.222; // B 21 -149 180 106;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[185] = 0.333; // B -6 -149 318 106;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[186] = 0.333; // B 124 463 448 718;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[187] = 0.556; // B 120 108 528 446;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[188] = 1.000; // ellipsis; B 115 0 908 106;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[189] = 1.000; // B 88 -19 1029 703;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[191] = 0.611; // questiondown; B 85 -201 534 525;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[193] = 0.333; // B 170 593 337 734
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[194] = 0.333; // B 248 593 475 734;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[195] = 0.333; // circumflex; B 147 593 438 734;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[196] = 0.333; // B 125 606 490 722;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[197] = 0.333; // macron; B 143 627 468 684;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[198] = 0.333; // B 167 595 476 731;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[199] = 0.333; // B 249 604 362 706;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[200] = 0.333; // dieresis; B 168 604 443 706;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[202] = 0.333; // B 214 572 402 756 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[203] = 0.333; // ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[205] = 0.333; // B 157 593 565 734;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[206] = 0.333; // B 43 -225 249 0;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[207] = 0.333; // B 177 593 468 734
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[208] = 1.000; // B 51 240 1067 313;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[225] = 1.000; // AE; B 8 0 1097 718;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[227] = 0.370; // B 127 405 449 737;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[232] = 0.556; // Lslash; B 41 0 555 718;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[233] = 0.778; // Oslash; B 43 -19 890 737;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[234] = 1.000; // OE; B 98 -19 1116 737;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[235] = 0.365; // B 141 405 468 737;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[241] = 0.889; // B 61 -15 909 538;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[245] = 0.278; // B 95 0 294 523;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[248] = 0.222; // B 41 0 347 718
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[249] = 0.611; // B 29 -22 647 545;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[250] = 0.944; // B 83 -15 964 538;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[251] = 0.611; // Germandbls; B 67 -15 658 728;
}

void set_Symbol(Params *pParams)
{
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[32] = 0.250; // space ; B 0 0 0 0
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[33] = 0.333; // exclam; B 128 -17 240 672;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[34] = 0.713; // universal; B 31 0 681 705;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[35] = 0.500; // numbersign; B 20 -16 481 673;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[36] = 0.549; // existential; B 25 0 478 707;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[37] = 0.833; // percentage; B 63 -36 771 655;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[38] = 0.778; // B 41 -18 750 661;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[39] = 0.439; // B 48 -17 414 500
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[40] = 0.333; // ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[41] = 0.333; // ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[42] = 0.500; // asteriskmath; B 65 134 427 551;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[43] = 0.549; // plus, B 10 0 539 533;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[44] = 0.250; // subparagraph; B 56 -152 194 104;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[45] = 0.549; // B 11 233 535 288;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[46] = 0.250; // period; B 69 -17 181 95;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[47] = 0.278; // slash; B 0 -18 254 646;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[48] = 0.500; // B 24 -14 476 685;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[49] = 0.500; // one; B 117 0 390 673;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[50] = 0.500; // Two; B 25 0 475 685;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[51] = 0.500; // B 43 -14 435 685;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[52] = 0.500; // Four; B 15 0 469 685;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[53] = 0.500; // Five; B 32 -14 445 690;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[54] = 0.500; // 6 ; B 34 -14 468 685;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[55] = 0.500; // 7; B 24 -16 448 673;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[56] = 0.500; // eight; B 56 -14 445 685;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[57] = 0.500; // 9 ; B 30 -18 459 685;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[58] = 0.278; // B 81 -17 193 460;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[59] = 0.278; // B 83 -152 221 460;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[60] = 0.549; // B 26 0 523 522;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[61] = 0.549; // B 11 141 537 390;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[62] = 0.549; // greater; B 26 0 523 522;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[63] = 0.444; // question ; B 70 -17 412 686;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[64] = 0.549; // B 11 0 537 475;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[65] = 0.722; // Alpha; B 4 0 684 673;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[66] = 0.667; // Beta; B 29 0 592 673;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[67] = 0.722; // B -9 0 704 673
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[68] = 0.612; // Delta; B 6 0 608 688;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[69] = 0.611; // Epsilon; B 32 0 617 673;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[70] = 0.763; // Phi; B 26 0 741 673;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[71] = 0.603; // Range; B 24 0 609 673;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[72] = 0.722; // Eta; B 39 0 729 673;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[73] = 0.333; // Iota; B 32 0 316 673;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[74] = 0.631; // theta1; B 18 -18 623 689;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[75] = 0.722; // Kappa; B 35 0 722 673;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[76] = 0.686; // Lambda; B 6 0 680 688;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[77] = 0.889; // Mu; B 28 0 887 673;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[78] = 0.722; // Nu; B 29 -8 720 673;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[79] = 0.722; // Omicron; B 41 -17 715 685;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[80] = 0.768; // Pi; B 25 0 745 673;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[81] = 0.741; // Theta; B 41 -17 715 685;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[82] = 0.556; // Rho; B 28 0 563 673;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[83] = 0.592; // Sigma; B 5 0 589 673;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[84] = 0.611; // Tau; B 33 0 607 673;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[85] = 0.690; // Upsilon; B -8 0 694 673;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[86] = 0.439; // B 40 -233 436 500;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[87] = 0.768; // Omega; B 34 0 736 688;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[88] = 0.645; // Xi; B 40 0 599 673;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[89] = 0.795; // Psi; B 15 0 781 684;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[90] = 0.611; // Zeta; B 44 0 636 673;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[91] = 0.333; // B 86 -155 299 674;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[92] = 0.863; // B 163 0 701 487
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[93] = 0.333; // bracketright; B 33 -155 246 674;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[94] = 0.658; // perpendicular; B 15 0 652 674;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[95] = 0.500; // B -2 -125 502 -75;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[96] = 0.500; // B 480 881 1090 917;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[97] = 0.631; // alpha; B 41 -18 622 500;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[98] = 0.549; // B 61 -223 515 741;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[99] = 0.549; // ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[100] = 0.494; // delta; B 40 -19 481 740;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[101] = 0.439; // epsilon; B 22 -19 427 502;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[102] = 0.521; // phi; B 28 -224 492 673;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[103] = 0.411; // range; B 5 -225 484 499;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[104] = 0.603; // ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[105] = 0.329; // ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[106] = 0.603; // phi1; B 36 -224 587 499;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[107] = 0.549; // Kappa; B 33 0 558 501;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[108] = 0.549; // B 24 -17 548 739;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[109] = 0.576; // B 33 -223 567 500;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[110] = 0.521; // B -9 -16 475 507;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[111] = 0.549; // omicron; B 35 -19 501 499;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[112] = 0.549; // B 10 -19 530 487;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[113] = 0.521; // theta; B 43 -17 485 690;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[114] = 0.549; // B 50 -230 490 499;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[115] = 0.603; // B 30 -21 588 500
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[116] = 0.439; // B 10-19 418 500;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[117] = 0.576; // B 7 -18 535 507;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[118] = 0.713; // omega1; B 12 -18 671 583;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[119] = 0.686; // B 42 -17 684 500;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[120] = 0.493; // B 27 -224 469 766;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[121] = 0.686; // B 12 -228 701 500;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[122] = 0.494; // B 60 -225 467 756;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[123] = 0.480; // B 58 -183 397 673;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[124] = 0.200; // bar; B 65 -293 135 707;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[125] = 0.480; // B 79 -183 418 673;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[126] = 0.549; // B 17 203 529 307;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[160] = 0.750; // Euro; B 20 -12 714 685;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[161] = 0.620; // Upsilon1; B -2 0 610 685;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[162] = 0.247; // B 27 459 228 735;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[163] = 0.549; // B 29 0 526 639
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[164] = 0.167; // fraction; B -180 -12 340 677;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[165] = 0.713; // infinity; B 26 124 688 404;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[166] = 0.500; // florin; B 2 -193 494 686;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[167] = 0.753; // club; B 86 -26 660 533;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[168] = 0.753; // diamond; B 142 -36 600 550;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[169] = 0.753; // B 117 -33 631 532;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[170] = 0.753; // B 113 -36 629 548;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[171] = 1.042; // B 24 - 15 1024 511 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[172] = 0.987; // B 32 -15 942 511 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[173] = 0.603; // B 45 0 571 910 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[174] = 0.987; // B 49 -15 959 511 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[175] = 0.603; // B 45 -22 571 888
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[176] = 0.400; // degree; B 50 385 350 685;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[177] = 0.549; // plusminus; B 10 0 539 645;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[178] = 0.411; // B 20 459 413 737;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[179] = 0.549; // B 29 0 526 639
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[180] = 0.549; // multiply; B 17 8 533 524;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[181] = 0.713; // B 27 123 639 404;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[182] = 0.494; // partialdiff; B 26 -20 462 746;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[183] = 0.460; // B 50 113 410 473;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[184] = 0.549; // B 10 71 536 456;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[185] = 0.549; // B 15 -25 540 549;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[186] = 0.549; // B 14 82 538 443;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[187] = 0.549; // B 14 135 527 394;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[188] = 1.000; // B 111 -17 889 95;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[189] = 0.603; // B 280 - 120 336 1010 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[190] = 1.000; // B -60 220 1050 276
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[191] = 0.658; // B 15-16 602 629;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[192] = 0.823; // B 175 -18 661 658;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[193] = 0.686; // Ifraktur, B 10 -53 578 740;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[194] = 0.795; // Rfraktur; B 26 -15 759 734;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[195] = 0.987; // Weierstrass; B 159 -211 870 573;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[196] = 0.768; // circlemultiply; B 43 -17 733 673;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[197] = 0.768; // circleplus; B 43 -15 733 675;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[198] = 0.823; // B 39 -24 781 719
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[199] = 0.768; // intersection; B 40 0 732 509;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[200] = 0.768; // Union; B 40 -17 732 492;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[201] = 0.713; // propersuperset; B 20 0 673 470;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[202] = 0.713; // reflexsuperset; B 20 -125 673 470;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[203] = 0.713; // B 36 -70 690 540;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[204] = 0.713; // propersubset; B 37 0 690 470;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[205] = 0.713; // reflexsubset; B 37 -125 690 470;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[206] = 0.713; // element; B 45 0 505 468;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[207] = 0.713; // notelement; B 45 -58 505 555;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[208] = 0.768; // angle; B 26 0 738 673;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[209] = 0.713; // B 36 -19 681 718
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[210] = 0.790; // registerserif; B 50 -17 740 673;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[211] = 0.790; // copyrightserif; B 51 -15 741 675;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[212] = 0.890; // trademarkserif; B 18 293 855 673;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[213] = 0.823; // product ; B 25 -101 803 751;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[214] = 0.549; // B 10 -38 515 917;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[215] = 0.250; // dotmath; B 69 210 169 310;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[216] = 0.713; // logicalnot; B 15 0 680 288;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[217] = 0.603; // logicland; B 23 0 583 454;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[218] = 0.603; // B 30 0 578 477;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[219] = 1.042; // arrowdblboth; B 27 -20 1023 510;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[220] = 0.987; // B 30 -15 939 513;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[221] = 0.603; // B 39 2 567 911;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[222] = 0.987; // B 45 -20 954 508;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[223] = 0.603; // B 44 -19 572 890;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[224] = 0.494; // B 18 0 466 745;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[225] = 0.329; // angleleft; B 25 -198 306 746;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[226] = 0.790; // registersans; B 50 -20 740 670;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[227] = 0.790; // copyrightsans; B 49 -15 739 675;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[228] = 0.786; // B 5 293 725 673;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[229] = 0.713; // summation; B 14-108 695 752;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[230] = 0.384; // ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[231] = 0.384; // ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[232] = 0.384; // ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[233] = 0.384; // bracketlefttp; B 0 -80 349 926;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[234] = 0.384; // bracketleftex; B 0 -79 77 925;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[235] = 0.384; // bracketleftbt; B 0 -80 349 926;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[236] = 0.494; // B 209 -85 445 925;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[237] = 0.494; // B 20 -85 284 935;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[238] = 0.494; // B 209 -75 445 935;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[239] = 0.494; // B 209 -85 284 935;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[241] = 0.329; // angleright; B 21 -198 302 746;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[242] = 0.274; // Β 2­107 291 916;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[243] = 0.686; // B 308 -88 675 920
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[244] = 0.686; // integralx; B 308 -88 378 975;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[245] = 0.686; // B 11 -87 378 921;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[246] = 0.384; // ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[247] = 0.384; // ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[248] = 0.384; // ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[249] = 0.384; // bracketrighttp; B 22 -80 371 926;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[250] = 0.384; // B 294 -79 371 925;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[251] = 0.384; // bracketrightbt; B 22 -80 371 926;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[252] = 0.494; // B 48 -85 284 925;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[253] = 0.494; // B 209 -85 473 935;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[254] = 0.494; // B 48 -75 284 935;
}

void set_Times_Bold(Params *pParams)
{
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[32] = 0.250; // space ; B 0 0 0 0
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[33] = 0.333; // B 81 -13 251 691;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[34] = 0.555; // B 83 404 472 691
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[35] = 0.500; // numbersign; B 4 0 496 700;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[36] = 0.500; // dollar; B 29 -99 472 750;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[37] = 1.000; // percentage; B 124 -14 877 692;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[38] = 0.833; // B 62-16 787 691;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[39] = 0.333; // B 79 356 263 691;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[40] = 0.333; // ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[41] = 0.333; // B 27 -168 287 694;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[42] = 0.500; // B 56 255 447 691;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[43] = 0.570; // B 33 0 537 506
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[44] = 0.250; // subparagraph; B 39 -180 223 155;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[45] = 0.333; // hyphen; B 44 171 287 287;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[46] = 0.250; // period; B 41 -13 210 156;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[47] = 0.278; // Slash; B -24 -19 302 691;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[48] = 0.500; // B 24 -13 476 688;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[49] = 0.500; // one; B 65 0 442 688;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[50] = 0.500; // Two; B 17 0 478 688;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[51] = 0.500; // three ; B 16 -14 468 688;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[52] = 0.500; // Four; B 19 0 475 688;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[53] = 0.500; // Five; B 22 -8 470 676;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[54] = 0.500; // B 28 -13 475 688;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[55] = 0.500; // 7; B 17 0 477 676;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[56] = 0.500; // Eight; B 28 -13 472 688;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[57] = 0.500; // 9 ; B 26 -13 473 688;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[58] = 0.333; // B 82 -13 251 472 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[59] = 0.333; // B 82 -180 266 472;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[60] = 0.570; // B 31 -8 539 514 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[61] = 0.570; // B 33 107 537 399;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[62] = 0.570; // greater; B 31 -8 539 514;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[63] = 0.500; // question ; B 57 -13 445 689;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[64] = 0.930; // B 108 -19 822 691;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[65] = 0.722; // A ; B 9 0 689 690 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[66] = 0.667; // B ; B 16 0 619 676 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[67] = 0.722; // C ; B 49 -19 687 691 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[68] = 0.722; // D ; B 14 0 690 676 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[69] = 0.667; // E ; B 16 0 641 676 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[70] = 0.611; // F ; B 16 0 583 676 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[71] = 0.778; // G ; B 37 -19 755 691 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[72] = 0.778; // H ; B 21 0 759 676 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[73] = 0.389; // I ; B 20 0 370 676 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[74] = 0.500; // J ; B 3 -96 479 676 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[75] = 0.778; // K ; B 30 0 769 676 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[76] = 0.667; // L ; B 19 0 638 676 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[77] = 0.944; // M ; B 14 0 921 676 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[78] = 0.722; // N ; B 16 -18 701 676 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[79] = 0.778; // O ; B 35 -19 743 691 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[80] = 0.611; // P ; B 16 0 600 676 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[81] = 0.778; // Q ; B 35 -176 743 691 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[82] = 0.722; // R ; B 26 0 715 676 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[83] = 0.556; // S ; B 35 -19 513 692 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[84] = 0.667; // T ; B 31 0 636 676 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[85] = 0.722; // U ; B 16 -19 701 676 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[86] = 0.722; // V ; B 16 -18 701 676 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[87] = 1.000; // W ; B 19 -15 981 676 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[88] = 0.722; // X ; B 16 0 699 676 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[89] = 0.722; // Y ; B 15 0 699 676 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[90] = 0.667; // Z ; B 28 0 634 676 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[91] = 0.333; // B 67 -149 301 678;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[92] = 0.278; // B -25 -19 303 691;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[93] = 0.333; // B 32 -149 266 678;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[94] = 0.581; // B 73 311 509 676;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[95] = 0.500; // B 0 -125 500 -75;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[96] = 0.333; // quotaleft; B 70 356 254 691;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[97] = 0.500; // a ; B 25 -14 488 473 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[98] = 0.556; // b ; B 17 -14 521 676 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[99] = 0.444; // c ; B 25 -14 430 473 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[100] = 0.556; // d ; B 25 -14 534 676 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[101] = 0.444; // e ; B 25 -14 426 473 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[102] = 0.333; // (f) B 14 0 389 691; L fl;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[103] = 0.500; // g ; B 28 -206 483 473 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[104] = 0.556; // h ; B 16 0 534 676 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[105] = 0.278; // i ; B 16 0 255 691 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[106] = 0.333; // j ; B -57 -203 263 691 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[107] = 0.556; // k ; B 22 0 543 676 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[108] = 0.278; // l ; B 16 0 255 676 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[109] = 0.833; // m ; B 16 0 814 473 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[110] = 0.556; // n ; B 21 0 539 473 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[111] = 0.500; // o ; B 25 -14 476 473 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[112] = 0.556; // p ; B 19 -205 524 473 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[113] = 0.556; // q ; B 34 -205 536 473 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[114] = 0.444; // r ; B 29 0 434 473 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[115] = 0.389; // s ; B 25 -14 361 473 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[116] = 0.333; // t ; B 20 -12 332 630 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[117] = 0.556; // u ; B 16 -14 537 461 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[118] = 0.500; // v ; B 21 -14 485 461 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[119] = 0.722; // w ; B 23 -14 707 461 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[120] = 0.500; // x ; B 12 0 484 461 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[121] = 0.500; // y ; B 16 -205 480 461 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[122] = 0.444; // z ; B 21 0 420 461 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[123] = 0.394; // B 22 -175 340 698;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[124] = 0.220; // bar; B 66 -218 154 782;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[125] = 0.394; // B 54 -175 372 698;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[126] = 0.520; // B 29 173 491 333;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[161] = 0.333; // exclamdown; B 82 -203 252 501;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[162] = 0.500; // B 53 -140 458 588;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[163] = 0.500; // B 21 -14 477 684
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[164] = 0.167; // fraction; B -168 -12 329 688;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[165] = 0.500; // B -64 0 547 676
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[166] = 0.500; // B 0 -155 498 706;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[167] = 0.500; // section; B 57 -132 443 691;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[168] = 0.500; // currency; B -26 61 526 613;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[169] = 0.278; // B 75 404 204 691;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[170] = 0.500; // B 32 356 486 691;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[171] = 0.500; // guillemotleft; B 23 36 473 415;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[172] = 0.333; // B 51 36 305 415;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[173] = 0.333; // B 28 36 282 415;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[174] = 0.556; // B 14 0 536 691;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[175] = 0.556; // B 14 0 536 691;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[177] = 0.500; // endash; B 0 181 500 271;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[178] = 0.500; // ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[179] = 0.500; // B 45 -132 456 691;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[180] = 0.250; // periodcentered; B 41 248 210 417;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[182] = 0.540; // Section B 0 -186 519 676;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[183] = 0.350; // B 35 198 315 478
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[184] = 0.333; // B 79 -180 263 155;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[185] = 0.500; // B 14 -180 468 155;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[186] = 0.500; // B 14 356 468 691;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[187] = 0.500; // B 27 36 477 415;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[188] = 1.000; // B 82 -13 917 156;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[189] = 1.000; // B 7 -29 995 706;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[191] = 0.500; // questiondown; B 55 -201 443 501;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[193] = 0.333; // B 8 528 246 713;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[194] = 0.333; // B 86 528 324 713;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[195] = 0.333; // circumflex ; B -2 528 335 704;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[196] = 0.333; // B -16 547 349 674;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[197] = 0.333; // macron; B 1 565 331 637;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[198] = 0.333; // B 15 528 318 691;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[199] = 0.333; // ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[200] = 0.333; // B -2 537 335 667;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[202] = 0.333; // B 60 527 273 740;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[203] = 0.333; // B 68 -218 294 0;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[205] = 0.333; // B -13 528 425 713;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[206] = 0.333; // B 90 -193 319 24;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[207] = 0.333; // B -2 528 335 704;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[208] = 1.000; // B 0 181 1000 271;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[225] = 1.000; // AE; B 4 0 951 676;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[227] = 0.300; // B -1 397 301 688;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[232] = 0.667; // B 19 0 638 676
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[233] = 0.778; // Oslash, B 35 -74 743 737;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[234] = 1.000; // OE; B 22 -5 981 684;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[235] = 0.330; // B 18 397 312 688;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[241] = 0.722; // B 33 -14 693 473;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[245] = 0.278; // B 16 0 255 461;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[248] = 0.278; // B -22 0 303 676
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[249] = 0.500; // B 25 -92 476 549;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[250] = 0.722; // B 22 -14 696 473;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[251] = 0.556; // Germandbls; B 19-12 517 691;
}

void set_Times_BoldItalic(Params *pParams)
{
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[32] = 0.250; // space ; B 0 0 0 0
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[33] = 0.389; // B 67 -13 370 684;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[34] = 0.555; // B 136 398 536 685
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[35] = 0.500; // numbersign; B -33 0 533 700;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[36] = 0.500; // dollar; B -20 -100 497 733;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[37] = 0.833; // percentage; B 39-10 793 692;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[38] = 0.778; // B 5 -19 699 682;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[39] = 0.333; // B 98 369 302 685
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[40] = 0.333; // ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[41] = 0.333; // ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[42] = 0.500; // B 65 249 456 685;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[43] = 0.570; // B 33 0 537 506
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[44] = 0.250; // subparagraph; B -60 -182 144 134;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[45] = 0.333; // hyphen; B 2 166 271 282;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[46] = 0.250; // period; B -9 -13 139 135;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[47] = 0.278; // B -64 -18 342 685;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[48] = 0.500; // 0, B 17 -14 477 683;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[49] = 0.500; // one; B 5 0 419 683;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[50] = 0.500; // B -27 0 446 683;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[51] = 0.500; // B -15 -13 450 683;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[52] = 0.500; // Four; B -15 0 503 683;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[53] = 0.500; // Five; B -11 -13 487 669;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[54] = 0.500; // 6 ; B 23 -15 509 679;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[55] = 0.500; // 7; B 52 0 525 669;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[56] = 0.500; // Eight; B 3 -13 476 683;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[57] = 0.500; // B -12 -10 475 683;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[58] = 0.333; // ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[59] = 0.333; // B -25 -183 264 459 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[60] = 0.570; // B 31 -8 539 514 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[61] = 0.570; // B 33 107 537 399;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[62] = 0.570; // greater; B 31 -8 539 514;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[63] = 0.500; // question: B 79 -13 470 684;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[64] = 0.832; // at; B 63 -18 770 685;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[65] = 0.667; // A ; B -67 0 593 683 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[66] = 0.667; // B ; B -24 0 624 669 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[67] = 0.667; // C ; B 32 -18 677 685 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[68] = 0.722; // D ; B -46 0 685 669 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[69] = 0.667; // E ; B -27 0 653 669 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[70] = 0.667; // F ; B -13 0 660 669 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[71] = 0.722; // G ; B 21 -18 706 685 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[72] = 0.778; // H ; B -24 0 799 669 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[73] = 0.389; // I ; B -32 0 406 669 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[74] = 0.500; // J ; B -46 -99 524 669 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[75] = 0.667; // K ; B -21 0 702 669 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[76] = 0.611; // L ; B -22 0 590 669 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[77] = 0.889; // M ; B -29 -12 917 669 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[78] = 0.722; // N ; B -27 -15 748 669 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[79] = 0.722; // O ; B 27 -18 691 685 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[80] = 0.611; // P ; B -27 0 613 669 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[81] = 0.722; // Q ; B 27 -208 691 685 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[82] = 0.667; // R ; B -29 0 623 669 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[83] = 0.556; // S ; B 2 -18 526 685 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[84] = 0.611; // T ; B 50 0 650 669 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[85] = 0.722; // U ; B 67 -18 744 669 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[86] = 0.667; // V ; B 65 -18 715 669 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[87] = 0.889; // W ; B 65 -18 940 669 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[88] = 0.667; // X ; B -24 0 694 669 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[89] = 0.611; // Y ; B 73 0 659 669 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[90] = 0.611; // Z ; B -11 0 590 669 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[91] = 0.333; // B -37 -159 362 674 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[92] = 0.278; // backslash; B -1 -18 279 685;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[93] = 0.333; // B -56 -157 343 674;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[94] = 0.570; // B 67 304 503 669;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[95] = 0.500; // B 0 -125 500 -75;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[96] = 0.333; // quotaleft; B 128 369 332 685;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[97] = 0.500; // a ; B -21 -14 455 462 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[98] = 0.500; // b ; B -14 -13 444 699 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[99] = 0.444; // c ; B -5 -13 392 462 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[100] = 0.500; // d ; B -21 -13 517 699 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[101] = 0.444; // e ; B 5 -13 398 462 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[102] = 0.333; // f; B -169 -205 446 698; L fl; L fl;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[103] = 0.500; // g ; B -52 -203 478 462 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[104] = 0.556; // h ; B -13 -9 498 699 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[105] = 0.278; // i ; B 2 -9 263 684 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[106] = 0.278; // j ; B -189 -207 279 684 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[107] = 0.500; // k ; B -23 -8 483 699 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[108] = 0.278; // l ; B 2 -9 290 699 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[109] = 0.778; // m ; B -14 -9 722 462 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[110] = 0.556; // n ; B -6 -9 493 462 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[111] = 0.500; // o ; B -3 -13 441 462 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[112] = 0.500; // p ; B -120 -205 446 462 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[113] = 0.500; // q ; B 1 -205 471 462 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[114] = 0.389; // r ; B -21 0 389 462 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[115] = 0.389; // s ; B -19 -13 333 462 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[116] = 0.278; // t ; B -11 -9 281 594 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[117] = 0.556; // u ; B 15 -9 492 462 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[118] = 0.444; // v ; B 16 -13 401 462 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[119] = 0.667; // w ; B 16 -13 614 462 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[120] = 0.500; // x ; B -46 -13 469 462 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[121] = 0.444; // y ; B -94 -205 392 462 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[122] = 0.389; // z ; B -43 -78 368 449 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[123] = 0.348; // B 5 -187 436 686;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[124] = 0.220; // bar; B 66 -218 154 782;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[125] = 0.348; // B -129 -187 302 686;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[126] = 0.570; // B 54 173 516 333;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[161] = 0.389; // exclamdown; B 19 -205 322 492;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[162] = 0.500; // B 42 -143 439 576
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[163] = 0.500; // B -32 -12 510 683;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[164] = 0.167; // fraction; B -169 -14 324 683;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[165] = 0.500; // B 33 0 628 669 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[166] = 0.500; // B -87 -156 537 707;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[167] = 0.500; // section; B 36 -143 459 685;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[168] = 0.500; // currency; B -26 34 526 586;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[169] = 0.278; // B 128 398 268 685
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[170] = 0.500; // B 53 369 513 685
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[171] = 0.500; // guillemotleft; B 12 32 468 415;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[172] = 0.333; // B 32 32 303 415;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[173] = 0.333; // B 10 32 281 415
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[174] = 0.556; // B -188 -205 514 703 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[175] = 0.556; // B -186 -205 553 704;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[177] = 0.500; // B -40 178 477 269 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[178] = 0.500; // B 91 -145 494 685;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[179] = 0.500; // B 10 -139 493 685;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[180] = 0.250; // periodcentered; B 51 257 199 405;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[182] = 0.500; // Section B -57 -193 562 669;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[183] = 0.350; // B 0 175 350 525
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[184] = 0.333; // B -5 -182 199 134;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[185] = 0.500; // B -57 -182 403 134;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[186] = 0.500; // B 53 369 513 685
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[187] = 0.500; // B 12 32 468 415;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[188] = 1.000; // ellipsis; B 40 -13 852 135;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[189] = 1.000; // B 7 -29 996 706;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[191] = 0.500; // questiondown; B 30 -205 421 492;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[193] = 0.333; // B 85 516 297 697
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[194] = 0.333; // B 139 516 379 697;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[195] = 0.333; // circumflex ; B 40 516 367 690;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[196] = 0.333; // B 48 536 407 655;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[197] = 0.333; // macron; B 51 553 393 623;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[198] = 0.333; // B 71 516 387 678;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[199] = 0.333; // dotaccent; B 163 550 298 684;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[200] = 0.333; // dieresis; B 55 550 402 684;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[202] = 0.333; // ring; B 127 516 340 729;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[203] = 0.333; // B -80 -218 156 5;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[205] = 0.333; // B 69 516 498 697;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[206] = 0.333; // B 15 -183 244 34;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[207] = 0.333; // B 79 516 411 690;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[208] = 1.000; // B -40 178 977 269;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[225] = 0.944; // B -64 0 918 669;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[227] = 0.266; // B 16 399 330 685
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[232] = 0.611; // Lslash; B -22 0 590 669;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[233] = 0.722; // Oslash, B 27 -125 691 764;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[234] = 0.944; // OE; B 23 -8 946 677;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[235] = 0.300; // B 56 400 347 685;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[241] = 0.722; // B -5 -13 673 462;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[245] = 0.278; // B 2 -9 238 462;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[248] = 0.278; // B -7 -9 307 699;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[249] = 0.500; // B -3 -119 441 560;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[250] = 0.722; // B 6 -13 674 462;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[251] = 0.500; // Germandbls; B -200 -200 473 705;
}

void set_Times_Italic(Params *pParams)
{
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[32] = 0.250; // space ; B 0 0 0 0
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[33] = 0.333; // exclam; B 39 -11 302 667;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[34] = 0.420; // B 144 421 432 666;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[35] = 0.500; // numbersign; B 2 0 540 676;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[36] = 0.500; // dollar; B 31 -89 497 731;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[37] = 0.833; // B 79 -13 790 676
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[38] = 0.778; // B 76 -18 723 666;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[39] = 0.333; // B 151 436 290 666;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[40] = 0.333; // ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[41] = 0.333; // ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[42] = 0.500; // asterisk; B 128 255 492 666;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[43] = 0.675; // B 86 0 590 506
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[44] = 0.250; // subparagraph; B -4 -129 135 101;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[45] = 0.333; // hyphen; B 49 192 282 255;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[46] = 0.250; // period; B 27 -11 138 100;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[47] = 0.278; // Slash; B -65 -18 386 666;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[48] = 0.500; // B 32 -7 497 676
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[49] = 0.500; // one; B 49 0 409 676;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[50] = 0.500; // Two; B 12 0 452 676;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[51] = 0.500; // three; B 15 -7 465 676;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[52] = 0.500; // Four; B 1 0 479 676;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[53] = 0.500; // five; B 15 -7 491 666;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[54] = 0.500; // Six; B 30 -7 521 686;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[55] = 0.500; // 7; B 75 -8 537 666;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[56] = 0.500; // eight; B 30 -7 493 676;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[57] = 0.500; // 9 ; B 23 -17 492 676;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[58] = 0.333; // B 50 -11 261 441 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[59] = 0.333; // semicolon, B 27 -129 261 441;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[60] = 0.675; // B 84 -8 592 514;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[61] = 0.675; // B 86 120 590 386;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[62] = 0.675; // greater; B 84 -8 592 514;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[63] = 0.500; // question ; B 132 -12 472 664;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[64] = 0.920; // B 118 -18 806 666;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[65] = 0.611; // A ; B -51 0 564 668 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[66] = 0.611; // B ; B -8 0 588 653 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[67] = 0.667; // C ; B 66 -18 689 666 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[68] = 0.722; // D ; B -8 0 700 653 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[69] = 0.611; // E ; B -1 0 634 653 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[70] = 0.611; // F ; B 8 0 645 653 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[71] = 0.722; // G ; B 52 -18 722 666 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[72] = 0.722; // H ; B -8 0 767 653 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[73] = 0.333; // I ; B -8 0 384 653 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[74] = 0.444; // J ; B -6 -18 491 653 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[75] = 0.667; // K ; B 7 0 722 653 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[76] = 0.556; // L ; B -8 0 559 653 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[77] = 0.833; // M ; B -18 0 873 653 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[78] = 0.667; // N ; B -20 -15 727 653 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[79] = 0.722; // O ; B 60 -18 699 666 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[80] = 0.611; // P ; B 0 0 605 653 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[81] = 0.722; // Q ; B 59 -182 699 666 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[82] = 0.611; // R ; B -13 0 588 653 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[83] = 0.500; // S ; B 17 -18 508 667 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[84] = 0.556; // T ; B 59 0 633 653 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[85] = 0.722; // U ; B 102 -18 765 653 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[86] = 0.611; // V ; B 76 -18 688 653 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[87] = 0.833; // W ; B 71 -18 906 653 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[88] = 0.611; // X ; B -29 0 655 653 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[89] = 0.556; // Y ; B 78 0 633 653 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[90] = 0.556; // Z ; B -6 0 606 653 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[91] = 0.389; // bracketleft; B 21 -153 391 663;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[92] = 0.278; // B -41 -18 319 666;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[93] = 0.389; // bracketright; B 12 -153 382 663;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[94] = 0.422; // B 0 301 422 666;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[95] = 0.500; // B 0 -125 500 -75;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[96] = 0.333; // quotaleft; B 171 436 310 666;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[97] = 0.500; // a ; B 17 -11 476 441 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[98] = 0.500; // b ; B 23 -11 473 683 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[99] = 0.444; // c ; B 30 -11 425 441 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[100] = 0.500; // d ; B 15 -13 527 683 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[101] = 0.444; // e ; B 31 -11 412 441 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[102] = 0.278; // f; B -147 -207 424 678; L fl; L fl;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[103] = 0.500; // g ; B 8 -206 472 441 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[104] = 0.500; // h ; B 19 -9 478 683 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[105] = 0.278; // i ; B 49 -11 264 654 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[106] = 0.278; // j ; B -124 -207 276 654 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[107] = 0.444; // k ; B 14 -11 461 683 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[108] = 0.278; // l ; B 41 -11 279 683 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[109] = 0.722; // m ; B 12 -9 704 441 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[110] = 0.500; // n ; B 14 -9 474 441 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[111] = 0.500; // o ; B 27 -11 468 441 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[112] = 0.500; // p ; B -75 -205 469 441 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[113] = 0.500; // q ; B 25 -209 483 441 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[114] = 0.389; // r ; B 45 0 412 441 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[115] = 0.389; // s ; B 16 -13 366 442 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[116] = 0.278; // t ; B 37 -11 296 546 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[117] = 0.500; // u ; B 42 -11 475 441 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[118] = 0.444; // v ; B 21 -18 426 441 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[119] = 0.667; // w ; B 16 -18 648 441 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[120] = 0.444; // x ; B -27 -11 447 441 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[121] = 0.444; // y ; B -24 -206 426 441 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[122] = 0.389; // z ; B -2 -81 380 428 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[123] = 0.400; // B 51 -177 407 687;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[124] = 0.275; // bar; B 105 -217 171 783;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[125] = 0.400; // B -7 -177 349 687;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[126] = 0.541; // B 40 183 502 323;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[161] = 0.389; // exclamdown; B 59 -205 322 473;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[162] = 0.500; // B 77 -143 472 560;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[163] = 0.500; // B 10 -6 517 670;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[164] = 0.167; // fraction; B -169 -10 337 676;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[165] = 0.500; // Yen; B 27 0 603 653;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[166] = 0.500; // florin; B 25 -182 507 682;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[167] = 0.500; // section; B 53 -162 461 666;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[168] = 0.500; // currency; B -22 53 522 597;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[169] = 0.214; // B 132 421 241 666;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[170] = 0.556; // B 166 436 514 666;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[171] = 0.500; // guillemotleft; B 53 37 445 403;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[172] = 0.333; // B 51 37 281 403;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[173] = 0.333; // B 52 37 282 403;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[174] = 0.500; // B -141 -207 481 681;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[175] = 0.500; // B -141 -204 518 682;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[177] = 0.500; // B -6 197 505 243;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[178] = 0.500; // ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[179] = 0.500; // B 22 -143 491 666;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[180] = 0.250; // periodcentered; B 70 199 181 310;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[182] = 0.523; // Section B 55 -123 616 653;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[183] = 0.350; // B 40 191 310 461;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[184] = 0.333; // B 44 -129 183 101;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[185] = 0.556; // B 57 -129 405 101;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[186] = 0.556; // B 151 436 499 666;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[187] = 0.500; // B 55 37 447 403;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[188] = 0.889; // ellipsis; B 57 -11 762 100;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[189] = 1.000; // B 25 -19 1010 706;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[191] = 0.500; // questiondown; B 28 -205 368 471;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[193] = 0.333; // B 121 492 311 664
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[194] = 0.333; // B 180 494 403 664;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[195] = 0.333; // circumflex; B 91 492 385 661;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[196] = 0.333; // B 100 517 427 624;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[197] = 0.333; // macron; B 99 532 411 583;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[198] = 0.333; // B 117 492 418 650;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[199] = 0.333; // ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[200] = 0.333; // B 107 548 405 646;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[202] = 0.333; // ring; B 155 492 355 691;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[203] = 0.333; // ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[205] = 0.333; // B 93 494 486 664;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[206] = 0.333; // B 20 -169 203 40;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[207] = 0.333; // B 121 492 426 661 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[208] = 0.889; // B -6 197 894 243;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[225] = 0.889; // B-27 0 911 653;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[227] = 0.276; // B 42 406 352 676;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[232] = 0.556; // B -8 0 559 653;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[233] = 0.722; // Oslash; B 60-105 699 722;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[234] = 0.944; // OE; B 49 -8 964 666;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[235] = 0.310; // B 67 406 362 676;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[241] = 0.667; // B 23 -11 640 441;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[245] = 0.278; // B 49 -11 235 441;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[248] = 0.278; // B 41 -11 312 683;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[249] = 0.500; // B 28 -135 469 554;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[250] = 0.667; // B 20-12 646 441;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[251] = 0.500; // Germandbls; B -168 -207 493 679;
}

void set_Times_Roman(Params *pParams)
{
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[32] = 0.250; // space ; B 0 0 0 0
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[33] = 0.333; // exclam; B 130 -9 238 676;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[34] = 0.408; // B 77 431 331 676
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[35] = 0.500; // numbersign; B 5 0 496 662;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[36] = 0.500; // dollar; B 44 -87 457 727;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[37] = 0.833; // B 61 -13 772 676;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[38] = 0.778; // B 42 -13 750 676;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[39] = 0.333; // B 79 433 218 676
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[40] = 0.333; // ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[41] = 0.333; // ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[42] = 0.500; // B 69 265 432 676
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[43] = 0.564; // plus, B 30 0 534 506;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[44] = 0.250; // subparagraph; B 56 -141 195 102;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[45] = 0.333; // hyphen; B 39 194 285 257;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[46] = 0.250; // period; B 70 -11 181 100;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[47] = 0.278; // B -9 -14 287 676 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[48] = 0.500; // No, B 24 -14 476 676;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[49] = 0.500; // one; B 111 0 394 676;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[50] = 0.500; // Two; B 30 0 475 676;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[51] = 0.500; // three; B 43 -14 431 676;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[52] = 0.500; // Four; B 12 0 472 676;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[53] = 0.500; // 5; B 32 -14 438 688;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[54] = 0.500; // B 34 -14 468 684;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[55] = 0.500; // 7; B 20 -8 449 662;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[56] = 0.500; // eight; B 56 -14 445 676;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[57] = 0.500; // 9 ; B 30 -22 459 676;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[58] = 0.278; // ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[59] = 0.278; // semicolon, B 80 -141 219 459;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[60] = 0.564; // B 28 -8 536 514 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[61] = 0.564; // B 30 120 534 386;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[62] = 0.564; // greater; B 28 -8 536 514;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[63] = 0.444; // question ; B 68 -8 414 676;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[64] = 0.921; // at; B 116 -14 809 676;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[65] = 0.722; // A ; B 15 0 706 674 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[66] = 0.667; // B ; B 17 0 593 662 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[67] = 0.667; // C ; B 28 -14 633 676 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[68] = 0.722; // D ; B 16 0 685 662 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[69] = 0.611; // E ; B 12 0 597 662 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[70] = 0.556; // F ; B 12 0 546 662 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[71] = 0.722; // G ; B 32 -14 709 676 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[72] = 0.722; // H ; B 19 0 702 662 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[73] = 0.333; // I ; B 18 0 315 662 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[74] = 0.389; // J ; B 10 -14 370 662 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[75] = 0.722; // K ; B 34 0 723 662 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[76] = 0.611; // L ; B 12 0 598 662 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[77] = 0.889; // M ; B 12 0 863 662 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[78] = 0.722; // N ; B 12 -11 707 662 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[79] = 0.722; // O ; B 34 -14 688 676 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[80] = 0.556; // P ; B 16 0 542 662 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[81] = 0.722; // Q ; B 34 -178 701 676 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[82] = 0.667; // R ; B 17 0 659 662 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[83] = 0.556; // S ; B 42 -14 491 676 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[84] = 0.611; // T ; B 17 0 593 662 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[85] = 0.722; // U ; B 14 -14 705 662 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[86] = 0.722; // V ; B 16 -11 697 662 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[87] = 0.944; // W ; B 5 -11 932 662 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[88] = 0.722; // X ; B 10 0 704 662 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[89] = 0.722; // Y ; B 22 0 703 662 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[90] = 0.611; // Z ; B 9 0 597 662 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[91] = 0.333; // bracketleft; B 88 -156 299 662;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[92] = 0.278; // B -9 -14 287 676
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[93] = 0.333; // bracketright; B 34 -156 245 662;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[94] = 0.469; // B 24 297 446 662;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[95] = 0.500; // B 0 -125 500 -75;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[96] = 0.333; // quotaleft; B 115 433 254 676;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[97] = 0.444; // a ; B 37 -10 442 460 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[98] = 0.500; // b ; B 3 -10 468 683 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[99] = 0.444; // c ; B 25 -10 412 460 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[100] = 0.500; // d ; B 27 -10 491 683 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[101] = 0.444; // e ; B 25 -10 424 460 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[102] = 0.333; // (f) B 20 0 383 683;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[103] = 0.500; // g ; B 28 -218 470 460 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[104] = 0.500; // h ; B 9 0 487 683 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[105] = 0.278; // i ; B 16 0 253 683 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[106] = 0.278; // j ; B -70 -218 194 683 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[107] = 0.500; // k ; B 7 0 505 683 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[108] = 0.278; // l ; B 19 0 257 683 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[109] = 0.778; // m ; B 16 0 775 460 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[110] = 0.500; // n ; B 16 0 485 460 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[111] = 0.500; // o ; B 29 -10 470 460 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[112] = 0.500; // p ; B 5 -217 470 460 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[113] = 0.500; // q ; B 24 -217 488 460 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[114] = 0.333; // r ; B 5 0 335 460 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[115] = 0.389; // s ; B 51 -10 348 460 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[116] = 0.278; // t ; B 13 -10 279 579 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[117] = 0.500; // u ; B 9 -10 479 450 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[118] = 0.500; // v ; B 19 -14 477 450 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[119] = 0.722; // w ; B 21 -14 694 450 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[120] = 0.500; // x ; B 17 0 479 450 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[121] = 0.500; // y ; B 14 -218 475 450 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[122] = 0.444; // z ; B 27 0 418 450 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[123] = 0.480; // B 100 -181 350 680;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[124] = 0.200; // bar; B 67 -218 133 782;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[125] = 0.480; // B 130 -181 380 680;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[126] = 0.541; // B 40 183 502 323;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[161] = 0.333; // B 97 -218 205 467;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[162] = 0.500; // B 53 -138 448 579;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[163] = 0.500; // B 12 -8 490 676
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[164] = 0.167; // fraction; B -168 -14 331 676;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[165] = 0.500; // B -53 0 512 662 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[166] = 0.500; // florin; B 7 -189 490 676;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[167] = 0.500; // section; B 70 -148 426 676;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[168] = 0.500; // currency; B -22 58 522 602;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[169] = 0.180; // B 48 431 133 676
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[170] = 0.444; // B 43 433 414 676
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[171] = 0.500; // guillemotleft; B 42 33 456 416;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[172] = 0.333; // B 63 33 285 416;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[173] = 0.333; // B 48 33 270 416;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[174] = 0.556; // B 31 0 521 683;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[175] = 0.556; // B 32 0 521 683
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[177] = 0.500; // endash; B 0 201 500 250;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[178] = 0.500; // ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[179] = 0.500; // B 58 -153 442 676;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[180] = 0.250; // periodcentered; B 70 199 181 310;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[182] = 0.453; // Section B -22 -154 450 662;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[183] = 0.350; // bullet; B 40 196 310 466;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[184] = 0.333; // B 79 -141 218 102;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[185] = 0.444; // B 45 -141 416 102;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[186] = 0.444; // B 30 433 401 676
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[187] = 0.500; // B 44 33 458 416;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[188] = 1.000; // B 111 -11 888 100
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[189] = 1.000; // B 7 -19 994 706;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[191] = 0.444; // questiondown; B 30 -218 376 466;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[193] = 0.333; // B 19 507 242 678;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[194] = 0.333; // B 93 507 317 678;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[195] = 0.333; // circumflex ; B 11 507 322 674;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[196] = 0.333; // B 1 532 331 638;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[197] = 0.333; // macron; B 11 547 322 601;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[198] = 0.333; // B 26 507 307 664;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[199] = 0.333; // ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[200] = 0.333; // dieresis; B 18 581 315 681;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[202] = 0.333; // B 67 512 266 711;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[203] = 0.333; // B 52 -215 261 0;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[205] = 0.333; // B -3 507 377 678;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[206] = 0.333; // B 62 -165 243 0;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[207] = 0.333; // B 11 507 322 674;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[208] = 1.000; // B 0 201 1000 250
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[225] = 0.889; // AE; B 0 0 863 662;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[227] = 0.276; // B 4 394 270 676
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[232] = 0.611; // Lslash; B 12 0 598 662;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[233] = 0.722; // Oslash; B 34 -80 688 734;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[234] = 0.889; // OE; B 30 -6 885 668;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[235] = 0.310; // B 6 394 304 676;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[241] = 0.667; // B 38 -10 632 460;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[245] = 0.278; // B 16 0 253 460;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[248] = 0.278; // B 19 0 259 683
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[249] = 0.500; // B 29 -112 470 551;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[250] = 0.722; // B 30-10 690 460;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[251] = 0.500; // Germandbls; B 12 -9 468 683;
}

void set_ZapfDingbats(Params *pParams)
{
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[32] = 0.278; // space ; B 0 0 0 0
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[33] = 0.974; // a1 ; B 35 72 939 621 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[34] = 0.961; // a2 ; B 35 81 927 611 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[35] = 0.974; // a202 ; B 35 72 939 621 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[36] = 0.980; // a3 ; B 35 0 945 692 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[37] = 0.719; // a4 ; B 34 139 685 566 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[38] = 0.789; // a5 ; B 35 -14 755 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[39] = 0.790; // a119 ; B 35 -14 755 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[40] = 0.791; // a118 ; B 35 -13 761 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[41] = 0.690; // a117 ; B 34 138 655 553 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[42] = 0.960; // a11 ; B 35 123 925 568 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[43] = 0.939; // a12 ; B 35 134 904 559 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[44] = 0.549; // a13 ; B 29 -11 516 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[45] = 0.855; // a14 ; B 34 59 820 632 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[46] = 0.911; // a15 ; B 35 50 876 642 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[47] = 0.933; // a16 ; B 35 139 899 550 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[48] = 0.911; // a105 ; B 35 50 876 642 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[49] = 0.945; // a17 ; B 35 139 909 553 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[50] = 0.974; // a18 ; B 35 104 938 587 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[51] = 0.755; // a19 ; B 34 -13 721 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[52] = 0.846; // a20 ; B 36 -14 811 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[53] = 0.762; // a21 ; B 35 0 727 692 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[54] = 0.761; // a22 ; B 35 0 727 692 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[55] = 0.571; // a23 ; B -1 -68 571 661 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[56] = 0.677; // a24 ; B 36 -13 642 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[57] = 0.763; // a25 ; B 35 0 728 692 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[58] = 0.760; // a26 ; B 35 0 726 692 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[59] = 0.759; // a27 ; B 35 0 725 692 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[60] = 0.754; // a28 ; B 35 0 720 692 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[61] = 0.494; // a6 ; B 35 0 460 692 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[62] = 0.552; // a7 ; B 35 0 517 692 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[63] = 0.537; // a8 ; B 35 0 503 692 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[64] = 0.577; // a9 ; B 35 96 542 596 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[65] = 0.692; // a10 ; B 35 -14 657 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[66] = 0.786; // a29 ; B 35 -14 751 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[67] = 0.788; // a30 ; B 35 -14 752 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[68] = 0.788; // a31 ; B 35 -14 753 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[69] = 0.790; // a32 ; B 35 -14 756 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[70] = 0.793; // a33 ; B 35 -13 759 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[71] = 0.794; // a34 ; B 35 -13 759 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[72] = 0.816; // a35 ; B 35 -14 782 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[73] = 0.823; // a36 ; B 35 -14 787 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[74] = 0.789; // a37 ; B 35 -14 754 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[75] = 0.841; // a38 ; B 35 -14 807 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[76] = 0.823; // a39 ; B 35 -14 789 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[77] = 0.833; // a40 ; B 35 -14 798 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[78] = 0.816; // a41 ; B 35 -13 782 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[79] = 0.831; // a42 ; B 35 -14 796 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[80] = 0.923; // a43 ; B 35 -14 888 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[81] = 0.744; // a44 ; B 35 0 710 692 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[82] = 0.723; // a45 ; B 35 0 688 692 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[83] = 0.749; // a46 ; B 35 0 714 692 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[84] = 0.790; // a47 ; B 34 -14 756 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[85] = 0.792; // a48 ; B 35 -14 758 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[86] = 0.695; // a49 ; B 35 -14 661 706 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[87] = 0.776; // a50 ; B 35 -6 741 699 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[88] = 0.768; // a51 ; B 35 -7 734 699 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[89] = 0.792; // a52 ; B 35 -14 757 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[90] = 0.759; // a53 ; B 35 0 725 692 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[91] = 0.707; // a54 ; B 35 -13 672 704 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[92] = 0.708; // a55 ; B 35 -14 672 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[93] = 0.682; // a56 ; B 35 -14 647 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[94] = 0.701; // a57 ; B 35 -14 666 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[95] = 0.826; // a58 ; B 35 -14 791 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[96] = 0.815; // a59 ; B 35 -14 780 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[97] = 0.789; // a60 ; B 35 -14 754 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[98] = 0.789; // a61 ; B 35 -14 754 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[99] = 0.707; // a62 ; B 34 -14 673 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[100] = 0.687; // a63 ; B 36 0 651 692 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[101] = 0.696; // a64 ; B 35 0 661 691 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[102] = 0.689; // a65 ; B 35 0 655 692 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[103] = 0.786; // a66 ; B 34 -14 751 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[104] = 0.787; // a67 ; B 35 -14 752 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[105] = 0.713; // a68 ; B 35 -14 678 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[106] = 0.791; // a69 ; B 35 -14 756 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[107] = 0.785; // a70 ; B 36 -14 751 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[108] = 0.791; // a71 ; B 35 -14 757 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[109] = 0.873; // a72 ; B 35 -14 838 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[110] = 0.761; // a73 ; B 35 0 726 692 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[111] = 0.762; // a74 ; B 35 0 727 692 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[112] = 0.762; // a203 ; B 35 0 727 692 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[113] = 0.759; // a75 ; B 35 0 725 692 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[114] = 0.759; // a204 ; B 35 0 725 692 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[115] = 0.892; // a76 ; B 35 0 858 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[116] = 0.892; // a77 ; B 35 -14 858 692 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[117] = 0.788; // a78 ; B 35 -14 754 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[118] = 0.784; // a79 ; B 35 -14 749 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[119] = 0.438; // a81 ; B 35 -14 403 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[120] = 0.138; // a82 ; B 35 0 104 692 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[121] = 0.277; // a83 ; B 35 0 242 692 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[122] = 0.415; // a84 ; B 35 0 380 692 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[123] = 0.392; // a97 ; B 35 263 357 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[124] = 0.392; // a98 ; B 34 263 357 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[125] = 0.668; // a99 ; B 35 263 633 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[126] = 0.668; // a100 ; B 36 263 634 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[128] = 0.390; // a89 ; B 35 -14 356 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[129] = 0.390; // a90 ; B 35 -14 355 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[130] = 0.317; // a93 ; B 35 0 283 692 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[131] = 0.317; // a94 ; B 35 0 283 692 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[132] = 0.276; // a91 ; B 35 0 242 692 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[133] = 0.276; // a92 ; B 35 0 242 692 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[134] = 0.509; // a205 ; B 35 0 475 692 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[135] = 0.509; // a85 ; B 35 0 475 692 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[136] = 0.410; // a206 ; B 35 0 375 692 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[137] = 0.410; // a86 ; B 35 0 375 692 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[138] = 0.234; // a87 ; B 35 -14 199 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[139] = 0.234; // a88 ; B 35 -14 199 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[140] = 0.334; // a95 ; B 35 0 299 692 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[141] = 0.334; // a96 ; B 35 0 299 692 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[161] = 0.732; // a101 ; B 35 -143 697 806 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[162] = 0.544; // a102 ; B 56 -14 488 706 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[163] = 0.544; // a103 ; B 34 -14 508 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[164] = 0.910; // a104 ; B 35 40 875 651 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[165] = 0.667; // a106 ; B 35 -14 633 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[166] = 0.760; // a107 ; B 35 -14 726 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[167] = 0.760; // a108 ; B 0 121 758 569 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[168] = 0.776; // a112 ; B 35 0 741 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[169] = 0.595; // a111 ; B 34 -14 560 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[170] = 0.694; // a110 ; B 35 -14 659 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[171] = 0.626; // a109 ; B 34 0 591 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[172] = 0.788; // a120 ; B 35 -14 754 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[173] = 0.788; // a121 ; B 35 -14 754 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[174] = 0.788; // a122 ; B 35 -14 754 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[175] = 0.788; // a123 ; B 35 -14 754 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[176] = 0.788; // a124 ; B 35 -14 754 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[177] = 0.788; // a125 ; B 35 -14 754 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[178] = 0.788; // a126 ; B 35 -14 754 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[179] = 0.788; // a127 ; B 35 -14 754 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[180] = 0.788; // a128 ; B 35 -14 754 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[181] = 0.788; // a129 ; B 35 -14 754 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[182] = 0.788; // a130 ; B 35 -14 754 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[183] = 0.788; // a131 ; B 35 -14 754 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[184] = 0.788; // a132 ; B 35 -14 754 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[185] = 0.788; // a133 ; B 35 -14 754 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[186] = 0.788; // a134 ; B 35 -14 754 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[187] = 0.788; // a135 ; B 35 -14 754 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[188] = 0.788; // a136 ; B 35 -14 754 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[189] = 0.788; // a137 ; B 35 -14 754 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[190] = 0.788; // a138 ; B 35 -14 754 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[191] = 0.788; // a139 ; B 35 -14 754 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[192] = 0.788; // a140 ; B 35 -14 754 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[193] = 0.788; // a141 ; B 35 -14 754 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[194] = 0.788; // a142 ; B 35 -14 754 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[195] = 0.788; // a143 ; B 35 -14 754 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[196] = 0.788; // a144 ; B 35 -14 754 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[197] = 0.788; // a145 ; B 35 -14 754 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[198] = 0.788; // a146 ; B 35 -14 754 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[199] = 0.788; // a147 ; B 35 -14 754 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[200] = 0.788; // a148 ; B 35 -14 754 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[201] = 0.788; // a149 ; B 35 -14 754 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[202] = 0.788; // a150 ; B 35 -14 754 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[203] = 0.788; // a151 ; B 35 -14 754 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[204] = 0.788; // a152 ; B 35 -14 754 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[205] = 0.788; // a153 ; B 35 -14 754 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[206] = 0.788; // a154 ; B 35 -14 754 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[207] = 0.788; // a155 ; B 35 -14 754 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[208] = 0.788; // a156 ; B 35 -14 754 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[209] = 0.788; // a157 ; B 35 -14 754 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[210] = 0.788; // a158 ; B 35 -14 754 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[211] = 0.788; // a159 ; B 35 -14 754 705 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[212] = 0.894; // a160 ; B 35 58 860 634 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[213] = 0.838; // a161 ; B 35 152 803 540 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[214] = 1.016; // a163 ; B 34 152 981 540 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[215] = 0.458; // a164 ; B 35 -127 422 820 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[216] = 0.748; // a196 ; B 35 94 698 597 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[217] = 0.924; // a165 ; B 35 140 890 552 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[218] = 0.748; // a192 ; B 35 94 698 597 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[219] = 0.918; // a166 ; B 35 166 884 526 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[220] = 0.927; // a167 ; B 35 32 892 660 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[221] = 0.928; // a168 ; B 35 129 891 562 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[222] = 0.928; // a169 ; B 35 128 893 563 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[223] = 0.834; // a170 ; B 35 155 799 537 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[224] = 0.873; // a171 ; B 35 93 838 599 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[225] = 0.828; // a172 ; B 35 104 791 588 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[226] = 0.924; // a173 ; B 35 98 889 594 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[227] = 0.924; // a162 ; B 35 98 889 594 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[228] = 0.917; // a174 ; B 35 0 882 692 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[229] = 0.930; // a175 ; B 35 84 896 608 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[230] = 0.931; // a176 ; B 35 84 896 608 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[231] = 0.463; // a177 ; B 35 -99 429 791 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[232] = 0.883; // a178 ; B 35 71 848 623 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[233] = 0.836; // a179 ; B 35 44 802 648 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[234] = 0.836; // a193 ; B 35 44 802 648 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[235] = 0.867; // a180 ; B 35 101 832 591 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[236] = 0.867; // a199 ; B 35 101 832 591 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[237] = 0.696; // a181 ; B 35 44 661 648 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[238] = 0.696; // a200 ; B 35 44 661 648 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[239] = 0.874; // a182 ; B 35 77 840 619 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[241] = 0.874; // a201 ; B 35 73 840 615 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[242] = 0.760; // a183 ; B 35 0 725 692 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[243] = 0.946; // a184 ; B 35 160 911 533 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[244] = 0.771; // a197 ; B 34 37 736 655 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[245] = 0.865; // a185 ; B 35 207 830 481 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[246] = 0.771; // a194 ; B 34 37 736 655 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[247] = 0.888; // a198 ; B 34 -19 853 712 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[248] = 0.967; // a186 ; B 35 124 932 568 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[249] = 0.888; // a195 ; B 34 -19 853 712 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[250] = 0.831; // a187 ; B 35 113 796 579 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[251] = 0.873; // a188 ; B 36 118 838 578 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[252] = 0.927; // a189 ; B 35 150 891 542 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[253] = 0.970; // a190 ; B 35 76 931 616 ;
	pParams->myObjsTable[pParams->nCurrentParsingFontObjNum]->pGlyphsWidths->pWidths[254] = 0.918; // a191 ; B 34 99 884 593 ;
}
