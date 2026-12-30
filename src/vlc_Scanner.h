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

#ifndef MYSCANNER_INCLUDED
#define MYSCANNER_INCLUDED

#include "vlcpdf_Internal.h"
#include "vlc_Tree.h"
#include "vlc_ObjRefQueueList.h"
#include "vlc_NumStackList.h"
#include "vlc_IntQueueList.h"
#include "vlc_StringQueueList.h"
#include "vlc_DictionaryQueueList.h"
#include "vlc_ContentQueueList.h"
#include "vlc_ScopeHashTable.h"
#include "vlc_TernarySearchTree.h"
#include "vlc_Crypt.h"
#include "vlc_Decode.h"
#include "vlc_GenHashTable.h"
#include "vlRedBlackTrees.h"

#ifndef MAX_STRLEN
#define MAX_STRLEN 4096
#endif

#define MAX_STRING_LENTGTH_IN_CONTENT_STREAM 32767

#define STREAMS_STACK_SIZE 128

#define DELIM_FALSE 0
#define DELIM_SPACECHAR 1
#define DELIM_SPECIALSYMBOL 2

#define CHARSET_ENC_UTF8 0
#define CHARSET_ENC_STD 1
#define CHARSET_ENC_MAC 2
#define CHARSET_ENC_WIN 3
#define CHARSET_ENC_PDF 4

#define FONT_SUBTYPE_Type0 0
#define FONT_SUBTYPE_Type1 1
#define FONT_SUBTYPE_MMType1 2
#define FONT_SUBTYPE_Type3 3
#define FONT_SUBTYPE_TrueType 4
#define FONT_SUBTYPE_CIDFontType0 5
#define FONT_SUBTYPE_CIDFontType2 6
#define FONT_SUBTYPE_Unknown 7

#define BASEFONT_NoPredef 0
#define BASEFONT_Courier 1
#define BASEFONT_Courier_Bold 2
#define BASEFONT_Courier_BoldOblique 3
#define BASEFONT_Courier_Oblique 4
#define BASEFONT_Helvetica 5
#define BASEFONT_Helvetica_Bold 6
#define BASEFONT_Helvetica_BoldOblique 7
#define BASEFONT_Helvetica_Oblique 8
#define BASEFONT_Symbol 9
#define BASEFONT_Times_Bold 10
#define BASEFONT_Times_BoldItalic 11
#define BASEFONT_Times_Italic 12
#define BASEFONT_Times_Roman 13
#define BASEFONT_ZapfDingbats 14

#define DICTIONARY_TYPE_GENERIC 0
#define DICTIONARY_TYPE_RESOURCES 1
#define DICTIONARY_TYPE_XOBJ 2
#define DICTIONARY_TYPE_FONT 3
#define DICTIONARY_TYPE_GS 4

#define MACHINE_ENDIANNESS_UNKNOWN 0
#define MACHINE_ENDIANNESS_LITTLE_ENDIAN 1
#define MACHINE_ENDIANNESS_BIG_ENDIAN 2

#define STREAM_TYPE_GENERIC 0
#define STREAM_TYPE_CMAP 1
#define STREAM_TYPE_CODE_TO_CID 3
#define STREAM_TYPE_TOUNICODE 2

#define OBJ_TYPE_FREE 0
#define OBJ_TYPE_IN_USE 1
#define OBJ_TYPE_STREAM 2
#define OBJ_TYPE_RESERVED 3
#define OBJ_TYPE_UNKNOWN 4

#define TJSTACK_ITEMTYPE_STRING 1
#define TJSTACK_ITEMTYPE_NUMBER 2

#define WRITING_MODE_HORIZONTAL 0
#define WRITING_MODE_VERTICAL 1

// appearance order
#define SORT_GLYPHS_BY_ROW 1
#define SORT_GLYPHS_BY_APPEARANCE 2

#ifndef FONT_CACHE_SIZE
#define FONT_CACHE_SIZE 8
#endif

typedef struct tagParams *ParamsPtr;
typedef unsigned char (*pfnReadNextChar)(ParamsPtr pParams);

