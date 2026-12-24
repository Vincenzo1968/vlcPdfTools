// Copyright (C) 2026 Vincenzo Lo Cicero
// Author: Vincenzo Lo Cicero (vincenzolocicero68@gmail.com)
// License: GPL-3.0-or-later

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#include "vlc_PdfExtras.h"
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
} ExtrasExecCtx;

static int vlc_ReadRawObjText(Params *pParams, int objNum, char **ppBuf, size_t *pLen)
{
	size_t cap = 4096, len = 0;
	char *buf;
	int ch;
	long savedPos;

	*ppBuf = NULL;
	*pLen = 0;
	if (NULL == pParams || NULL == pParams->fp || objNum < 1 || (uint32_t)objNum >= pParams->nObjsTableSizeFromPrescanFile)
		return 0;
	if (NULL == pParams->myObjsTable || NULL == pParams->myObjsTable[objNum])
		return 0;

	savedPos = ftell(pParams->fp);
	if (0 != fseek(pParams->fp, (long)pParams->myObjsTable[objNum]->Obj.Offset, SEEK_SET))
		return 0;

	buf = (char *)malloc(cap);
	if (NULL == buf)
	{
		if (savedPos >= 0)
			(void)fseek(pParams->fp, savedPos, SEEK_SET);
		return 0;
	}

	while ((ch = fgetc(pParams->fp)) != EOF)
	{
		if (len + 2 >= cap)
		{
			char *nb = (char *)realloc(buf, cap * 2);
			if (NULL == nb)
			{
				free(buf);
				if (savedPos >= 0)
					(void)fseek(pParams->fp, savedPos, SEEK_SET);
				return 0;
			}
			buf = nb;
			cap *= 2;
		}
		buf[len++] = (char)ch;
		if (len >= 6 && 0 == memcmp(buf + len - 6, "endobj", 6))
			break;
		if (len >= 6 && 0 == memcmp(buf + len - 6, "stream", 6) && (len == 6 || isspace((unsigned char)buf[len - 7])))
			break;
	}
	if (savedPos >= 0)
		(void)fseek(pParams->fp, savedPos, SEEK_SET);
	buf[len] = '\0';
	*ppBuf = buf;
	*pLen = len;
	return (len > 0) ? 1 : 0;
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

// Decodes a PDF string literal (...) or hex string <...> into UTF-8.
static char *vlc_DecodePdfStringToUtf8(const char *p, const char *end, const char **ppNext)
{
	unsigned char *raw = NULL;
	size_t rlen = 0, rcap = 256;
	p = vlc_SkipWs(p, end);
	if (p >= end)
	{
		if (NULL != ppNext)
			*ppNext = p;
		return NULL;
	}
	raw = (unsigned char *)malloc(rcap);
	if (NULL == raw)
		return NULL;

	if ('(' == *p)
	{
		int depth = 1;
		p++;
		while (p < end && depth > 0)
		{
			unsigned char c = (unsigned char)*p++;
			if ('(' == c)
				depth++;
			else if (')' == c)
			{
				depth--;
				if (0 == depth)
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
				{
					c = e;
				}
			}
			if (rlen + 2 >= rcap)
			{
				unsigned char *nr = (unsigned char *)realloc(raw, rcap * 2);
				if (NULL == nr)
				{
					free(raw);
					return NULL;
				}
				raw = nr;
				rcap *= 2;
			}
			raw[rlen++] = c;
		}
	}
	else if ('<' == *p && (p + 1 < end && '<' != p[1]))
	{
		int hi = -1;
		p++;
		while (p < end && '>' != *p)
		{
			unsigned char c = (unsigned char)*p++;
			int v = -1;
			if (c >= '0' && c <= '9')
				v = c - '0';
			else if (c >= 'a' && c <= 'f')
				v = c - 'a' + 10;
			else if (c >= 'A' && c <= 'F')
				v = c - 'A' + 10;
			else
				continue;
			if (hi < 0)
				hi = v;
			else
			{
				if (rlen + 2 >= rcap)
				{
					unsigned char *nr = (unsigned char *)realloc(raw, rcap * 2);
					if (NULL == nr)
					{
						free(raw);
						return NULL;
					}
					raw = nr;
					rcap *= 2;
				}
				raw[rlen++] = (unsigned char)((hi << 4) | v);
				hi = -1;
			}
		}
		if (hi >= 0)
			raw[rlen++] = (unsigned char)(hi << 4);
		if (p < end && '>' == *p)
			p++;
	}
	else
	{
		free(raw);
		if (NULL != ppNext)
			*ppNext = p;
		return NULL;
	}

	if (NULL != ppNext)
		*ppNext = p;
	raw[rlen] = '\0';

	if (rlen >= 2 && 0xFE == raw[0] && 0xFF == raw[1])
	{
		size_t wcap = (rlen / 2) + 2, wlen = 0, i;
		wchar_t *wb = (wchar_t *)calloc(wcap, sizeof(wchar_t));
		char *utf8;
		if (NULL == wb)
		{
			free(raw);
			return NULL;
		}
		for (i = 2; i + 1 < rlen; i += 2)
			wb[wlen++] = (wchar_t)(((unsigned int)raw[i] << 8) | (unsigned int)raw[i + 1]);
		free(raw);
		utf8 = myWideToUtf8(wb, wlen, NULL);
		free(wb);
		return utf8;
	}
	return (char *)raw;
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

static int g_extraPageObjs[16384];
static int g_extraPageCount = 0;

static void vlc_CollectPagesRec(Params *pParams, int objNum, int depth)
{
	char *buf = NULL;
	size_t len = 0;
	const char *d, *end, *vType, *vKids;
	if (depth > 32 || objNum <= 0 || g_extraPageCount >= 16384)
		return;
	if (!vlc_ReadRawObjText(pParams, objNum, &buf, &len))
		return;
	d = strstr(buf, "<<");
	end = buf + len;
	if (NULL != d)
	{
		vType = vlc_FindDictKey(d, end, "/Type");
		vKids = vlc_FindDictKey(d, end, "/Kids");
		if (NULL != vKids && '[' == *vKids)
		{
			const char *kp = vKids + 1;
			while (kp < end && ']' != *kp)
			{
				int kid = 0;
				kp = vlc_SkipWs(kp, end);
				if (kp >= end || ']' == *kp)
					break;
				if (vlc_ParseIndirectRef(kp, end, &kid))
				{
					vlc_CollectPagesRec(pParams, kid, depth + 1);
					while (kp < end && 'R' != *kp)
						kp++;
					if (kp < end)
						kp++;
				}
				else
					kp++;
			}
		}
		else if (NULL != vType && 0 == strncmp(vType, "/Page", 5) && (vType + 5 >= end || isspace((unsigned char)vType[5]) || '/' == vType[5] || '>' == vType[5]))
		{
			g_extraPageObjs[g_extraPageCount++] = objNum;
		}
	}
	free(buf);
}

static int32_t vlc_PageNumFromObjNum(const Params *pParams, int pageObjNum)
{
	int i;
	(void)pParams;
	if (pageObjNum <= 0)
		return 0;
	for (i = 0; i < g_extraPageCount; i++)
	{
		if (g_extraPageObjs[i] == pageObjNum)
			return (int32_t)(i + 1);
	}
	return 0;
}

static int32_t vlc_ResolveDestPage(Params *pParams, const char *val, const char *end)
{
	int refObj = 0;
	val = vlc_SkipWs(val, end);
	if (val >= end)
		return 0;
	if (vlc_ParseIndirectRef(val, end, &refObj))
	{
		char *rb = NULL;
		size_t rl = 0;
		int32_t pg = 0;
		if (vlc_ReadRawObjText(pParams, refObj, &rb, &rl))
		{
			const char *br = strchr(rb, '[');
			if (NULL != br)
				pg = vlc_ResolveDestPage(pParams, br, rb + rl);
			free(rb);
		}
		return pg;
	}
	if ('[' == *val)
	{
		const char *p = vlc_SkipWs(val + 1, end);
		if (vlc_ParseIndirectRef(p, end, &refObj))
			return vlc_PageNumFromObjNum(pParams, refObj);
		if (p < end && isdigit((unsigned char)*p))
		{
			long idx = strtol(p, NULL, 10);
			if (idx >= 0 && idx < pParams->nCountPagesFromPdf)
				return (int32_t)(idx + 1);
		}
	}
	return 0;
}

static void vlc_WalkOutlineItem(Params *pParams, int objNum, int32_t level, vlcpdf_OutlineCallback cb, void *user_data)
{
	int visited[1024];
	int nVis = 0;

	while (objNum > 0 && !pParams->bCancelRequested)
	{
		char *buf = NULL;
		size_t len = 0;
		int k, nextObj = 0, firstObj = 0;
		for (k = 0; k < nVis; k++)
			if (visited[k] == objNum)
				return;
		if (nVis < 1024)
			visited[nVis++] = objNum;

		if (!vlc_ReadRawObjText(pParams, objNum, &buf, &len))
			break;
		{
			const char *dict = strstr(buf, "<<");
			const char *end = buf + len;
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
					pageNum = vlc_ResolveDestPage(pParams, vDest, end);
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
								pageNum = vlc_ResolveDestPage(pParams, vd, ab + al);
							free(ab);
						}
					}
					else if (0 == strncmp(vAct, "<<", 2))
					{
						const char *vd = vlc_FindDictKey(vAct, end, "/D");
						if (NULL != vd)
							pageNum = vlc_ResolveDestPage(pParams, vd, end);
					}
				}

				if (NULL != title)
				{
					if (cb(user_data, pParams->szFileName, level, pageNum, title))
						pParams->bCancelRequested = 1;
					free(title);
				}
				if (NULL != vFirst)
					(void)vlc_ParseIndirectRef(vFirst, end, &firstObj);
				if (NULL != vNext)
					(void)vlc_ParseIndirectRef(vNext, end, &nextObj);
			}
		}
		free(buf);
		if (firstObj > 0 && !pParams->bCancelRequested)
			vlc_WalkOutlineItem(pParams, firstObj, level + 1, cb, user_data);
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
		v[idx] = strtod(p, &ep);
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
					uri = vlc_DecodePdfStringToUtf8(vu, ab + al, NULL);
				free(ab);
			}
		}
		else if (0 == strncmp(vAct, "<<", 2))
		{
			const char *vu = vlc_FindDictKey(vAct, end, "/URI");
			if (NULL != vu)
				uri = vlc_DecodePdfStringToUtf8(vu, end, NULL);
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
	int last = (pParams->toPage > 0 && pParams->toPage <= g_extraPageCount) ? pParams->toPage : g_extraPageCount;

	for (pg = first; pg <= last && !pParams->bCancelRequested; pg++)
	{
		char *pb = NULL;
		size_t pl = 0;
		int pageObj = g_extraPageObjs[pg - 1];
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

static void vlc_EmitFileSpecAttachment(Params *pParams, int fspecObj, int32_t includeData,
									   vlcpdf_AttachmentCallback cb, void *user_data)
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
		if (includeData && NULL != pParams->fp && stmObj > 0 && (uint32_t)stmObj < pParams->nObjsTableSizeFromPrescanFile && NULL != pParams->myObjsTable[stmObj])
		{
			char *sb = NULL;
			size_t sl = 0;
			if (vlc_ReadRawObjText(pParams, stmObj, &sb, &sl))
			{
				const char *sd = strstr(sb, "<<");
				const char *vLen = (NULL != sd) ? vlc_FindDictKey(sd, sb + sl, "/Length") : NULL;
				long rawLen = (NULL != vLen) ? strtol(vLen, NULL, 10) : 0;
				long stmStart = (long)pParams->myObjsTable[stmObj]->Obj.Offset + (long)sl;
				int ch;
				(void)fseek(pParams->fp, stmStart, SEEK_SET);
				ch = fgetc(pParams->fp);
				if ('\r' == ch)
				{
					stmStart++;
					if (fgetc(pParams->fp) == '\n')
						stmStart++;
				}
				else if ('\n' == ch)
				{
					stmStart++;
				}
				if (rawLen > 0)
				{
					decLen = (size_t)rawLen;
					decData = (unsigned char *)malloc(decLen + 1);
					if (NULL != decData && 0 == fseek(pParams->fp, stmStart, SEEK_SET) && decLen == fread(decData, 1, decLen, pParams->fp))
						decData[decLen] = '\0';
					else
					{
						free(decData);
						decData = NULL;
						decLen = 0;
					}
					if (NULL != decData)
						info.size = decLen;
				}
				free(sb);
			}
		}
		if (cb(user_data, pParams->szFileName, &info, decData, decLen))
			pParams->bCancelRequested = 1;
		free(decData);
	}
	free(fname);
}

