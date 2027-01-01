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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#include "vlc_Locale.h"
#include "vlc_PdfExtras.h"
#include "vlc_Crypt.h"
#include "vlc_Decode.h"
#include "vlc_Parser.h"
#include "vlcpdf_Utils.h"

typedef struct tagExtrasExecCtx
{
	int mode; // 1 = outline, 2 = annotations, 3 = attachments
	int32_t includeData;
	vlcpdf_OutlineCallback cbOutline;
	vlcpdf_AnnotationCallback cbAnnot;
	vlcpdf_AttachmentCallback cbAttach;
	void *userData;
	int bFailed;			// set when some requested data could not be read
	unsigned char *visited; // one flag per object, to stop on cyclic references
	int catalogObj;
} ExtrasExecCtx;

#define VLC_EXTRAS_MAX_DEPTH 128

// Returns 1 the first time an object is visited.
static int vlc_Visit(const Params *pParams, ExtrasExecCtx *ex, int objNum)
{
	if (objNum <= 0 || (uint32_t)objNum >= pParams->nObjsTableSizeFromPrescanFile || ex->visited[objNum])
		return 0;
	ex->visited[objNum] = 1;
	return 1;
}

static const char *vlc_SkipWs(const char *p, const char *end)
{
	while (p < end)
	{
		if (isspace((unsigned char)*p))
		{
			p++;
		}
		else if ('%' == *p)
		{
			while (p < end && '\n' != *p && '\r' != *p)
				p++;
		}
		else
		{
			break;
		}
	}
	return p;
}

typedef struct tagExtrasBuffer
{
	char *data;
	size_t len;
	size_t cap;
	int bError;
} ExtrasBuffer;

static void vlc_BufferPut(ExtrasBuffer *b, const char *p, size_t n)
{
	if (b->bError)
		return;
	if (b->len + n + 1 > b->cap)
	{
		size_t nc = (b->cap > 0) ? b->cap : 4096;
		char *nd;
		while (b->len + n + 1 > nc)
			nc *= 2;
		nd = (char *)realloc(b->data, nc);
		if (NULL == nd)
		{
			b->bError = 1;
			return;
		}
		b->data = nd;
		b->cap = nc;
	}
	memcpy(b->data + b->len, p, n);
	b->len += n;
	b->data[b->len] = '\0';
}

// Reads the text of an object stored in the file, up to "endobj" or "stream".
// Those keywords are ignored inside strings and comments.
static int vlc_ReadFileObjText(Params *pParams, long offset, ExtrasBuffer *out)
{
	int ch, depth = 0, bEscape = 0, bComment = 0;
	long savedPos = ftell(pParams->fp);

	if (0 != fseek(pParams->fp, offset, SEEK_SET))
		return 0;

	while ((ch = fgetc(pParams->fp)) != EOF)
	{
		char c = (char)ch;
		vlc_BufferPut(out, &c, 1);
		if (out->bError)
			break;
		if (depth > 0)
		{
			if (bEscape)
				bEscape = 0;
			else if ('\\' == ch)
				bEscape = 1;
			else if ('(' == ch)
				depth++;
			else if (')' == ch)
				depth--;
		}
		else if (bComment)
		{
			if ('\n' == ch || '\r' == ch)
				bComment = 0;
		}
		else if ('(' == ch)
			depth = 1;
		else if ('%' == ch)
			bComment = 1;
		else if (out->len >= 6 && 0 == memcmp(out->data + out->len - 6, "endobj", 6))
			break;
		else if (out->len >= 6 && 0 == memcmp(out->data + out->len - 6, "stream", 6) &&
				 (6 == out->len || isspace((unsigned char)out->data[out->len - 7]) || '>' == out->data[out->len - 7]))
			break;
	}
	if (savedPos >= 0)
		(void)fseek(pParams->fp, savedPos, SEEK_SET);
	return !out->bError && out->len > 0;
}

static int vlc_HexValue(int c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}