typedef enum tagTokenType
{
	/*  0 */ T_ERROR = 0,
	/*  1 */ T_UNKNOWN,
	/*  2 */ T_EOF,
	/*  3 */ T_STRING,
	/*  4 */ T_STRING_LITERAL,
	/*  5 */ T_STRING_HEXADECIMAL,
	/*  6 */ T_NAME,
	/*  7 */ T_INT_LITERAL,
	/*  8 */ T_REAL_LITERAL,
	/*  9 */ T_OPAREN,	   // '('
	/* 10 */ T_CPAREN,	   // ')'
	/* 11 */ T_QOPAREN,	   // '['
	/* 12 */ T_QCPAREN,	   // ']'
	/* 13 */ T_DICT_BEGIN, // '<<'
	/* 14 */ T_DICT_END,   // '>>'
	/* 15 */ T_KW_NULL,
	/* 16 */ T_KW_OBJ,
	/* 17 */ T_KW_ENDOBJ,
	/* 18 */ T_KW_STREAM,
	/* 19 */ T_KW_ENDSTREAM,
	/* 20 */ T_KW_FALSE,
	/* 21 */ T_KW_TRUE,
	/* 22 */ T_KW_R, // 'R'

	/* 23 */ T_LEFT_CURLY_BRACKET,	// '{'
	/* 24 */ T_RIGHT_CURLY_BRACKET, // '}'

	/* 25 */ T_VOID_STRING,

	/* 26 */ T_CONTENT_LQUOTE, // '<'
	/* 27 */ T_CONTENT_RQUOTE, // '>'

	/* 28 */ T_CONTENT_OP_BI, // 'BI'
	/* 29 */ T_CONTENT_OP_ID, // 'ID'
	/* 30 */ T_CONTENT_OP_EI, // 'EI'

	/* 31 */ T_CONTENT_OP_begincodespacerange,
	/* 32 */ T_CONTENT_OP_endcodespacerange,
	/* 33 */ T_CONTENT_OP_beginbfchar,
	/* 34 */ T_CONTENT_OP_endbfchar,
	/* 35 */ T_CONTENT_OP_beginbfrange,
	/* 36 */ T_CONTENT_OP_endbfrange,
	/* 37 */ T_CONTENT_OP_begincidchar,
	/* 38 */ T_CONTENT_OP_endcidchar,
	/* 39 */ T_CONTENT_OP_begincidrange,
	/* 40 */ T_CONTENT_OP_endcidrange,
	/* 41 */ T_CONTENT_OP_beginnotdefrange,
	/* 42 */ T_CONTENT_OP_endnotdefrange,
	/* 43 */ T_CONTENT_OP_beginnotdefchar,
	/* 44 */ T_CONTENT_OP_endnotdefchar,
	/* 45 */ T_CONTENT_OP_usecmap,

	/* 46 */ T_CONTENT_OP_BT, // 'BT' -> Begin Text
	/* 47 */ T_CONTENT_OP_ET, // End Text
	/* 48 */ T_CONTENT_OP_TD,
	/* 49 */ T_CONTENT_OP_Td,
	/* 50 */ T_CONTENT_OP_Tm,
	/* 51 */ T_CONTENT_OP_TSTAR, // 'T*'
	/* 52 */ T_CONTENT_OP_Tj,
	/* 53 */ T_CONTENT_OP_TJ,
	/* 54 */ T_CONTENT_OP_SINGLEQUOTE, // '''
	/* 55 */ T_CONTENT_OP_DOUBLEQUOTE, // '"'
	/* 56 */ T_CONTENT_OP_Tc,
	/* 57 */ T_CONTENT_OP_Tw,
	/* 58 */ T_CONTENT_OP_Tz,
	/* 59 */ T_CONTENT_OP_TL,
	/* 60 */ T_CONTENT_OP_Ts,
	/* 61 */ T_CONTENT_OP_Tr,
	/* 62 */ T_CONTENT_OP_Tf,
	/* 63 */ T_CONTENT_OP_Do, // 'Do'

	/* 64 */ T_CONTENT_OP_cm,
	/* 65 */ T_CONTENT_OP_q,
	/* 66 */ T_CONTENT_OP_Q,
	/* 67 */ T_CONTENT_OP_MP,
	/* 68 */ T_CONTENT_OP_DP,
	/* 69 */ T_CONTENT_OP_BMC,
	/* 70 */ T_CONTENT_OP_BDC,
	/* 71 */ T_CONTENT_OP_EMC,

	/* 72 */ T_CONTENT_OP_BX,
	/* 73 */ T_CONTENT_OP_EX,

	/* 74 */ T_CONTENT_OP_w,
	/* 75 */ T_CONTENT_OP_J,
	/* 76 */ T_CONTENT_OP_j,
	/* 77 */ T_CONTENT_OP_M,
	/* 78 */ T_CONTENT_OP_d,
	/* 79 */ T_CONTENT_OP_ri,
	/* 80 */ T_CONTENT_OP_i,
	/* 81 */ T_CONTENT_OP_gs,

	/* 82 */ T_CONTENT_OP_m,
	/* 83 */ T_CONTENT_OP_l,
	/* 84 */ T_CONTENT_OP_c,
	/* 85 */ T_CONTENT_OP_v,
	/* 86 */ T_CONTENT_OP_y,
	/* 87 */ T_CONTENT_OP_h,
	/* 88 */ T_CONTENT_OP_re,

	/* 89 */ T_CONTENT_OP_S,
	/* 90 */ T_CONTENT_OP_s,
	/* 91 */ T_CONTENT_OP_f,
	/* 92 */ T_CONTENT_OP_F,
	/* 93 */ T_CONTENT_OP_fSTAR, // 'f*'
	/* 94 */ T_CONTENT_OP_B,
	/* 95 */ T_CONTENT_OP_BSTAR, // 'B*'
	/* 96 */ T_CONTENT_OP_b,
	/* 97 */ T_CONTENT_OP_bSTAR, // 'b*'
	/* 98 */ T_CONTENT_OP_n,

	/* 99 */ T_CONTENT_OP_W,
	/* 100 */ T_CONTENT_OP_WSTAR, // 'W*'

	/* 101 */ T_CONTENT_OP_d0,
	/* 102 */ T_CONTENT_OP_d1,

	/* 103 */ T_CONTENT_OP_CS,
	/* 104 */ T_CONTENT_OP_cs,
	/* 105 */ T_CONTENT_OP_SC,
	/* 106 */ T_CONTENT_OP_SCN,
	/* 107 */ T_CONTENT_OP_sc,
	/* 108 */ T_CONTENT_OP_scn,
	/* 109 */ T_CONTENT_OP_G,
	/* 110 */ T_CONTENT_OP_g,
	/* 111 */ T_CONTENT_OP_RG,
	/* 112 */ T_CONTENT_OP_rg,
	/* 113 */ T_CONTENT_OP_K,
	/* 114 */ T_CONTENT_OP_k,

	/* 115 */ T_CONTENT_OP_sh
} TokenTypeEnum;