static void vlc_WalkEmbeddedFilesNode(Params *pParams, int nodeObj, int32_t includeData,
									  vlcpdf_AttachmentCallback cb, void *user_data, int depth)
{
	char *nb = NULL;
	size_t nl = 0;
	const char *nd, *end, *vNames, *vKids;
	if (depth > 32 || nodeObj <= 0 || pParams->bCancelRequested)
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
					vlc_EmitFileSpecAttachment(pParams, fspecObj, includeData, cb, user_data);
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
					vlc_WalkEmbeddedFilesNode(pParams, kidObj, includeData, cb, user_data, depth + 1);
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

	if (rootObj <= 0 || !vlc_ReadRawObjText(pParams, rootObj, &cbuf, &clen))
		return;
	cd = strstr(cbuf, "<<");
	cend = cbuf + clen;
	if (NULL != cd)
	{
		const char *vPages = vlc_FindDictKey(cd, cend, "/Pages");
		int pagesRoot = 0;
		g_extraPageCount = 0;
		if (NULL != vPages && vlc_ParseIndirectRef(vPages, cend, &pagesRoot))
			vlc_CollectPagesRec(pParams, pagesRoot, 0);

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
						vlc_WalkOutlineItem(pParams, firstObj, 0, ex->cbOutline, ex->userData);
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
						vlc_WalkEmbeddedFilesNode(pParams, efRoot, ex->includeData, ex->cbAttach, ex->userData, 0);
					free(nb);
				}
			}
			else if (NULL != vNames && 0 == strncmp(vNames, "<<", 2))
			{
				const char *vEf = vlc_FindDictKey(vNames, cend, "/EmbeddedFiles");
				if (NULL != vEf && vlc_ParseIndirectRef(vEf, cend, &efRoot))
					vlc_WalkEmbeddedFilesNode(pParams, efRoot, ex->includeData, ex->cbAttach, ex->userData, 0);
			}
		}
	}
	free(cbuf);
}