// Parses a literal (...) or hexadecimal <...> string into raw bytes (NUL terminated).
static unsigned char *vlc_ParsePdfString(const char *p, const char *end, size_t *pLen, const char **ppNext)
{
	unsigned char *raw;
	size_t n = 0;

	*pLen = 0;
	p = vlc_SkipWs(p, end);
	if (NULL != ppNext)
		*ppNext = p;
	if (p >= end || !('(' == *p || ('<' == *p && p + 1 < end && '<' != p[1])))
		return NULL;

	// The decoded string is never longer than its source.
	raw = (unsigned char *)malloc((size_t)(end - p) + 1);
	if (NULL == raw)
		return NULL;

	if ('(' == *p)
	{
		int depth = 1;
		p++;
		while (p < end)
		{
			unsigned char c = (unsigned char)*p++;
			if ('(' == c)
				depth++;
			else if (')' == c)
			{
				if (0 == --depth)
					break;
			}
			else if ('\\' == c && p < end)
			{
				unsigned char e = (unsigned char)*p++;
				if ('n' == e)
					c = '\n';
				else if ('r' == e)
					c = '\r';
				else if ('t' == e)
					c = '\t';
				else if ('b' == e)
					c = '\b';
				else if ('f' == e)
					c = '\f';
				else if ('\n' == e)
					continue;
				else if ('\r' == e)
				{
					if (p < end && '\n' == *p)
						p++;
					continue;
				}
				else if (e >= '0' && e <= '7')
				{
					unsigned int oct = (unsigned int)(e - '0');
					int k = 0;
					while (k < 2 && p < end && *p >= '0' && *p <= '7')
					{
						oct = (oct << 3) | (unsigned int)(*p++ - '0');
						k++;
					}
					c = (unsigned char)(oct & 0xFFu);
				}
				else
					c = e;
			}
			raw[n++] = c;
		}
	}
	else
	{
		int hi = -1;
		p++;
		while (p < end && '>' != *p)
		{
			int v = vlc_HexValue((unsigned char)*p++);
			if (v < 0)
				continue;
			if (hi < 0)
				hi = v;
			else
			{
				raw[n++] = (unsigned char)((hi << 4) | v);
				hi = -1;
			}
		}
		if (hi >= 0)
			raw[n++] = (unsigned char)(hi << 4);
		if (p < end)
			p++;
	}

	raw[n] = '\0';
	*pLen = n;
	if (NULL != ppNext)
		*ppNext = p;
	return raw;
}

// Rewrites the text of an encrypted object, replacing every string with its decrypted form in hexadecimal.
static int vlc_DecryptObjStrings(Params *pParams, int objNum, const char *src, size_t len, ExtrasBuffer *out)
{
	static const char hex[] = "0123456789ABCDEF";
	const char *p = src, *end = src + len;
	PdfCryptoParams *cp = pParams->pCryptoParams;

	while (p < end && !out->bError)
	{
		if ('<' == *p && p + 1 < end && '<' == p[1])
		{
			vlc_BufferPut(out, p, 2);
			p += 2;
		}
		else if ('(' == *p || '<' == *p)
		{
			size_t n = 0, i;
			const char *next = p + 1;
			unsigned char *raw = vlc_ParsePdfString(p, end, &n, &next);
			const unsigned char *plain;
			size_t plainLen = 0;
			int bOk = 0;

			if (NULL == raw)
				return 0;
			plain = raw;
			if (n > 0)
			{
				cp->method = PDF_CRYPT_AUTO;
				cp->target = PDF_CRYPT_TARGET_STRING;
				cp->objectNumber = (uint32_t)objNum;
				cp->generationNumber = pParams->myObjsTable[objNum]->Obj.Generation;
				cp->pInput = raw;
				cp->lenInput = n;
				bOk = Decrypt(pParams);
				cp->pInput = NULL;
				cp->lenInput = 0;
				if (bOk)
				{
					plain = cp->pszStream;
					plainLen = (size_t)cp->lenStreamValue;
				}
			}
			vlc_BufferPut(out, "<", 1);
			for (i = 0; i < plainLen; i++)
			{
				char two[2];
				two[0] = hex[plain[i] >> 4];
				two[1] = hex[plain[i] & 0x0F];
				vlc_BufferPut(out, two, 2);
			}
			vlc_BufferPut(out, ">", 1);
			if (bOk)
				PdfCryptoParams_FreeOutput(cp);
			free(raw);
			p = next;
		}
		else
		{
			vlc_BufferPut(out, p, 1);
			p++;
		}
	}
	return !out->bError;
}

// Text of any indirect object, wherever it is stored (file or object stream), with readable strings.
static int vlc_ReadRawObjText(Params *pParams, int objNum, char **ppBuf, size_t *pLen)
{
	ExtrasBuffer raw = {NULL, 0, 0, 0};
	const PdfIndirectObject *obj;

	*ppBuf = NULL;
	*pLen = 0;
	if (NULL == pParams || NULL == pParams->fp || objNum < 1 || (uint32_t)objNum >= pParams->nObjsTableSizeFromPrescanFile)
		return 0;
	if (NULL == pParams->myObjsTable || NULL == pParams->myObjsTable[objNum])
		return 0;
	obj = &(pParams->myObjsTable[objNum]->Obj);

	if (NULL != obj->pszDecodedStream)
	{
		// Object stored in an object stream: already decrypted together with the stream.
		vlc_BufferPut(&raw, (const char *)obj->pszDecodedStream, (size_t)obj->StreamLength);
	}
	else
	{
		if (obj->Offset <= 0 || !vlc_ReadFileObjText(pParams, (long)obj->Offset, &raw))
		{
			free(raw.data);
			return 0;
		}
		if (pParams->isEncrypted && NULL != pParams->pCryptoParams && objNum != (int)pParams->myPdfTrailer.Encrypt.Number)
		{
			ExtrasBuffer plain = {NULL, 0, 0, 0};
			if (!vlc_DecryptObjStrings(pParams, objNum, raw.data, raw.len, &plain))
			{
				free(raw.data);
				free(plain.data);
				return 0;
			}
			free(raw.data);
			raw = plain;
		}
	}

	if (raw.bError || NULL == raw.data || 0 == raw.len)
	{
		free(raw.data);
		return 0;
	}
	*ppBuf = raw.data;
	*pLen = raw.len;
	return 1;
}