typedef enum tagTrailerStates
{
	S_Error,
	S_Size,
	S_Prev,
	S_Root,
	S_ID,
	S_Info,
	S_Encrypt
} TrailerStates;

typedef enum tagObjsTypes
{
	OBJ_TYPE_GENERIC,
	OBJ_TYPE_PAGES,
	OBJ_TYPE_PAGE
} ObjsTipes;

typedef struct tagToken
{
	TokenTypeEnum Type;
	char vChar;
	int vInt;
	double vDouble;
	char *vString;
	int vStringLen;
} Token;

typedef struct tagPdfIndirectObject
{
	uint32_t Type;
	uint32_t Number;
	uint32_t Generation;
	uint32_t Offset;
	uint32_t StreamOffset;
	uint32_t StreamLength;
	unsigned char *pszDecodedStream;
	int32_t numObjParent;  // Used for 'Pages' type objects (internal page tree names) or 'Page'
	uint32_t genObjParent; // Used for 'Pages' type objects (internal page tree names) or 'Page'
	Tree *pTreeNode;
} PdfIndirectObject;

typedef struct tagTrailerIndex
{
	int FirstObjNumber;
	int NumberOfEntries;
} TrailerIndex;

typedef struct tagPdfTrailer
{
	int Size;
	int Prev;
	PdfIndirectObject Root;
	PdfIndirectObject Info;
	PdfIndirectObject Encrypt;
	TrailerIndex **pIndexArray;
	int indexArraySize;

	// File identifier ID[0], binary data.
	unsigned char *pID0Bytes;
	size_t lenID0;

	// File identifier ID[1], binary data.
	unsigned char *pID1Bytes;
	size_t lenID1;
} PdfTrailer;

typedef struct tagPdfCryptData
{
	// Required
	char szFilter[MAX_LEN_STR + 1];

	int V;

	int R;

	char szO[MAX_LEN_STR + 1];

	char szU[MAX_LEN_STR + 1];

	char szOE[MAX_LEN_STR + 1];

	char szUE[MAX_LEN_STR + 1];

	int P;

	char szPerms[MAX_LEN_STR + 1];

	// Optional
	char szSubFilter[MAX_LEN_STR + 1];
	int Length;

	char szStmF[MAX_LEN_STR + 1];
	char szStrF[MAX_LEN_STR + 1];
	char szEFF[MAX_LEN_STR + 1];

	int EncryptMetadata; // boolean
} PdfCryptData;

typedef struct tagTransMatrix
{
	double a; // Scaling sx
	double b; // Rotating counterclockwise by x radians about (b, 0)
	double c; // Rotating counterclockwise by x radians about (0, c)
	double d; // Scaling sy
	double e; // Translation dx
	double f; // Translation dy
} TransMatrix;

typedef struct tagGlyphsWidths
{
	int FirstChar;
	int LastChar;
	int WidthsArraySize;
	int WidthsPhysSize; // elementi realmente allocati in pWidths (<= WidthsArraySize); oltre, il valore logico e' -1.0
	double *pWidths;
	double MissingWidth;
	double AvgWidth;
	double MaxWidth;
	double dFontSpaceWidth;
	double dFontLmWidth; // m
	double dFontUmWidth; // M
	int WritingMode;
	double DW; // Type0 Font only; Default Width.
			   // VerticalDataWriting DW2; // Type0 Font only; Default Width; Vertical writing.
} GlyphsWidths;

// Structure for CID mapping -> Unicode
typedef struct
{
	int cid;
	uint32_t unicode;
} CidToUnicodeMap;

typedef struct tagTextState
{
	double Tc;
	double Tw;
	double Th;
	double Tl;
	double Tfs;
	double Trise;
	int Tr;
	int nFontObjNum; // font selected by 'Tf' or 'gs' (0 = none): the font is part of the graphics state
} TextState;

typedef struct tagTJStackItem
{
	int Type;
	double dNum;
	wchar_t *pEncodingString;
	wchar_t *pUtf8String;
	size_t lenUtf8String;
	unsigned char *pRawBytes;
	size_t rawBytesLen;
} TJStackItem;

typedef struct tagPdfObjsTableItem
{
	PdfIndirectObject Obj;
	MyObjRefList_t myXObjRefList;
	MyObjRefList_t myFontsRefList;
	MyObjRefList_t myGsRefList;
	MyIntQueueList_t queueContentsObjRefs; // Code of references to obj
										   // which contain content(stream) of the page.
	// Only for font objects:
	GlyphsWidths *pGlyphsWidths;
	unsigned char *pszDirectFontResourceString;
	uint32_t lenDirectFontResourceString;
	unsigned char *pszDirectGsResourceString;
	uint32_t lenDirectGsResourceString;
	uint8_t bFontUnreadable; // the font object could not be read: do not try again (last: fits in the padding)
} PdfObjsTableItem;