int vlc_GetOutlineImpl(Params *pParams, const char *pszFileName, vlcpdf_OutlineCallback cb, void *user_data)
{
	ExtrasExecCtx ex;
	memset(&ex, 0, sizeof(ex));
	ex.mode = 1;
	ex.cbOutline = cb;
	ex.userData = user_data;
	return vlc_RunWithOpenedPdfDoc(pParams, pszFileName, vlc_RunPdfExtrasCallback, &ex);
}

int vlc_ExtractAnnotationsImpl(Params *pParams, const char *pszFileName, vlcpdf_AnnotationCallback cb, void *user_data)
{
	ExtrasExecCtx ex;
	memset(&ex, 0, sizeof(ex));
	ex.mode = 2;
	ex.cbAnnot = cb;
	ex.userData = user_data;
	return vlc_RunWithOpenedPdfDoc(pParams, pszFileName, vlc_RunPdfExtrasCallback, &ex);
}

int vlc_ExtractAttachmentsImpl(Params *pParams, const char *pszFileName, int32_t include_data, vlcpdf_AttachmentCallback cb, void *user_data)
{
	ExtrasExecCtx ex;
	memset(&ex, 0, sizeof(ex));
	ex.mode = 3;
	ex.includeData = include_data;
	ex.cbAttach = cb;
	ex.userData = user_data;
	return vlc_RunWithOpenedPdfDoc(pParams, pszFileName, vlc_RunPdfExtrasCallback, &ex);
}