// Decodes a PDF text string (PDFDocEncoding, UTF-16BE or UTF-8) into UTF-8.
static char *vlc_DecodePdfStringToUtf8(const char *p, const char *end, const char **ppNext)
{
	size_t n = 0;
	unsigned char *raw = vlc_ParsePdfString(p, end, &n, ppNext);
	wchar_t *wide;
	char *utf8;

	if (NULL == raw)
		return NULL;
	wide = DecodePdfTextString(raw, n);
	free(raw);
	if (NULL == wide)
		return (char *)calloc(1, 1);
	utf8 = myWideToUtf8(wide, wcslen(wide), NULL);
	free(wide);
	return utf8;
}

static const char *vlc_FindDictKey(const char *p, const char *end, const char *key)
{
	size_t klen = strlen(key);
	int dictDepth = 0, arrDepth = 0, expectKey = 1;

	while (p < end)
	{
		p = vlc_SkipWs(p, end);
		if (p >= end)
			break;
		if ('(' == *p)
		{
			int d = 1;
			p++;
			while (p < end && d > 0)
			{
				if ('\\' == *p && p + 1 < end)
				{
					p += 2;
					continue;
				}
				if ('(' == *p)
					d++;
				else if (')' == *p)
					d--;
				p++;
			}
			if (1 == dictDepth && 0 == arrDepth)
				expectKey = 1;
		}
		else if ('<' == *p && p + 1 < end && '<' == p[1])
		{
			dictDepth++;
			p += 2;
			if (1 == dictDepth)
				expectKey = 1;
		}
		else if ('>' == *p && p + 1 < end && '>' == p[1])
		{
			dictDepth--;
			p += 2;
			if (dictDepth <= 0)
				break;
			if (1 == dictDepth && 0 == arrDepth)
				expectKey = 1;
		}
		else if ('[' == *p)
		{
			arrDepth++;
			p++;
		}
		else if (']' == *p)
		{
			if (arrDepth > 0)
				arrDepth--;
			p++;
			if (1 == dictDepth && 0 == arrDepth)
				expectKey = 1;
		}
		else if ('/' == *p)
		{
			const char *ks = p++;
			while (p < end && !isspace((unsigned char)*p) && NULL == strchr("()<>[]{}/%", *p))
				p++;
			if (1 == dictDepth && 0 == arrDepth)
			{
				if (expectKey)
				{
					if ((size_t)(p - ks) == klen && 0 == memcmp(ks, key, klen))
						return vlc_SkipWs(p, end);
					expectKey = 0;
				}
				else
				{
					expectKey = 1;
				}
			}
		}
		else
		{
			const char *vs = p;
			while (p < end && !isspace((unsigned char)*p) && NULL == strchr("()<>[]{}/%", *p))
				p++;
			if (p == vs)
				p++;
			if (1 == dictDepth && 0 == arrDepth && !expectKey)
			{
				if ('R' == *vs && (p - vs) == 1)
					expectKey = 1;
				else if (!isdigit((unsigned char)*vs) && '.' != *vs && '-' != *vs && '+' != *vs)
					expectKey = 1;
			}
		}
	}
	return NULL;
}

static int vlc_ParseIndirectRef(const char *p, const char *end, int *pObjNum)
{
	char *e1 = NULL, *e2 = NULL;
	long num, gen;
	p = vlc_SkipWs(p, end);
	if (p >= end || !isdigit((unsigned char)*p))
		return 0;
	num = strtol(p, &e1, 10);
	if (e1 == p || e1 >= end)
		return 0;
	e1 = (char *)vlc_SkipWs(e1, end);
	if (e1 >= end || !isdigit((unsigned char)*e1))
		return 0;
	gen = strtol(e1, &e2, 10);
	(void)gen;
	if (e2 == e1 || e2 >= end)
		return 0;
	e2 = (char *)vlc_SkipWs(e2, end);
	if (e2 < end && 'R' == *e2 && (e2 + 1 >= end || isspace((unsigned char)e2[1]) || strchr("()<>[]{}/%", e2[1])))
	{
		*pObjNum = (int)num;
		return 1;
	}
	return 0;
}

static void vlc_ExtractNameToken(const char *p, const char *end, char *out, size_t cap)
{
	size_t n = 0;
	p = vlc_SkipWs(p, end);
	if (p < end && '/' == *p)
		p++;
	while (p < end && n + 1 < cap && !isspace((unsigned char)*p) && NULL == strchr("()<>[]{}/%", *p))
		out[n++] = *p++;
	out[n] = '\0';
}