typedef struct tagPage
{
	int32_t numObjNumber;
	int32_t numObjParent;
	Scope myScopeHT_XObjRef;
	Scope myScopeHT_FontsRef;
	Scope myScopeHT_GsRef;
	int numObjContent;
	int bContentIsPresent;
	MyIntQueueList_t queueContentsObjRefs; // References to objs containing content(stream) of the page
	MyContentQueueList_t queueContens;	   // Happy page. Each element of the tail contains the offset of the stream and its length, not the real stream.
} Page;

typedef struct tagStreamsStack
{
	int blockLen;
	int blockCurPos;
	int bStreamState;
	int bStringIsDecoded;
	unsigned char *pszDecodedStream;
	size_t DecodedStreamSize;
	int bXObjNameValid; // the frame is a Form XObject invoked by 'Do': name and object to re-enable at the end
	char szXObjName[128];
	int nXObjRef;
	// Graphics state of the caller, restored when the Form XObject ends
	TextState dsSavedTextState;
	TransMatrix dsSavedCTM;
	int nSavedCTMStackTop;
} StreamsStack;

typedef struct tagCodeSpaceRange
{
	uint32_t nFrom;
	uint32_t nTo;
	uint32_t nNumBytes;
} CodeSpaceRange_t;

typedef struct tagObjStm
{
	int N;
	int First;
	int Extend;
	unsigned char *pszDecodedStream;
	size_t nDecodedStreamSize;
} ObjStm;

typedef struct tagMyPredefinedCMapDef
{
	char szUseCMap[128];
	unsigned char *pszDecodedStream;
	size_t DecodedStreamSize;
} MyPredefinedCMapDef;

typedef struct tagParams *ParametersPtr;

typedef struct tag_vlrbtKey
{
	double row;
	double col;
	int32_t ord;
} vlrbtKey_t;

typedef struct tag_vlrbtData
{
	// One of these is kept for every glyph of a page: only what is read later belongs here.
	// Fields are ordered by size to avoid padding.
	ParametersPtr pParams;

	double xCoordNext;

	wchar_t c;
	uint32_t currFontObjRef;

	float widthScaled;
	float currFontSpaceWidthScaled;
	float avgWidthScaled;
	float currFontUmWidthScaled;
	float spaceScaleX; /* device units per text-space unit when Tfs != 1 (1.0 otherwise): scales the word-gap thresholds */

	float Tc;
	float Tfs;
	float Trise;
	float fEmSize;	 // font size on the page (Tfs scaled by the text and transformation matrices)
	float fTracking; // letter spacing of the run of text this glyph belongs to (device units, 0 = none)
	float fGapScale; // factor for the word-gap threshold (0 = unchanged)

	int16_t nCurrentFontSubtype;
	int16_t nCurrentCIDFontSubtype;
	uint8_t bFromActualText;
	uint8_t bWordGapViaTc;
	uint8_t bSkip; // glyph discarded by NormalizeGlyphOrder (blank placeholder covered by another glyph)
	uint8_t bFirstGlyphOfString;
	uint8_t nStringLen;
	uint8_t nSeqIdx; // position in the characters of a ligature (0 for the first one and for plain glyphs)
} vlrbtData_t;

typedef struct tagFontCacheEntry
{
	int objNum;
	int nCurrentFontSubtype;
	int nCurrentCIDFontSubtype;
	int bEncodigArrayAlreadyInit;
	int bCurrentFontIdentityH;
	int bCurrentFontHasDirectEncodingArray;
	int nCurrentEncodingObj;
	int nToUnicodeStreamObjRef;
	char szTemp[MAX_STRLEN];
	int nCurrentUseCMapRef;
	char szUseCMap[MAX_STRLEN];
	int nCurrentFontCodeSpacesNum;
	int nCurrFontDescriptorRef;
	char szBaseFont[1024];
	char szCIDOrdering[64];
	int nDescendantFontRef;
	double dCurrFontSpaceWidth;
	double dCurrFontSpaceWidthScaled;
	double dCurrFontAvgWidth;
	double dCurrFontMaxWidth;
	double dCurrFontLmWidth;
	double dCurrFontLmWidthScaled;
	double dCurrFontUmWidth;
	double dCurrFontUmWidthScaled;
	int bWisPresent;
	int nCurrFontWritingMode;
	int nCurrentParsingFontWidthsArrayRef;
	int bFontWidthsArrayState;
	int nCurrentBaseFont;
	int bHasCodeSpaceTwoByte;
	int bHasCodeSpaceOneByte;
	int dimCustomizedFont_CharSet;
	int bCurrParsingFontIsCIDFont;
	int bCurrFontSpaceWidthIsZero;
	CodeSpaceRange_t *pCodeSpaceRangeArray;
	int nEncodingArrayType;
	wchar_t *paCustomizedFont_CharSet;
	wchar_t **sequences;
	int nNonNulLSequences;
	unsigned long nLastUse;
	uint16_t *paCodeToCID; // embedded Encoding CMap: character code -> CID, NULL if not needed
} FontCacheEntry;