static int32_t vlc_PageNumFromObjNum(const Params *pParams, int pageObjNum)
{
	int i;
	if (pageObjNum <= 0 || NULL == pParams->pPagesArray)
		return 0;
	for (i = 1; i <= pParams->nCountPageFound; i++)
	{
		if (pParams->pPagesArray[i].numObjNumber == pageObjNum)
			return (int32_t)i;
	}
	return 0;
}

// Looks for a key in a name tree. Returns the text following the key, inside *ppBuf (to be freed).
static const char *vlc_FindInNameTree(Params *pParams, ExtrasExecCtx *ex, int nodeObj, const char *name,
									  char **ppBuf, const char **ppEnd, int depth)
{
	char *nb = NULL;
	size_t nl = 0;
	const char *nd, *end, *vNames, *vKids, *found = NULL;

	if (depth > 32 || !vlc_ReadRawObjText(pParams, nodeObj, &nb, &nl))
		return NULL;
	nd = strstr(nb, "<<");
	end = nb + nl;
	if (NULL != nd)
	{
		vNames = vlc_FindDictKey(nd, end, "/Names");
		if (NULL != vNames && '[' == *vNames)
		{
			const char *ap = vNames + 1;
			while (ap < end)
			{
				char *key = vlc_DecodePdfStringToUtf8(ap, end, &ap);
				int bSame;
				if (NULL == key)
					break;
				bSame = (0 == strcmp(key, name));
				free(key);
				ap = vlc_SkipWs(ap, end);
				if (bSame)
				{
					*ppBuf = nb;
					*ppEnd = end;
					return ap;
				}
				// Skip the value: a reference, an array or a dictionary.
				while (ap < end && '(' != *ap && ']' != *ap && !('<' == *ap && ap + 1 < end && '<' != ap[1]))
				{
					if ('[' == *ap)
					{
						while (ap < end && ']' != *ap)
							ap++;
					}
					else if ('<' == *ap)
						ap++;
					if (ap < end)
						ap++;
				}
			}
		}
		vKids = vlc_FindDictKey(nd, end, "/Kids");
		if (NULL != vKids && '[' == *vKids)
		{
			const char *kp = vKids + 1;
			while (NULL == found && kp < end && ']' != *kp)
			{
				int kid = 0;
				kp = vlc_SkipWs(kp, end);
				if (kp >= end || ']' == *kp)
					break;
				if (vlc_ParseIndirectRef(kp, end, &kid))
				{
					if (kid != nodeObj)
						found = vlc_FindInNameTree(pParams, ex, kid, name, ppBuf, ppEnd, depth + 1);
					while (kp < end && 'R' != *kp)
						kp++;
				}
				kp++;
			}
		}
	}
	free(nb);
	return found;
}

static int32_t vlc_ResolveDestPage(Params *pParams, ExtrasExecCtx *ex, const char *val, const char *end, int depth);

// Named destination: catalog /Names /Dests name tree, or the old style catalog /Dests dictionary.
static int32_t vlc_ResolveNamedDest(Params *pParams, ExtrasExecCtx *ex, const char *name, int depth)
{
	char *cat = NULL, *sub = NULL, *node = NULL;
	size_t cl = 0, sl = 0;
	const char *cd, *v, *end = NULL;
	int32_t page = 0;
	int ref = 0;

	if (!vlc_ReadRawObjText(pParams, ex->catalogObj, &cat, &cl))
		return 0;
	cd = strstr(cat, "<<");
	v = (NULL != cd) ? vlc_FindDictKey(cd, cat + cl, "/Names") : NULL;
	if (NULL != v)
	{
		const char *dict = v, *dictEnd = cat + cl, *vd;
		if (vlc_ParseIndirectRef(v, dictEnd, &ref) && vlc_ReadRawObjText(pParams, ref, &sub, &sl))
		{
			dict = strstr(sub, "<<");
			dictEnd = sub + sl;
		}
		vd = (NULL != dict) ? vlc_FindDictKey(dict, dictEnd, "/Dests") : NULL;
		if (NULL != vd && vlc_ParseIndirectRef(vd, dictEnd, &ref))
		{
			const char *val = vlc_FindInNameTree(pParams, ex, ref, name, &node, &end, 0);
			if (NULL != val)
				page = vlc_ResolveDestPage(pParams, ex, val, end, depth + 1);
		}
	}
	else if (NULL != cd && NULL != (v = vlc_FindDictKey(cd, cat + cl, "/Dests")))
	{
		const char *dict = v, *dictEnd = cat + cl;
		char key[512];
		if (vlc_ParseIndirectRef(v, dictEnd, &ref) && vlc_ReadRawObjText(pParams, ref, &sub, &sl))
		{
			dict = strstr(sub, "<<");
			dictEnd = sub + sl;
		}
		snprintf(key, sizeof(key), "/%s", name);
		v = (NULL != dict) ? vlc_FindDictKey(dict, dictEnd, key) : NULL;
		if (NULL != v)
			page = vlc_ResolveDestPage(pParams, ex, v, dictEnd, depth + 1);
	}
	free(node);
	free(sub);
	free(cat);
	return page;
}

static int32_t vlc_ResolveDestPage(Params *pParams, ExtrasExecCtx *ex, const char *val, const char *end, int depth)
{
	int refObj = 0;
	int32_t page = 0;

	val = vlc_SkipWs(val, end);
	if (val >= end || depth > 4)
		return 0;

	if (vlc_ParseIndirectRef(val, end, &refObj))
	{
		char *rb = NULL;
		size_t rl = 0;
		if (vlc_ReadRawObjText(pParams, refObj, &rb, &rl))
		{
			const char *br = strchr(rb, '[');
			if (NULL != br)
				page = vlc_ResolveDestPage(pParams, ex, br, rb + rl, depth + 1);
			free(rb);
		}
	}
	else if ('[' == *val)
	{
		const char *p = vlc_SkipWs(val + 1, end);
		if (vlc_ParseIndirectRef(p, end, &refObj))
			return vlc_PageNumFromObjNum(pParams, refObj);
		if (p < end && isdigit((unsigned char)*p))
		{
			long idx = strtol(p, NULL, 10);
			if (idx >= 0 && idx < pParams->nCountPageFound)
				page = (int32_t)(idx + 1);
		}
	}
	else if ('<' == *val && val + 1 < end && '<' == val[1])
	{
		const char *vd = vlc_FindDictKey(val, end, "/D");
		if (NULL != vd)
			page = vlc_ResolveDestPage(pParams, ex, vd, end, depth + 1);
	}
	else if ('/' == *val)
	{
		char name[512];
		vlc_ExtractNameToken(val, end, name, sizeof(name));
		page = vlc_ResolveNamedDest(pParams, ex, name, depth);
	}
	else
	{
		char *name = vlc_DecodePdfStringToUtf8(val, end, NULL);
		if (NULL != name)
		{
			page = vlc_ResolveNamedDest(pParams, ex, name, depth);
			free(name);
		}
	}
	return page;
}

static void vlc_WalkOutlineItem(Params *pParams, ExtrasExecCtx *ex, int objNum, int32_t level)
{
	while (!pParams->bCancelRequested && vlc_Visit(pParams, ex, objNum))
	{
		char *buf = NULL;
		size_t len = 0;
		int nextObj = 0, firstObj = 0;
		const char *dict, *end;

		if (!vlc_ReadRawObjText(pParams, objNum, &buf, &len))
			break;
		dict = strstr(buf, "<<");
		end = buf + len;
		if (NULL != dict)
		{
			const char *vTitle = vlc_FindDictKey(dict, end, "/Title");
			const char *vDest = vlc_FindDictKey(dict, end, "/Dest");
			const char *vAct = vlc_FindDictKey(dict, end, "/A");
			const char *vFirst = vlc_FindDictKey(dict, end, "/First");
			const char *vNext = vlc_FindDictKey(dict, end, "/Next");
			char *title = (NULL != vTitle) ? vlc_DecodePdfStringToUtf8(vTitle, end, NULL) : NULL;
			int32_t pageNum = 0;

			if (NULL != vDest)
				pageNum = vlc_ResolveDestPage(pParams, ex, vDest, end, 0);
			else if (NULL != vAct)
			{
				int actObj = 0;
				if (vlc_ParseIndirectRef(vAct, end, &actObj))
				{
					char *ab = NULL;
					size_t al = 0;
					if (vlc_ReadRawObjText(pParams, actObj, &ab, &al))
					{
						const char *ad = strstr(ab, "<<");
						const char *vd = (NULL != ad) ? vlc_FindDictKey(ad, ab + al, "/D") : NULL;
						if (NULL != vd)
							pageNum = vlc_ResolveDestPage(pParams, ex, vd, ab + al, 0);
						free(ab);
					}
				}
				else if (0 == strncmp(vAct, "<<", 2))
				{
					const char *vd = vlc_FindDictKey(vAct, end, "/D");
					if (NULL != vd)
						pageNum = vlc_ResolveDestPage(pParams, ex, vd, end, 0);
				}
			}

			if (NULL != title)
			{
				if (ex->cbOutline(ex->userData, pParams->szFileName, level, pageNum, title))
					pParams->bCancelRequested = 1;
				free(title);
			}
			if (NULL != vFirst)
				(void)vlc_ParseIndirectRef(vFirst, end, &firstObj);
			if (NULL != vNext)
				(void)vlc_ParseIndirectRef(vNext, end, &nextObj);
		}
		free(buf);
		if (firstObj > 0 && level < VLC_EXTRAS_MAX_DEPTH && !pParams->bCancelRequested)
			vlc_WalkOutlineItem(pParams, ex, firstObj, level + 1);
		objNum = nextObj;
	}
}