typedef int (*OnUserPasswordCallback)(void *pUser,
									  const char *pdf_filename,
									  const char *error_msg,
									  char *out_password,
									  size_t max_password_len,
									  size_t *out_password_len);

// Used to determine, line by line, whether RTL text is stored in visual or logical order (used by vlc_Parser.c).
// It is contained within Params, so there are no global variables.
typedef struct tagBidiState
{
	int *pLineVisual; // per row: 1 = visual, 0 = logical, -1 = unknown
	size_t nLines;
	size_t nCap;
	int nVis;
	int nLog;
} BidiState;

typedef struct tagParams
{
	Token myToken;
	Token myTokenLengthObj;

	int nLastParsedFontObjNum;

	FontCacheEntry *myFontCache[FONT_CACHE_SIZE];
	int nFontCacheCount;
	unsigned long nFontCacheClock;
	int nNonNulLSequences;

	int bCurrTokenIsOperator;

	pfnReadNextChar pReadNextChar;

	char szError[8192];

	// Pointer to callback function for password
	OnUserPasswordCallback pOnUserPassword;
	void *pOnUserPasswordUser; // 'pUser' argument passed to the password callback

	GenHashTable_t myHT_ImageObjs;

	int bInternalDict;
	int bCidFontArrayInsteadDict;
	int bInlineDescendantFont; // the CIDFont dictionary is inside the /DescendantFonts array

	uint32_t bPdfHasText;

	uint32_t currentFileOffset;
	uint32_t lastTokenOffset;

	uint32_t nCurrentParsingObj;
	uint32_t nCurrentParsingLengthObj;

	uint32_t nCurrentPageParsingObj;

	MyNumStackList_t myCurrFontWidthsStack;
	int32_t nCurrFontDescriptorRef;
	char szBaseFont[1024];
	uint32_t nCurrentParsingFontObjNum;
	uint32_t nCurrentParsingCIDFontObjNum;
	uint32_t nCurrentParsingFontWidthsArrayRef;
	uint32_t nCurrentParsingFontDW2WidthsArrayRef;
	int bFontWidthsArrayState;
	int nCurrentBaseFont;

	int bParsingCIDSystemInfo;

	char szCIDOrdering[64];

	vlRedBlackTree myRedBlackTree;
	vlrbtKey_t myRedBlackTreeKey;
	vlrbtData_t myRedBlackTreeData;

	wchar_t *pText;
	unsigned char *pTextFromActualText;
	double *pLineInfo; // per line of pText (plain extraction): start x, row, font size (3 doubles); used by --dehyphenate
	size_t nLineInfo;
	size_t nLineInfoCap;
	uint32_t TextLength;

	int bCurrFontSpaceWidthIsZero;

	vlrbtTreeNode *pLastNode;
	double dLastCharFontSize;

	wchar_t cLastChar;
	wchar_t cLastCharEncoding;
	double dLastCharWidth;
	double Tj;

	double dCurrFontLmWidth; // m
	double dCurrFontLmWidthScaled;
	double dCurrFontUmWidth; // M
	double dCurrFontUmWidthScaled;

	double dCurrFontSpaceWidth;
	double dCurrFontSpaceWidthScaled;
	double dCurrFontAvgWidth;
	double dCurrFontMaxWidth;
	double dCurrFontAvgWidthScaled;
	double dCurrFontMaxWidthScaled;
	GlyphsWidths *pCurrFontGlyphsWidths;

	struct
	{
		wchar_t c;
		double row;
		double col;
		uint8_t seq;
	} recentGlyphs[128];
	int recentGlyphCount;
	int recentGlyphHead;
	vlrbtTreeNode *pLastAcceptedNode;
	vlrbtTreeNode **pGlyphNodes; // scratch array used by NormalizeGlyphOrder
	size_t nGlyphNodes;
	double xCoordPrev;
	double xCoordNextPrev;
	double yCoordNextPrev;
	TransMatrix dsTextMatrix;
	TransMatrix dsLineMatrix;
	TransMatrix dsRenderingMatrix;
	TextState dsTextState;
	TransMatrix dCTM_Stack[1024];
	TextState dsTextStateStack[1024]; // saved by q and restored by Q, together with the CTM
	int nCTM_StackTop;

	char szExtArraySizeCurrKeyName[MAX_STRLEN];

	int bCurrParsingFontIsCIDFont;
	int bWisPresent;

	int nCurrFontWritingMode;

	uint32_t nDescendantFontRef;
	int bMakeDirectFontResourceString;
	int bMakeDirectGsResourceString;
	unsigned char *pszDirectFontResourceString;
	uint32_t lenDirectFontResourceString;
	char szDirectFontResourceName[MAX_STRLEN];
	unsigned char *pszDirectGsResourceString;
	uint32_t lenDirectGsResourceString;
	char szDirectGsResourceName[MAX_STRLEN];
	uint32_t nSizeDirectResourceString;

	double xCoordNext;

	int bParsingEncryptObj;

	int bParsingFontObj;
	int bParsingGsObj;

	uint32_t nCurrentGsObjFontObjNum;
	double dCurrentGsObjFontSize;

	int nCotDictLevel;
	int nCotArrayLevel;
	uint32_t nCotObjType;

	int bOptVersionOrHelp;
	char szPath[MAX_LEN_STR + 1];
	char szFilePdf[MAX_LEN_STR + 1];
	int fromPage;
	int toPage;
	int bNoSubDirs;
	int nSortGlyphs;
	int bLayout;
	int nDehyphenateMode;
	wchar_t *pHeldPageText; // page ending with a hyphen, waiting for the next one
	size_t nHeldPageLen;
	int nHeldPage;
	int bPageStartDeferred;
	wchar_t *pHeldSearchPrefix;
	int nHeldSearchPage;
	int bHeldSearchDeferred;
	TernarySearchTree_t heldSearchTST;
	void *pHeldPageWordPosMap;
	uint32_t nHeldPageTokenIndex;
	wchar_t *pHeldSearchPageText;
	int nHeldSearchPageTextLen;
	void *pHeldSearchPageGlyphBBoxes;
	size_t nHeldSearchPageGlyphBBoxes;
	size_t nHeldSearchPageGlyphBBoxesCap;
	wchar_t *pHeldSearchNormText;
	size_t nHeldSearchNormTextLen;
	size_t nLayoutTextCap;
	void *pLayoutGlyphs;
	size_t nLayoutGlyphCount;
	size_t nLayoutGlyphCap;
	wchar_t szWordsToSearch[MAX_LEN_STR + 1];
	char szOutputFile[MAX_LEN_STR + 1];

	wchar_t **pWordsToSearchArray;
	int countWordsToSearch;
	int nMatchMode; // vlcpdf_MatchMode: whole word (0), prefix, suffix, contained

	char *lexeme;
	char *lexemeTemp;

	int nThisMachineEndianness;

	char szFileName[PATH_MAX];
	FILE *fp;
	FILE *fpLengthObjRef;

	FILE *fpOutput;
	FILE *fpErrors; // (command-line program only) log file opened by the caller: the library uses it only for dumping invalid objects, if it is not NULL

	char szPdfHeader[128];
	char szPdfVersion[128];
	char szPdfVersionFromCatalog[128];

	int countArrayScope;

	unsigned char *myBlock;
	unsigned long int nMyBlockSize;

	// Stream (pointer + size), of which myBlock currently contains an exact copy; NULL = invalid content.
	const unsigned char *pMyBlockSrc;
	unsigned long int nMyBlockSrcSize; // actual size, in bytes, of the buffer myBlock (0 if not allocated)
	int blockLen;
	int blockCurPos;

	unsigned char *myBlockLengthObj;
	int blockLenLengthObj;
	int blockCurPosLengthObj;

	unsigned char *myBlockToUnicode;
	int blockLenToUnicode;
	int blockCurPosToUnicode;

	int bStreamType;
	int bStreamState;
	int bStringIsDecoded;

	int bInXObj;
	int bXObjIsIndirect;
	int nXObjRef;
	int bIsInXObjState;
	int bXObjIsImage;

	int bInFontObj;
	int bFontObjIsIndirect;
	int nFontObjRef;
	int bIsInFontObjState;

	int bInGsObj;
	int bGsObjIsIndirect;
	int nGsObjRef;
	int bIsInGsObjState;

	int nToUnicodeStreamObjRef;
	int bStreamStateToUnicode;
	int bSingleObjectParse; // 1 while ParseSingleObject/ExportPdfToQdf read an object dictionary: any filter name is accepted

	int bReadingStringsFromDecodedStream;
	uint16_t myCID;
	int bReadingStringState;

	StreamsStack myStreamsStack[STREAMS_STACK_SIZE];
	int nStreamsStackTop;

	int nScope;

	int nDictionaryType;

	uint32_t nCurrentFontCodeSpacesNum;
	CodeSpaceRange_t *pCodeSpaceRangeArray;
	int bHasCodeSpaceOneByte;
	int bHasCodeSpaceTwoByte;

	// ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------

	GenHashTable_t myCMapHT;
	int bCMapHTInitialized;
	int bSuppressErrors;
	int bRecoveredTrailer;

	// GenHashTable t myHT;
	TernarySearchTree_t myTST;

	int idxCurrentWordChar;
	int idxPreviousWordChar;
	wchar_t *pwszCurrentWord;
	wchar_t *pwszPreviousWord;

	int bStateSillab;

	HashTable_t myCharSetHashTable;

	wchar_t *pEncodingString;

	wchar_t *pUtf8String;
	size_t lenUtf8String;

	wchar_t aUtf8CharSet[256];
	wchar_t aSTD_CharSet[256];
	wchar_t aMAC_CharSet[256];
	wchar_t aWIN_CharSet[256];
	wchar_t aPDF_CharSet[256];

	wchar_t aMACEXP_CharSet[256];

	wchar_t *paCustomizedFont_CharSet;
	int dimCustomizedFont_CharSet;

	wchar_t *pArrayUnicode;

	// multi-codepoint sequences for CID (for Hindi, Thai compound, etc.)
	wchar_t **sequences;   // array of 0x10000 pointers; sequences[cid] = NULL or string of 1+ wchar t + '\0'
	uint16_t *paCodeToCID; // embedded Encoding CMap: character code -> CID, NULL if not needed

	wchar_t *pCurrentEncodingArray;

	// Last raw string read by content stream (for Tj/'/)
	unsigned char *pLastRawStringBytes;
	size_t nLastRawStringBytesLen;

	// Indicates that the next string token contains the value of /ActualText.
	int bReadingActualTextValue;

	// Unicode text currently active between BDC and EMC.
	wchar_t *pActualTextUnicode;
	size_t nActualTextUnicodeLen;
	size_t nActualTextUnicodePos;
	int bActualTextActive;
	int bActualTextHasLastPosition;
	vlrbtKey_t actualTextLastKey;
	vlrbtData_t actualTextLastData;

	// ---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------

	int bOnParseEncryptObject;
	int isEncrypted;
	int bSkipCurrentPdf;
	int bInfoObjectParsed; // 0 = unprinted metadata, 1 = printed
	int bOnParseInfoObject;

	int dimFile;

	PdfTrailer myPdfTrailer;
	int trailerW1;
	int trailerW2;
	int trailerW3;
	MyIntQueueList_t queueTrailerIndex;
	MyIntQueueList_t queueTrailerW;

	PdfCryptData myPdfCryptData;

	PdfCryptoParams *pCryptoParams;

	// Buffer possessed by the parser for the binary strings of the Encrypt dictionary.
	unsigned char *pCryptoOwnedO;
	unsigned char *pCryptoOwnedU;
	unsigned char *pCryptoOwnedOE;
	unsigned char *pCryptoOwnedUE;
	unsigned char *pCryptoOwnedPerms;

	ObjStm currentObjStm;

	int nXRefStreamObjNum;
	uint32_t offsetXRefObjStream;
	int nCurrentTrailerIntegerNum;
	int bIsLastTrailer;

	PdfObjsTableItem **myObjsTable;
	uint32_t nObjsTableSizeFromPrescanFile;

	int nStackStringOpenParen;
	int nFileErrorCount;		// errors written in the log file while processing the current file
	int nFileWarningCount;		// warning (messages starting with "WARNING") written in the log file for current file
	int bShowErrors;			// option --show errors: show to video (stderr) the number of errors per file
	int bShowWarnings;			// option --show warnings: show to video (stderr) the number of warnings for file
	int64_t nTotFilesProcessed; // total counters from the last call to Parse (see vlcpdf_GetStats)
	int64_t nTotFilesWithErrors;
	int64_t nTotFilesWithWarnings;
	int64_t nTotFilesSkippedForPassword;

	// Uscita del testo (callback dell'API pubblica; NULL = non richiesto)
	vlcpdf_FileStartCallback pfnFileStart;
	void *pFileStartUser;
	vlcpdf_MessageCallback pfnMessage;
	void *pMessageUser;
	vlcpdf_PageStartCallback pfnPageStart;
	void *pPageStartUser;
	vlcpdf_PageTextCallback pfnPageText;
	void *pPageTextUser;
	vlcpdf_WordFoundCallback pfnWordFound;
	void *pWordFoundUser;

	int nCurrentPage;	   // page being processed (1-based)
	int bPageTextEmitted;  // the text callback has already been invoked for the current page
	int bCancelRequested;  // a callback has requested an interruption
	int nOctalFilterState; // state of the filter for octal sequences "\ddd" in the final text (0..3)

	MyNumStackList_t myNumStack;
	char szCurrKeyName[MAX_STRLEN];
	char szCurrResourcesKeyName[MAX_STRLEN];
	PdfIndirectObject ObjPageTreeRoot;
	int nCountPagesFromPdf;
	MyIntQueueList_t myPagesQueue;
	Tree *pPagesTree;
	Page *pPagesArray;
	int eCurrentObjType;
	int nCurrentObjNum;
	int nObjToParse;
	int nCountPageFound;
	int nCountPageAlreadyDone;
	int nCurrentPageNum;
	int nPreviousPageNum;

	int nCurrentNumPageObjContent;
	int bCurrentContentIsPresent;

	int nCurrentPageParent; // 0 if root node; otherwise whole > 0 indicates the parent node of the current page

	int nCurrentPageResources; // 0 if the page has no references to Resources;
							   // -1 if the page inherits Resources from one of its parents;
							   // otherwise a whole greater than zero
							   // which indicates the reference to the number of the Resources object.

	int bXObjectKeys;
	int bFontsKeys;
	int bGsKeys;

	int bCurrentPageHasDirectResources;

	int bCurrentFontHasDirectEncodingArray;

	int bPrePageTreeExit;

	int nCurrentXObjResourcesRef;

	int nCurrentXObjRef;
	MyObjRefList_t myXObjRefList;
	char szTemp[MAX_STRLEN];
	int nTemp;

	int nCurrentFontsRef;
	MyObjRefList_t myFontsRefList;
	int nCurrentFontSubtype;
	int nCurrentCIDFontSubtype;

	int nCurrentGsRef;
	MyObjRefList_t myGsRefList;

	int nCurrentEncodingObj;
	int bCurrentFontIdentityH;

	int nCurrentUseCMapRef;
	char szUseCMap[MAX_STRLEN];
	int bEncodigArrayAlreadyInit;

	unsigned long int nNumBytesReadFromCurrentStream;
	int bUpdateNumBytesReadFromCurrentStream;
	MyContent_t CurrentContent;
	int nCurrentStreamLenghtFromObjNum;
	int bStreamLengthIsPresent;
	MyData_t myDataDecodeParams;
	int nCountDecodeParams;
	int nCountFilters;

	BidiState myBidi; // decision status regarding visual/logical ordering for RTL text (see vlc_Parser.c)

	// Image extraction state (vlc_PdfImages.c)
	int bExtractImagesMode;
	int nImageExtractFormat;
	int nCurrentPageImageIndex;
	vlcpdf_ImageCallback pfnImageCallback;
	void *pImageCallbackUser;

	// Sentence search and word frequency extraction state
	wchar_t *pSentenceToSearch;
	size_t nSentenceToSearchLen;
	int bSentenceExactSpaces;
	uint32_t nLastMatchCount;

	int bExtractWordsMode;
	int nWordOrderMode;
	vlcpdf_ExtractedWordCallback pfnExtractedWordCallback;
	void *pExtractedWordUser;
	uint32_t nExtractedScriptsMask;

	// Per-page word extraction with token positions
	int bExtractPageWordsMode;
	uint32_t nCurrentPageTokenIndex;
	void *pPageWordPosMap;
	vlcpdf_PageWordsCallback pfnPageWordsCallback;
	void *pPageWordsUser;

	// Bounding box tracking for word and sentence matches
	int bHasLastMatchBBox;
	vlcpdf_Rect lastMatchBBox;
	void (*pfnOnOpenedDoc)(struct tagParams *, void *);
	void *pOnOpenedDocUser;
	void *pPageGlyphBBoxes;
	size_t nPageGlyphBBoxes;
	size_t nPageGlyphBBoxesCap;
} Params;