static void vlc_ParseRectArray(const char *p, const char *end, vlcpdf_Rect *r)
{
	double v[4] = {0.0, 0.0, 0.0, 0.0};
	int idx = 0;
	memset(r, 0, sizeof(*r));
	p = vlc_SkipWs(p, end);
	if (p >= end || '[' != *p)
		return;
	p++;
	while (p < end && ']' != *p && idx < 4)
	{
		char *ep = NULL;
		p = vlc_SkipWs(p, end);
		v[idx] = vlc_strtod(p, &ep);
		if (ep == p)
			break;
		p = ep;
		idx++;
	}
	if (4 == idx)
	{
		double x0 = (v[0] < v[2]) ? v[0] : v[2];
		double y0 = (v[1] < v[3]) ? v[1] : v[3];
		double x1 = (v[0] > v[2]) ? v[0] : v[2];
		double y1 = (v[1] > v[3]) ? v[1] : v[3];
		r->x = x0;
		r->y = y0;
		r->width = x1 - x0;
		r->height = y1 - y0;
	}
}

static void vlc_ProcessSingleAnnot(Params *pParams, int32_t pageNum, const char *dict, const char *end,
								   vlcpdf_AnnotationCallback cb, void *user_data)
{
	char szSub[64] = {0};
	const char *vSub = vlc_FindDictKey(dict, end, "/Subtype");
	const char *vT = vlc_FindDictKey(dict, end, "/T");
	const char *vCont = vlc_FindDictKey(dict, end, "/Contents");
	const char *vRect = vlc_FindDictKey(dict, end, "/Rect");
	const char *vAct = vlc_FindDictKey(dict, end, "/A");
	char *author = (NULL != vT) ? vlc_DecodePdfStringToUtf8(vT, end, NULL) : NULL;
	char *contents = (NULL != vCont) ? vlc_DecodePdfStringToUtf8(vCont, end, NULL) : NULL;
	char *uri = NULL;
	size_t uriLen = 0;
	vlcpdf_AnnotationInfo info;

	if (NULL != vSub)
		vlc_ExtractNameToken(vSub, end, szSub, sizeof(szSub));
	memset(&info, 0, sizeof(info));
	info.page_number = pageNum;
	info.subtype = szSub;
	info.author = (NULL != author) ? author : "";
	info.contents = (NULL != contents) ? contents : "";
	if (NULL != vRect)
		vlc_ParseRectArray(vRect, end, &info.rect);

	if (NULL != vAct)
	{
		int actObj = 0;
		if (vlc_ParseIndirectRef(vAct, end, &actObj))
		{
			char *ab = NULL;
			size_t al = 0;
			if (vlc_ReadRawObjText(pParams, actObj, &ab, &al))
			{
				const char *ad = strstr(ab, "<<");
				const char *vu = (NULL != ad) ? vlc_FindDictKey(ad, ab + al, "/URI") : NULL;
				if (NULL != vu)
					uri = (char *)vlc_ParsePdfString(vu, ab + al, &uriLen, NULL);
				free(ab);
			}
		}
		else if (0 == strncmp(vAct, "<<", 2))
		{
			const char *vu = vlc_FindDictKey(vAct, end, "/URI");
			if (NULL != vu)
				uri = (char *)vlc_ParsePdfString(vu, end, &uriLen, NULL);
		}
	}
	info.uri = (NULL != uri) ? uri : "";

	if (cb(user_data, pParams->szFileName, &info))
		pParams->bCancelRequested = 1;

	free(author);
	free(contents);
	free(uri);
}

static void vlc_RunAnnotationsWalk(Params *pParams, vlcpdf_AnnotationCallback cb, void *user_data)
{
	int pg;
	int first = (pParams->fromPage > 0) ? pParams->fromPage : 1;
	int last = (pParams->toPage > 0 && pParams->toPage <= pParams->nCountPageFound) ? pParams->toPage : pParams->nCountPageFound;

	for (pg = first; pg <= last && !pParams->bCancelRequested; pg++)
	{
		char *pb = NULL;
		size_t pl = 0;
		int pageObj = pParams->pPagesArray[pg].numObjNumber;
		if (!vlc_ReadRawObjText(pParams, pageObj, &pb, &pl))
			continue;
		{
			const char *pd = strstr(pb, "<<");
			const char *vAnn = (NULL != pd) ? vlc_FindDictKey(pd, pb + pl, "/Annots") : NULL;
			if (NULL != vAnn)
			{
				char *abuf = NULL;
				size_t alen = 0;
				const char *ap = vAnn, *aend = pb + pl;
				int annArrObj = 0;
				if (vlc_ParseIndirectRef(vAnn, pb + pl, &annArrObj) && vlc_ReadRawObjText(pParams, annArrObj, &abuf, &alen))
				{
					ap = strchr(abuf, '[');
					aend = abuf + alen;
				}
				if (NULL != ap && '[' == *ap)
				{
					ap++;
					while (ap < aend && ']' != *ap && !pParams->bCancelRequested)
					{
						int aObj = 0;
						ap = vlc_SkipWs(ap, aend);
						if (ap >= aend || ']' == *ap)
							break;
						if (vlc_ParseIndirectRef(ap, aend, &aObj))
						{
							char *ob = NULL;
							size_t ol = 0;
							if (vlc_ReadRawObjText(pParams, aObj, &ob, &ol))
							{
								const char *od = strstr(ob, "<<");
								if (NULL != od)
									vlc_ProcessSingleAnnot(pParams, (int32_t)pg, od, ob + ol, cb, user_data);
								free(ob);
							}
							while (ap < aend && 'R' != *ap)
								ap++;
							if (ap < aend)
								ap++;
						}
						else
							ap++;
					}
				}
				free(abuf);
			}
		}
		free(pb);
	}
}

static void vlc_EmitFileSpecAttachment(Params *pParams, ExtrasExecCtx *ex, int fspecObj)
{
	char *fb = NULL;
	size_t fl = 0;
	const char *fd, *end, *vName, *vEf;
	char *fname = NULL;
	int stmObj = 0;

	if (!vlc_ReadRawObjText(pParams, fspecObj, &fb, &fl))
		return;
	fd = strstr(fb, "<<");
	end = fb + fl;
	if (NULL != fd)
	{
		vName = vlc_FindDictKey(fd, end, "/UF");
		if (NULL == vName)
			vName = vlc_FindDictKey(fd, end, "/F");
		if (NULL != vName)
			fname = vlc_DecodePdfStringToUtf8(vName, end, NULL);
		vEf = vlc_FindDictKey(fd, end, "/EF");
		if (NULL != vEf)
		{
			int efObj = 0;
			if (vlc_ParseIndirectRef(vEf, end, &efObj))
			{
				char *eb = NULL;
				size_t el = 0;
				if (vlc_ReadRawObjText(pParams, efObj, &eb, &el))
				{
					const char *ed = strstr(eb, "<<");
					const char *vf = (NULL != ed) ? vlc_FindDictKey(ed, eb + el, "/F") : NULL;
					if (NULL != vf)
						(void)vlc_ParseIndirectRef(vf, eb + el, &stmObj);
					free(eb);
				}
			}
			else if (0 == strncmp(vEf, "<<", 2))
			{
				const char *vf = vlc_FindDictKey(vEf, end, "/F");
				if (NULL != vf)
					(void)vlc_ParseIndirectRef(vf, end, &stmObj);
			}
		}
	}
	free(fb);

	if (NULL != fname && stmObj > 0)
	{
		vlcpdf_AttachmentInfo info;
		unsigned char *decData = NULL;
		size_t decLen = 0;
		memset(&info, 0, sizeof(info));
		info.filename = fname;
		info.mime_type = "";
		if (ex->includeData)
		{
			decData = vlc_LoadStreamData(pParams, stmObj, 1, &decLen);
			if (NULL == decData)
			{
				// Never hand out data that could not be decoded.
				myReportError(pParams, "ERROR: cannot decode the embedded file '%s'.\n", fname);
				ex->bFailed = 1;
				free(fname);
				return;
			}
			info.size = decLen;
		}
		if (ex->cbAttach(ex->userData, pParams->szFileName, &info, decData, decLen))
			pParams->bCancelRequested = 1;
		free(decData);
	}
	free(fname);
}

static void vlc_WalkEmbeddedFilesNode(Params *pParams, ExtrasExecCtx *ex, int nodeObj, int depth)
{
	char *nb = NULL;
	size_t nl = 0;
	const char *nd, *end, *vNames, *vKids;
	if (depth > 32 || pParams->bCancelRequested || !vlc_Visit(pParams, ex, nodeObj))
		return;
	if (!vlc_ReadRawObjText(pParams, nodeObj, &nb, &nl))
		return;
	nd = strstr(nb, "<<");
	end = nb + nl;
	if (NULL != nd)
	{
		vNames = vlc_FindDictKey(nd, end, "/Names");
		if (NULL != vNames && '[' == *vNames)
		{
			const char *ap = vNames + 1;
			while (ap < end && ']' != *ap && !pParams->bCancelRequested)
			{
				int fspecObj = 0;
				char *keyStr = vlc_DecodePdfStringToUtf8(ap, end, &ap);
				if (NULL == keyStr)
					break;
				free(keyStr);
				ap = vlc_SkipWs(ap, end);
				if (vlc_ParseIndirectRef(ap, end, &fspecObj))
				{
					vlc_EmitFileSpecAttachment(pParams, ex, fspecObj);
					while (ap < end && 'R' != *ap)
						ap++;
					if (ap < end)
						ap++;
				}
			}
		}
		vKids = vlc_FindDictKey(nd, end, "/Kids");
		if (NULL != vKids && '[' == *vKids)
		{
			const char *kp = vKids + 1;
			while (kp < end && ']' != *kp && !pParams->bCancelRequested)
			{
				int kidObj = 0;
				kp = vlc_SkipWs(kp, end);
				if (kp >= end || ']' == *kp)
					break;
				if (vlc_ParseIndirectRef(kp, end, &kidObj))
				{
					vlc_WalkEmbeddedFilesNode(pParams, ex, kidObj, depth + 1);
					while (kp < end && 'R' != *kp)
						kp++;
					if (kp < end)
						kp++;
				}
				else
					kp++;
			}
		}
	}
	free(nb);
}