typedef enum tagStates
{
	S0,
	S1,
	S2,
	S3,
	S4,
	S5,
	S6,
	S7,
	S8,
	S9,
	S10,
	S11,
	S12,
	S13,
	S14,
	S15,
	S16,
	S17,
	S18,
	S19,
	S20,
	S21
} States;

// It states the Set function somewhere in the header
void SetOnUserPasswordCallback(Params *pParams, OnUserPasswordCallback callback, void *pUser);

// Library messages: single exit point (message callback; if no callback is provided, messages are discarded).
//   myEmitMessage:      sends the message to the callback without counting it.
//   myShowErrorMessage: classifies the message (prefix "WARNING" = warning; otherwise, error), updates file counters, and sends it.
//                       bPrintToErrorFile = 0 (used only in debug statements): sends as an informational message without counting it.
//   myReportError / myReportWarning: same as myShowErrorMessage, but with printf-style formatting.
void myEmitMessage(Params *pParams, vlcpdf_MessageLevel level, const char *szMsg);
int myShowErrorMessage(Params *pParams, const char *szMsg, int bPrintToErrorFile);
#if defined(__GNUC__)
void myReportError(Params *pParams, const char *szFormat, ...) __attribute__((format(printf, 2, 3)));
void myReportWarning(Params *pParams, const char *szFormat, ...) __attribute__((format(printf, 2, 3)));
#else
void myReportError(Params *pParams, const char *szFormat, ...);
void myReportWarning(Params *pParams, const char *szFormat, ...);
#endif