void vlc_RunPdfExtrasCallback(Params *pParams, void *pUser)
{
	ExtrasExecCtx *ex = (ExtrasExecCtx *)pUser;
	char *cbuf = NULL;
	size_t clen = 0;
	const char *cd, *cend;
	int rootObj = pParams->myPdfTrailer.Root.Number;

	ex->catalogObj = rootObj;
	ex->visited = (unsigned char *)calloc((size_t)pParams->nObjsTableSizeFromPrescanFile + 1, 1);
	if (NULL == ex->visited || rootObj <= 0 || !vlc_ReadRawObjText(pParams, rootObj, &cbuf, &clen))
	{
		ex->bFailed = 1;
		free(ex->visited);
		ex->visited = NULL;
		return;
	}
	cd = strstr(cbuf, "<<");
	cend = cbuf + clen;
	if (NULL != cd)
	{
		if (1 == ex->mode)
		{
			const char *vOut = vlc_FindDictKey(cd, cend, "/Outlines");
			int outObj = 0;
			if (NULL != vOut && vlc_ParseIndirectRef(vOut, cend, &outObj))
			{
				char *ob = NULL;
				size_t ol = 0;
				if (vlc_ReadRawObjText(pParams, outObj, &ob, &ol))
				{
					const char *od = strstr(ob, "<<");
					const char *vf = (NULL != od) ? vlc_FindDictKey(od, ob + ol, "/First") : NULL;
					int firstObj = 0;
					if (NULL != vf && vlc_ParseIndirectRef(vf, ob + ol, &firstObj))
						vlc_WalkOutlineItem(pParams, ex, firstObj, 0);
					free(ob);
				}
			}
		}
		else if (2 == ex->mode)
		{
			vlc_RunAnnotationsWalk(pParams, ex->cbAnnot, ex->userData);
		}
		else if (3 == ex->mode)
		{
			const char *vNames = vlc_FindDictKey(cd, cend, "/Names");
			int namesObj = 0, efRoot = 0;
			if (NULL != vNames && vlc_ParseIndirectRef(vNames, cend, &namesObj))
			{
				char *nb = NULL;
				size_t nl = 0;
				if (vlc_ReadRawObjText(pParams, namesObj, &nb, &nl))
				{
					const char *nd = strstr(nb, "<<");
					const char *vEf = (NULL != nd) ? vlc_FindDictKey(nd, nb + nl, "/EmbeddedFiles") : NULL;
					if (NULL != vEf && vlc_ParseIndirectRef(vEf, nb + nl, &efRoot))
						vlc_WalkEmbeddedFilesNode(pParams, ex, efRoot, 0);
					free(nb);
				}
			}
			else if (NULL != vNames && 0 == strncmp(vNames, "<<", 2))
			{
				const char *vEf = vlc_FindDictKey(vNames, cend, "/EmbeddedFiles");
				if (NULL != vEf && vlc_ParseIndirectRef(vEf, cend, &efRoot))
					vlc_WalkEmbeddedFilesNode(pParams, ex, efRoot, 0);
			}
		}
	}
	free(cbuf);
	free(ex->visited);
	ex->visited = NULL;
}

int vlc_GetOutlineImpl(Params *pParams, const char *pszFileName, vlcpdf_OutlineCallback cb, void *user_data)
{
	ExtrasExecCtx ex;
	memset(&ex, 0, sizeof(ex));
	ex.mode = 1;
	ex.cbOutline = cb;
	ex.userData = user_data;
	return vlc_RunWithOpenedPdfDoc(pParams, pszFileName, vlc_RunPdfExtrasCallback, &ex) && !ex.bFailed;
}

int vlc_ExtractAnnotationsImpl(Params *pParams, const char *pszFileName, vlcpdf_AnnotationCallback cb, void *user_data)
{
	ExtrasExecCtx ex;
	memset(&ex, 0, sizeof(ex));
	ex.mode = 2;
	ex.cbAnnot = cb;
	ex.userData = user_data;
	return vlc_RunWithOpenedPdfDoc(pParams, pszFileName, vlc_RunPdfExtrasCallback, &ex) && !ex.bFailed;
}

int vlc_ExtractAttachmentsImpl(Params *pParams, const char *pszFileName, int32_t include_data, vlcpdf_AttachmentCallback cb, void *user_data)
{
	ExtrasExecCtx ex;
	memset(&ex, 0, sizeof(ex));
	ex.mode = 3;
	ex.includeData = include_data;
	ex.cbAttach = cb;
	ex.userData = user_data;
	return vlc_RunWithOpenedPdfDoc(pParams, pszFileName, vlc_RunPdfExtrasCallback, &ex) && !ex.bFailed;
}