unsigned char ReadNextChar(Params *pParams);

unsigned char ReadNextCharFromStmObjStream(Params *pParams);

void PrintTokenTrailer(Token *pToken, char cCarattereIniziale, char cCarattereFinale, int bPrintACapo);
int matchTrailer(Params *pParams, TokenTypeEnum ExpectedToken, char *pszFunctionName);

int trailerbody(Params *pParams);
int traileritems(Params *pParams);
int trailerobj(Params *pParams);
int trailerarrayobjs(Params *pParams);
int trailerdictobjs(Params *pParams);

int ReadTrailerBody(Params *pParams, unsigned char *szInput, int index);
int ReadEncryptFromXRefStreamDict(Params *pParams);
int ReadSubSectionBody(Params *pParams, unsigned char *szInput, int fromNum, int numObjs, int *index);
int ReadLastTrailer(Params *pParams, unsigned char *szInput);
int GetLenNextInput(Params *pParams, int startxref, int *len);

int ManageTypeZeroHexString(Params *pParams, int lenCurrLexeme);

// -------------------------------------------------------------------------------------------------------------

int ReadHeader(Params *pParams);

int ReadTrailer(Params *pParams);

unsigned char GetHexChar(unsigned char c1, unsigned char c2);

int IsDelimiterChar(unsigned char c);

int ReadObjsTable(Params *pParams, unsigned char *szInput);

void SetStringToken(Params *pParams, int k);

void GetNextToken(Params *pParams);

void GetNextTokenLengthObj(Params *pParams);

void GetNextTokenFromToUnicodeStream(Params *pParams);

void GetNextTokenFromToUnicodeStreamFast(Params *pParams);

#endif // MYSCANNER_INCLUDED
