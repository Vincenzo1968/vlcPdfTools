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
#include <math.h>
#include <ctype.h>
#include "vlc_Flate.h"

#include "vlc_PdfImages.h"
#include "vlc_Parser.h"
#include "vlc_Decode.h"

/* ---------------------------------------------------------------------------
 * 1. Minimalist pure-C PNG & PNM (PPM/PGM/PBM) encoders (standalone)
 * -------------------------------------------------------------------------*/

static uint32_t vlc_png_crc32(const unsigned char *buf, size_t len)
{
	uint32_t crc = 0xFFFFFFFFu;
	for (size_t i = 0; i < len; i++)
	{
		crc ^= (uint32_t)buf[i];
		for (int k = 0; k < 8; k++)
		{
			if (crc & 1u)
				crc = (crc >> 1) ^ 0xEDB88320u;
			else
				crc >>= 1;
		}
	}
	return crc ^ 0xFFFFFFFFu;
}

static void vlc_write_be32(unsigned char *p, uint32_t val)
{
	p[0] = (unsigned char)((val >> 24) & 0xFFu);
	p[1] = (unsigned char)((val >> 16) & 0xFFu);
	p[2] = (unsigned char)((val >> 8) & 0xFFu);
	p[3] = (unsigned char)(val & 0xFFu);
}

static int vlc_append_png_chunk(unsigned char **outBuf, size_t *outLen, size_t *outCap,
								const char type[4], const unsigned char *data, uint32_t dataLen)
{
	size_t needed = *outLen + 12u + (size_t)dataLen;
	if (needed > *outCap)
	{
		size_t newCap = (*outCap == 0) ? 4096u : (*outCap * 2u);
		while (newCap < needed)
			newCap *= 2u;
		unsigned char *tmp = (unsigned char *)realloc(*outBuf, newCap);
		if (NULL == tmp)
			return 0;
		*outBuf = tmp;
		*outCap = newCap;
	}

	unsigned char *dst = *outBuf + *outLen;
	vlc_write_be32(dst, dataLen);
	memcpy(dst + 4, type, 4);
	if (dataLen > 0 && NULL != data)
		memcpy(dst + 8, data, dataLen);

	uint32_t crc = vlc_png_crc32(dst + 4, 4u + (size_t)dataLen);
	vlc_write_be32(dst + 8u + (size_t)dataLen, crc);

	*outLen += 12u + (size_t)dataLen;
	return 1;
}

/* Encodes raw scanlines into a valid PNG buffer.
 * colorType: 0 = Grayscale, 2 = RGB, 3 = Indexed (requires palette), 6 = RGBA
 * bitDepth: 1, 2, 4, 8, or 16
 */
static unsigned char *vlc_encode_png(const unsigned char *rawPixels,
									 int width, int height,
									 int bitDepth, int colorType,
									 const unsigned char *paletteRgb, int paletteEntries,
									 size_t *outPngLen)
{
	if (NULL == rawPixels || width <= 0 || height <= 0 || NULL == outPngLen)
		return NULL;

	int channels = 1;
	if (colorType == 2)
		channels = 3;
	else if (colorType == 4)
		channels = 2;
	else if (colorType == 6)
		channels = 4;

	size_t bitsPerRow = (size_t)width * (size_t)channels * (size_t)bitDepth;
	size_t rowBytes = (bitsPerRow + 7u) / 8u;
	size_t filteredSize = (size_t)height * (rowBytes + 1u);

	unsigned char *filtered = (unsigned char *)malloc(filteredSize);
	if (NULL == filtered)
		return NULL;

	for (int y = 0; y < height; y++)
	{
		unsigned char *dstRow = filtered + (size_t)y * (rowBytes + 1u);
		const unsigned char *srcRow = rawPixels + (size_t)y * rowBytes;
		dstRow[0] = 0; /* Filter type 0: None */
		memcpy(dstRow + 1, srcRow, rowBytes);
	}

	size_t compBound = my_flate_compressBound(filteredSize);
	unsigned char *compBuf = (unsigned char *)malloc(compBound);
	if (NULL == compBuf)
	{
		free(filtered);
		return NULL;
	}

	if (my_flate_compress2(compBuf, &compBound, filtered, filteredSize) != MY_FLATE_OK)
	{
		free(compBuf);
		free(filtered);
		return NULL;
	}
	free(filtered);

	unsigned char *pngBuf = NULL;
	size_t pngLen = 0;
	size_t pngCap = 0;

	static const unsigned char sig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
	pngCap = (size_t)compBound + 1024u;
	pngBuf = (unsigned char *)malloc(pngCap);
	if (NULL == pngBuf)
	{
		free(compBuf);
		return NULL;
	}
	memcpy(pngBuf, sig, 8);
	pngLen = 8;

	unsigned char ihdr[13];
	vlc_write_be32(ihdr + 0, (uint32_t)width);
	vlc_write_be32(ihdr + 4, (uint32_t)height);
	ihdr[8] = (unsigned char)bitDepth;
	ihdr[9] = (unsigned char)colorType;
	ihdr[10] = 0; /* compression */
	ihdr[11] = 0; /* filter */
	ihdr[12] = 0; /* interlace */

	if (!vlc_append_png_chunk(&pngBuf, &pngLen, &pngCap, "IHDR", ihdr, 13))
	{
		free(compBuf);
		free(pngBuf);
		return NULL;
	}

	if (colorType == 3 && NULL != paletteRgb && paletteEntries > 0)
	{
		if (paletteEntries > 256)
			paletteEntries = 256;
		if (!vlc_append_png_chunk(&pngBuf, &pngLen, &pngCap, "PLTE", paletteRgb, (uint32_t)(paletteEntries * 3)))
		{
			free(compBuf);
			free(pngBuf);
			return NULL;
		}
	}

	if (!vlc_append_png_chunk(&pngBuf, &pngLen, &pngCap, "IDAT", compBuf, (uint32_t)compBound))
	{
		free(compBuf);
		free(pngBuf);
		return NULL;
	}
	free(compBuf);

	if (!vlc_append_png_chunk(&pngBuf, &pngLen, &pngCap, "IEND", NULL, 0))
	{
		free(pngBuf);
		return NULL;
	}

	*outPngLen = pngLen;
	return pngBuf;
}

/* Encodes raw image into PPM (P6), PGM (P5), or PBM (P4). */
static unsigned char *vlc_encode_pnm(const unsigned char *rawPixels,
									 int width, int height,
									 int components, int bpc,
									 const char **outExt,
									 size_t *outLen)
{
	char header[128];
	int hdrLen = 0;
	size_t dataBytes = 0;

	if (components == 1 && bpc == 1)
	{
		*outExt = "pbm";
		hdrLen = snprintf(header, sizeof(header), "P4\n%d %d\n", width, height);
		dataBytes = (size_t)((width + 7) / 8) * (size_t)height;
	}
	else if (components == 1)
	{
		*outExt = "pgm";
		int maxVal = (bpc == 16) ? 65535 : 255;
		hdrLen = snprintf(header, sizeof(header), "P5\n%d %d\n%d\n", width, height, maxVal);
		dataBytes = (size_t)width * (size_t)height * (bpc == 16 ? 2u : 1u);
	}
	else
	{
		*outExt = "ppm";
		int maxVal = (bpc == 16) ? 65535 : 255;
		hdrLen = snprintf(header, sizeof(header), "P6\n%d %d\n%d\n", width, height, maxVal);
		dataBytes = (size_t)width * (size_t)height * 3u * (bpc == 16 ? 2u : 1u);
	}

	unsigned char *buf = (unsigned char *)malloc((size_t)hdrLen + dataBytes);
	if (NULL == buf)
		return NULL;

	memcpy(buf, header, (size_t)hdrLen);
	memcpy(buf + hdrLen, rawPixels, dataBytes);
	*outLen = (size_t)hdrLen + dataBytes;
	return buf;
}

/* ---------------------------------------------------------------------------
 * 2. Image dictionary parser, color/bit conversions & PPI calculation
 * -------------------------------------------------------------------------*/

typedef struct tagVlcImageMeta
{
	int width;
	int height;
	int bpc;
	int components;
	int isImageMask;
	int interpolated;
	int smaskObjNum;
	int maskObjNum;
	char colorSpace[32];	/* "gray", "rgb", "cmyk", "icc", "index", "lab", "sep", "devn" */
	char encoding[32];		/* "jpeg", "jpx", "jbig2", "ccitt", "image" */
	char primaryFilter[64]; /* e.g. "DCTDecode", "FlateDecode", "CCITTFaxDecode", "JPXDecode", "JBIG2Decode" */
	unsigned char *paletteRgb;
	int paletteEntries;
} VlcImageMeta;

static void vlc_free_image_meta(VlcImageMeta *m)
{
	if (NULL != m->paletteRgb)
	{
		free(m->paletteRgb);
		m->paletteRgb = NULL;
	}
}

/* Converts 8-bit CMYK buffer (4 bytes/pixel) to 8-bit RGB buffer (3 bytes/pixel).
 * Note: PDF DeviceCMYK uses subtractive values (0 = no ink/white, 255 = full ink/black). */
static unsigned char *vlc_cmyk8_to_rgb8(const unsigned char *cmyk, int width, int height)
{
	size_t nPixels = (size_t)width * (size_t)height;
	unsigned char *rgb = (unsigned char *)malloc(nPixels * 3u);
	if (NULL == rgb)
		return NULL;

	for (size_t i = 0; i < nPixels; i++)
	{
		int c = cmyk[i * 4u + 0u];
		int m = cmyk[i * 4u + 1u];
		int y = cmyk[i * 4u + 2u];
		int k = cmyk[i * 4u + 3u];

		int r = 255 - ((c * (255 - k)) / 255 + k);
		int g = 255 - ((m * (255 - k)) / 255 + k);
		int b = 255 - ((y * (255 - k)) / 255 + k);

		rgb[i * 3u + 0u] = (unsigned char)(r < 0 ? 0 : (r > 255 ? 255 : r));
		rgb[i * 3u + 1u] = (unsigned char)(g < 0 ? 0 : (g > 255 ? 255 : g));
		rgb[i * 3u + 2u] = (unsigned char)(b < 0 ? 0 : (b > 255 ? 255 : b));
	}
	return rgb;
}

/* Expands 1/2/4-bit indexed pixels into 8-bit RGB using paletteRgb (for PNM output). */
static unsigned char *vlc_indexed_to_rgb8(const unsigned char *src, int width, int height,
										  int bpc, const unsigned char *paletteRgb, int paletteEntries)
{
	size_t nPixels = (size_t)width * (size_t)height;
	unsigned char *rgb = (unsigned char *)calloc(nPixels, 3u);
	if (NULL == rgb || NULL == paletteRgb || paletteEntries <= 0)
		return rgb;

	size_t rowBytes = ((size_t)width * (size_t)bpc + 7u) / 8u;
	int mask = (1 << bpc) - 1;

	for (int y = 0; y < height; y++)
	{
		const unsigned char *row = src + (size_t)y * rowBytes;
		for (int x = 0; x < width; x++)
		{
			int idx = 0;
			if (bpc == 8)
			{
				idx = row[x];
			}
			else
			{
				int bitOffset = x * bpc;
				int byteIdx = bitOffset >> 3;
				int shift = 8 - bpc - (bitOffset & 7);
				idx = (row[byteIdx] >> shift) & mask;
			}
			if (idx >= paletteEntries)
				idx = paletteEntries - 1;
			size_t dstOff = ((size_t)y * (size_t)width + (size_t)x) * 3u;
			rgb[dstOff + 0u] = paletteRgb[idx * 3 + 0];
			rgb[dstOff + 1u] = paletteRgb[idx * 3 + 1];
			rgb[dstOff + 2u] = paletteRgb[idx * 3 + 2];
		}
	}
	return rgb;
}

/* Computes effective X-PPI and Y-PPI on the page from the current CTM.
 * In PDF, an image XObject is mapped to the unit square [0,1]x[0,1] in user space (72 dpi). */
static void vlc_compute_image_ppi(const Params *pParams, int width, int height, double *outXPpi, double *outYPpi)
{
	double xPpi = 72.0;
	double yPpi = 72.0;

	if (NULL != pParams && pParams->nCTM_StackTop >= 0 && pParams->nCTM_StackTop < 1024)
	{
		const TransMatrix *ctm = &(pParams->dCTM_Stack[pParams->nCTM_StackTop]);
		double drawnW = hypot(ctm->a, ctm->b);
		double drawnH = hypot(ctm->c, ctm->d);

		if (drawnW > 1e-6 && width > 0)
			xPpi = ((double)width * 72.0) / drawnW;
		if (drawnH > 1e-6 && height > 0)
			yPpi = ((double)height * 72.0) / drawnH;
	}

	*outXPpi = xPpi;
	*outYPpi = yPpi;
}

/* Helper to read an indirect integer object (e.g., /N 3 in ICCBased profile stream). */
static int vlc_read_indirect_int(Params *pParams, int objNum, int defaultVal)
{
	if (objNum < 1 || (uint32_t)objNum >= pParams->nObjsTableSizeFromPrescanFile ||
		NULL == pParams->myObjsTable[objNum] || pParams->myObjsTable[objNum]->Obj.Offset <= 0)
		return defaultVal;

	long savedPos = ftell(pParams->fp);
	int savedBlockLen = pParams->blockLen;
	int savedBlockCurPos = pParams->blockCurPos;
	const unsigned char *savedSrc = pParams->pMyBlockSrc;

	int val = defaultVal;
	if (fseek(pParams->fp, (long)pParams->myObjsTable[objNum]->Obj.Offset - 1L, SEEK_SET) == 0)
	{
		unsigned char tmp[256];
		size_t nRead = fread(tmp, 1, sizeof(tmp) - 1, pParams->fp);
		tmp[nRead] = '\0';
		/* Skip "N G obj" */
		char *p = strstr((char *)tmp, "obj");
		if (NULL != p)
		{
			p += 3;
			while (*p && isspace((unsigned char)*p))
				p++;
			if (isdigit((unsigned char)*p) || *p == '-' || *p == '+')
				val = atoi(p);
		}
	}

	if (savedPos >= 0)
		fseek(pParams->fp, savedPos, SEEK_SET);
	pParams->blockLen = savedBlockLen;
	pParams->blockCurPos = savedBlockCurPos;
	pParams->pMyBlockSrc = savedSrc;
	return val;
}

/* Parses /N (components) from an ICCBased profile stream object. */
static int vlc_read_icc_components(Params *pParams, int iccObjNum)
{
	if (iccObjNum < 1 || (uint32_t)iccObjNum >= pParams->nObjsTableSizeFromPrescanFile ||
		NULL == pParams->myObjsTable[iccObjNum] || pParams->myObjsTable[iccObjNum]->Obj.Offset <= 0)
		return 3;

	long savedPos = ftell(pParams->fp);
	int comps = 3;
	if (fseek(pParams->fp, (long)pParams->myObjsTable[iccObjNum]->Obj.Offset - 1L, SEEK_SET) == 0)
	{
		unsigned char tmp[512];
		size_t nRead = fread(tmp, 1, sizeof(tmp) - 1, pParams->fp);
		tmp[nRead] = '\0';
		char *pN = strstr((char *)tmp, "/N");
		if (NULL != pN)
		{
			pN += 2;
			while (*pN && isspace((unsigned char)*pN))
				pN++;
			if (isdigit((unsigned char)*pN))
			{
				int n = atoi(pN);
				if (n == 1 || n == 3 || n == 4)
					comps = n;
			}
		}
	}
	if (savedPos >= 0)
		fseek(pParams->fp, savedPos, SEEK_SET);
	return comps;
}

/* ---------------------------------------------------------------------------
 * 3A. Object header & dictionary helpers
 * -------------------------------------------------------------------------*/
static int vlc_read_object_header_text(Params *pParams, int objNum, char *buf, size_t bufCap, long *outStreamFileOffset)
{
	if (objNum < 1 || (uint32_t)objNum >= pParams->nObjsTableSizeFromPrescanFile ||
		NULL == pParams->myObjsTable[objNum] || pParams->myObjsTable[objNum]->Obj.Offset <= 0)
		return 0;

	if (fseek(pParams->fp, (long)pParams->myObjsTable[objNum]->Obj.Offset - 1L, SEEK_SET) != 0)
		return 0;

	size_t nRead = fread(buf, 1, bufCap - 1u, pParams->fp);
	buf[nRead] = '\0';

	if (NULL != outStreamFileOffset)
	{
		*outStreamFileOffset = -1L;
		char *pStm = strstr(buf, "stream");
		if (NULL != pStm)
		{
			pStm += 6;
			if (*pStm == '\r' && *(pStm + 1) == '\n')
				pStm += 2;
			else if (*pStm == '\n' || *pStm == '\r')
				pStm += 1;
			*outStreamFileOffset = ((long)pParams->myObjsTable[objNum]->Obj.Offset - 1L) + (long)(pStm - buf);
		}
	}
	return 1;
}

static const char *vlc_find_dict_key(const char *dict, const char *key)
{
	size_t klen = strlen(key);
	const char *p = dict;
	while ((p = strstr(p, key)) != NULL)
	{
		char next = p[klen];
		if (next == '\0' || isspace((unsigned char)next) || next == '/' || next == '[' || next == '<' || next == '(')
			return p + klen;
		p += klen;
	}
	return NULL;
}

static int vlc_parse_int_or_ref(Params *pParams, const char *p, int defaultVal)
{
	if (NULL == p)
		return defaultVal;
	while (*p && isspace((unsigned char)*p))
		p++;
	if (!isdigit((unsigned char)*p) && *p != '-' && *p != '+')
		return defaultVal;

	char *end1 = NULL;
	long v1 = strtol(p, &end1, 10);
	const char *q = end1;
	while (*q && isspace((unsigned char)*q))
		q++;
	if (isdigit((unsigned char)*q))
	{
		char *end2 = NULL;
		(void)strtol(q, &end2, 10);
		while (*end2 && isspace((unsigned char)*end2))
			end2++;
		if (*end2 == 'R')
			return vlc_read_indirect_int(pParams, (int)v1, defaultVal);
	}
	return (int)v1;
}

static int vlc_parse_ref_only(const char *p)
{
	if (NULL == p)
		return 0;
	while (*p && isspace((unsigned char)*p))
		p++;
	if (!isdigit((unsigned char)*p))
		return 0;
	char *end1 = NULL;
	long v1 = strtol(p, &end1, 10);
	const char *q = end1;
	while (*q && isspace((unsigned char)*q))
		q++;
	if (!isdigit((unsigned char)*q))
		return 0;
	char *end2 = NULL;
	(void)strtol(q, &end2, 10);
	while (*end2 && isspace((unsigned char)*end2))
		end2++;
	return (*end2 == 'R') ? (int)v1 : 0;
}

/* ---------------------------------------------------------------------------
 * 3B. Indexed palette loader
 * -------------------------------------------------------------------------*/
/* Returns 1 if the stream of object objNum is encrypted and we are able to decrypt it. */
static int vlc_stream_needs_decrypt(const Params *pParams, int objNum)
{
	const PdfCryptoParams *cp = pParams->pCryptoParams;

	if (!pParams->isEncrypted || NULL == cp || cp->R < 2 || objNum <= 0)
		return 0;
	if (objNum == (int)pParams->nXRefStreamObjNum || objNum == (int)pParams->myPdfTrailer.Encrypt.Number)
		return 0;
	return (cp->V < 4 && cp->streamMethod != PDF_CRYPT_NONE) ||
		   cp->streamMethod == PDF_CRYPT_RC4 || cp->streamMethod == PDF_CRYPT_AESV2 ||
		   cp->streamMethod == PDF_CRYPT_AESV3;
}

/* Decrypts a copy of the buffer (a stream or a string belonging to object objNum).
 * Returns a malloc'ed buffer (to be freed by the caller) or NULL on failure. */
static unsigned char *vlc_decrypt_copy(Params *pParams, int objNum, PdfCryptTarget target,
									   const unsigned char *in, size_t len, size_t *outLen)
{
	PdfCryptoParams *cp = pParams->pCryptoParams;
	uint32_t gen = ((uint32_t)objNum < pParams->nObjsTableSizeFromPrescanFile && NULL != pParams->myObjsTable[objNum])
					   ? pParams->myObjsTable[objNum]->Obj.Generation
					   : 0u;

	if (NULL == cp)
		return NULL;

	cp->method = (cp->V < 4) ? PDF_CRYPT_AUTO : ((target == PDF_CRYPT_TARGET_STRING) ? cp->strMethod : cp->streamMethod);
	cp->target = target;
	cp->objectNumber = (uint32_t)objNum;
	cp->generationNumber = gen;
	cp->pInput = in;
	cp->lenInput = len;
	int ok = Decrypt(pParams);
	cp->pInput = NULL;
	cp->lenInput = 0;
	if (!ok || NULL == cp->pszStream)
		return NULL;

	unsigned char *plain = (unsigned char *)malloc(cp->lenStreamValue > 0 ? cp->lenStreamValue : 1u);
	if (NULL == plain)
		return NULL;
	memcpy(plain, cp->pszStream, cp->lenStreamValue);
	*outLen = (size_t)cp->lenStreamValue;
	return plain;
}

/* Decrypts in place the palette string (idx bytes) stored in rawLookup (capacity rawNeeded + 16). */
static int vlc_decrypt_palette_string(Params *pParams, int objNum, unsigned char *rawLookup, size_t idx, size_t rawNeeded, size_t rawCap)
{
	size_t plainLen = 0;
	unsigned char *plain = vlc_decrypt_copy(pParams, objNum, PDF_CRYPT_TARGET_STRING, rawLookup, idx, &plainLen);

	if (NULL == plain)
		return 0;
	if (plainLen > rawNeeded)
		plainLen = rawNeeded;
	memset(rawLookup, 0, rawCap);
	memcpy(rawLookup, plain, plainLen);
	free(plain);
	return plainLen > 0;
}

static void vlc_load_indexed_palette(Params *pParams, const char *pArr, VlcImageMeta *meta, int objNum)
{
	const char *p = pArr + 1;
	while (*p && isspace((unsigned char)*p))
		p++;

	/* pArr points at '[': skip the /Indexed (or abbreviated /I) name so that p is at the base colour space */
	if (strncmp(p, "/Indexed", 8) == 0)
		p += 8;
	else if (p[0] == '/' && p[1] == 'I' && !isalpha((unsigned char)p[2]))
		p += 2;
	while (*p && isspace((unsigned char)*p))
		p++;

	int baseComps = 3;
	if (strncmp(p, "/DeviceGray", 11) == 0 || strncmp(p, "/G", 2) == 0)
		baseComps = 1;
	else if (strncmp(p, "/DeviceCMYK", 11) == 0 || strncmp(p, "/CMYK", 5) == 0)
		baseComps = 4;

	if (*p == '[')
	{
		const char *closeBr = strchr(p, ']');
		if (NULL != closeBr)
			p = closeBr + 1;
	}
	else
	{
		while (*p && !isspace((unsigned char)*p) && *p != ']')
			p++;
	}

	int hival = vlc_parse_int_or_ref(pParams, p, 255);
	if (hival < 0)
		hival = 0;
	if (hival > 255)
		hival = 255;
	int numEntries = hival + 1;

	while (*p && isspace((unsigned char)*p))
		p++;
	while (*p && isdigit((unsigned char)*p))
		p++;
	while (*p && isspace((unsigned char)*p))
		p++;

	size_t rawNeeded = (size_t)numEntries * (size_t)baseComps;
	/* Encrypted strings are longer than the palette (AES: 16 bytes IV + padding), so read a few more bytes. */
	size_t rawCap = rawNeeded + 48u;
	unsigned char *rawLookup = (unsigned char *)calloc(rawCap + 16u, 1u);
	if (NULL == rawLookup)
		return;

	int gotBytes = 0;
	if (*p == '<')
	{
		p++;
		size_t idx = 0;
		while (*p && *p != '>' && idx < rawCap)
		{
			while (*p && isspace((unsigned char)*p))
				p++;
			if (*p == '>' || !*p)
				break;
			char c1 = *p++;
			while (*p && isspace((unsigned char)*p))
				p++;
			char c2 = (*p && *p != '>') ? *p++ : '0';
			rawLookup[idx++] = GetHexChar((unsigned char)c1, (unsigned char)c2);
		}
		gotBytes = (idx > 0);
		if (gotBytes && vlc_stream_needs_decrypt(pParams, objNum))
			gotBytes = vlc_decrypt_palette_string(pParams, objNum, rawLookup, idx, rawNeeded, rawCap);
	}
	else if (*p == '(')
	{
		p++;
		size_t idx = 0;
		while (*p && *p != ')' && idx < rawCap)
		{
			if (*p == '\\' && *(p + 1))
			{
				p++;
				if (*p >= '0' && *p <= '7')
				{
					int oct = 0;
					for (int k = 0; k < 3 && *p >= '0' && *p <= '7'; k++, p++)
						oct = (oct << 3) + (*p - '0');
					rawLookup[idx++] = (unsigned char)oct;
					continue;
				}
			}
			rawLookup[idx++] = (unsigned char)(*p++);
		}
		gotBytes = (idx > 0);
		if (gotBytes && vlc_stream_needs_decrypt(pParams, objNum))
			gotBytes = vlc_decrypt_palette_string(pParams, objNum, rawLookup, idx, rawNeeded, rawCap);
	}
	else if (isdigit((unsigned char)*p))
	{
		int lookupObj = vlc_parse_ref_only(p);
		char hdr[2048];
		long stmOff = -1L;
		if (lookupObj > 0 && vlc_read_object_header_text(pParams, lookupObj, hdr, sizeof(hdr), &stmOff) && stmOff > 0)
		{
			int encLen = vlc_parse_int_or_ref(pParams, vlc_find_dict_key(hdr, "/Length"), 0);
			if (encLen > 0 && encLen < 1048576)
			{
				unsigned char *encBuf = (unsigned char *)malloc((size_t)encLen);
				if (NULL != encBuf && fseek(pParams->fp, stmOff, SEEK_SET) == 0)
				{
					size_t nr = fread(encBuf, 1, (size_t)encLen, pParams->fp);
					if (nr > 0 && vlc_stream_needs_decrypt(pParams, lookupObj))
					{
						size_t plainLen = 0;
						unsigned char *plain = vlc_decrypt_copy(pParams, lookupObj, PDF_CRYPT_TARGET_STREAM, encBuf, nr, &plainLen);
						if (NULL != plain)
						{
							free(encBuf);
							encBuf = plain;
							nr = plainLen;
						}
						else
							nr = 0;
					}
					if (strstr(hdr, "/FlateDecode") != NULL)
					{
						unsigned char *dec = NULL;
						size_t decLen = 0;
						if (myInflate(&dec, &decLen, encBuf, nr) == MY_FLATE_OK && NULL != dec)
						{
							size_t cp = decLen < rawNeeded ? decLen : rawNeeded;
							memcpy(rawLookup, dec, cp);
							gotBytes = (cp > 0);
							free(dec);
						}
					}
					else
					{
						size_t cp = nr < rawNeeded ? nr : rawNeeded;
						memcpy(rawLookup, encBuf, cp);
						gotBytes = (cp > 0);
					}
				}
				free(encBuf);
			}
		}
	}

	if (gotBytes)
	{
		meta->paletteRgb = (unsigned char *)calloc((size_t)numEntries, 3u);
		if (NULL != meta->paletteRgb)
		{
			meta->paletteEntries = numEntries;
			for (int i = 0; i < numEntries; i++)
			{
				if (baseComps == 1)
				{
					meta->paletteRgb[i * 3 + 0] = rawLookup[i];
					meta->paletteRgb[i * 3 + 1] = rawLookup[i];
					meta->paletteRgb[i * 3 + 2] = rawLookup[i];
				}
				else if (baseComps == 4)
				{
					int c = rawLookup[i * 4 + 0], m = rawLookup[i * 4 + 1];
					int y = rawLookup[i * 4 + 2], k = rawLookup[i * 4 + 3];
					meta->paletteRgb[i * 3 + 0] = (unsigned char)(255 - ((c * (255 - k)) / 255 + k));
					meta->paletteRgb[i * 3 + 1] = (unsigned char)(255 - ((m * (255 - k)) / 255 + k));
					meta->paletteRgb[i * 3 + 2] = (unsigned char)(255 - ((y * (255 - k)) / 255 + k));
				}
				else
				{
					meta->paletteRgb[i * 3 + 0] = rawLookup[i * 3 + 0];
					meta->paletteRgb[i * 3 + 1] = rawLookup[i * 3 + 1];
					meta->paletteRgb[i * 3 + 2] = rawLookup[i * 3 + 2];
				}
			}
		}
	}
	free(rawLookup);
}

/* ---------------------------------------------------------------------------
 * 3C. Image dictionary metadata parser
 * -------------------------------------------------------------------------*/
static int vlc_parse_image_dict(Params *pParams, const char *dictText, VlcImageMeta *meta, int objNum)
{
	memset(meta, 0, sizeof(*meta));
	strcpy(meta->colorSpace, "rgb");
	strcpy(meta->encoding, "image");
	meta->bpc = 8;
	meta->components = 3;

	const char *pW = vlc_find_dict_key(dictText, "/Width");
	if (NULL == pW)
		pW = vlc_find_dict_key(dictText, "/W");
	meta->width = vlc_parse_int_or_ref(pParams, pW, 0);

	const char *pH = vlc_find_dict_key(dictText, "/Height");
	if (NULL == pH)
		pH = vlc_find_dict_key(dictText, "/H");
	meta->height = vlc_parse_int_or_ref(pParams, pH, 0);

	if (meta->width <= 0 || meta->height <= 0)
		return 0;

	const char *pBpc = vlc_find_dict_key(dictText, "/BitsPerComponent");
	if (NULL == pBpc)
		pBpc = vlc_find_dict_key(dictText, "/BPC");
	meta->bpc = vlc_parse_int_or_ref(pParams, pBpc, 8);

	const char *pImMask = vlc_find_dict_key(dictText, "/ImageMask");
	if (NULL == pImMask)
		pImMask = vlc_find_dict_key(dictText, "/IM");
	if (NULL != pImMask)
	{
		while (*pImMask && isspace((unsigned char)*pImMask))
			pImMask++;
		if (strncmp(pImMask, "true", 4) == 0)
		{
			meta->isImageMask = 1;
			meta->bpc = 1;
			meta->components = 1;
			strcpy(meta->colorSpace, "gray");
		}
	}

	const char *pInterp = vlc_find_dict_key(dictText, "/Interpolate");
	if (NULL == pInterp)
		pInterp = vlc_find_dict_key(dictText, "/I");
	if (NULL != pInterp)
	{
		while (*pInterp && isspace((unsigned char)*pInterp))
			pInterp++;
		if (strncmp(pInterp, "true", 4) == 0)
			meta->interpolated = 1;
	}

	const char *pSmask = vlc_find_dict_key(dictText, "/SMask");
	if (NULL != pSmask)
		meta->smaskObjNum = vlc_parse_ref_only(pSmask);

	const char *pMask = vlc_find_dict_key(dictText, "/Mask");
	if (NULL != pMask)
		meta->maskObjNum = vlc_parse_ref_only(pMask);

	if (!meta->isImageMask)
	{
		const char *pCs = vlc_find_dict_key(dictText, "/ColorSpace");
		if (NULL == pCs)
			pCs = vlc_find_dict_key(dictText, "/CS");
		if (NULL != pCs)
		{
			char indCsBuf[1024];
			while (*pCs && isspace((unsigned char)*pCs))
				pCs++;
			int csRef = vlc_parse_ref_only(pCs);
			if (csRef > 0 && vlc_read_object_header_text(pParams, csRef, indCsBuf, sizeof(indCsBuf), NULL))
			{
				char *pObjKw = strstr(indCsBuf, "obj");
				pCs = (NULL != pObjKw) ? (pObjKw + 3) : indCsBuf;
				while (*pCs && isspace((unsigned char)*pCs))
					pCs++;
			}
			if (*pCs == '[')
			{
				const char *inner = pCs + 1;
				while (*inner && isspace((unsigned char)*inner))
					inner++;
				if (strncmp(inner, "/ICCBased", 9) == 0)
				{
					strcpy(meta->colorSpace, "icc");
					int iccRef = vlc_parse_ref_only(inner + 9);
					meta->components = (iccRef > 0) ? vlc_read_icc_components(pParams, iccRef) : 3;
				}
				else if (strncmp(inner, "/Indexed", 8) == 0 || strncmp(inner, "/I", 2) == 0)
				{
					strcpy(meta->colorSpace, "index");
					meta->components = 1;
					vlc_load_indexed_palette(pParams, pCs, meta, objNum);
				}
				else if (strncmp(inner, "/Lab", 4) == 0)
				{
					strcpy(meta->colorSpace, "lab");
					meta->components = 3;
				}
				else if (strncmp(inner, "/Separation", 11) == 0)
				{
					strcpy(meta->colorSpace, "sep");
					meta->components = 1;
				}
				else if (strncmp(inner, "/DeviceN", 8) == 0)
				{
					strcpy(meta->colorSpace, "devn");
					meta->components = 4;
				}
			}
			else if (strncmp(pCs, "/DeviceGray", 11) == 0 || strncmp(pCs, "/CalGray", 8) == 0 || strncmp(pCs, "/G", 2) == 0)
			{
				strcpy(meta->colorSpace, "gray");
				meta->components = 1;
			}
			else if (strncmp(pCs, "/DeviceCMYK", 11) == 0 || strncmp(pCs, "/CMYK", 5) == 0)
			{
				strcpy(meta->colorSpace, "cmyk");
				meta->components = 4;
			}
			else
			{
				strcpy(meta->colorSpace, "rgb");
				meta->components = 3;
			}
		}
	}

	const char *pFlt = vlc_find_dict_key(dictText, "/Filter");
	if (NULL == pFlt)
		pFlt = vlc_find_dict_key(dictText, "/F");
	if (NULL != pFlt)
	{
		if (strstr(pFlt, "DCTDecode") != NULL || strstr(pFlt, "/DCT") != NULL)
		{
			strcpy(meta->encoding, "jpeg");
			strcpy(meta->primaryFilter, "DCTDecode");
		}
		else if (strstr(pFlt, "JPXDecode") != NULL)
		{
			strcpy(meta->encoding, "jpx");
			strcpy(meta->primaryFilter, "JPXDecode");
		}
		else if (strstr(pFlt, "JBIG2Decode") != NULL)
		{
			strcpy(meta->encoding, "jbig2");
			strcpy(meta->primaryFilter, "JBIG2Decode");
		}
		else if (strstr(pFlt, "CCITTFaxDecode") != NULL || strstr(pFlt, "/CCF") != NULL)
		{
			strcpy(meta->encoding, "ccitt");
			strcpy(meta->primaryFilter, "CCITTFaxDecode");
		}
		else if (strstr(pFlt, "FlateDecode") != NULL || strstr(pFlt, "/Fl") != NULL)
		{
			strcpy(meta->encoding, "image");
			strcpy(meta->primaryFilter, "FlateDecode");
		}
		else if (strstr(pFlt, "LZWDecode") != NULL || strstr(pFlt, "/LZW") != NULL)
		{
			strcpy(meta->encoding, "image");
			strcpy(meta->primaryFilter, "LZWDecode");
		}
		else if (strstr(pFlt, "RunLengthDecode") != NULL || strstr(pFlt, "/RL") != NULL)
		{
			strcpy(meta->encoding, "image");
			strcpy(meta->primaryFilter, "RunLengthDecode");
		}
	}
	return 1;
}

/* ---------------------------------------------------------------------------
 * 3D. Stream decoding, color conversion & callback emission
 * -------------------------------------------------------------------------*/
static unsigned char *vlc_build_output_image(Params *pParams, const char *dictBuf,
											 const VlcImageMeta *meta, long streamFileOffset,
											 size_t encodedSize, const char **extInOut, size_t *outLen,
											 int objNum)
{
	unsigned char *rawStream = (unsigned char *)malloc(encodedSize);
	if (NULL == rawStream)
		return NULL;

	if (fseek(pParams->fp, streamFileOffset, SEEK_SET) != 0)
	{
		free(rawStream);
		return NULL;
	}
	size_t nRead = fread(rawStream, 1, encodedSize, pParams->fp);
	if (nRead == 0)
	{
		free(rawStream);
		return NULL;
	}

	/* Encrypted PDF: decrypt the raw stream before any filter (or native passthrough) is applied.
	 * The branch that goes through getDecodedStream() below re-reads the stream and decrypts it itself. */
	int bNeedsDecrypt = vlc_stream_needs_decrypt(pParams, objNum);
	uint32_t objGen = ((uint32_t)objNum < pParams->nObjsTableSizeFromPrescanFile && NULL != pParams->myObjsTable[objNum])
						  ? pParams->myObjsTable[objNum]->Obj.Generation
						  : 0u;
	if (bNeedsDecrypt && (strcmp(meta->encoding, "jpeg") == 0 || strcmp(meta->encoding, "jpx") == 0 ||
						  strcmp(meta->encoding, "jbig2") == 0 || strcmp(meta->primaryFilter, "FlateDecode") == 0 ||
						  meta->primaryFilter[0] == '\0' ||
						  (strcmp(meta->encoding, "ccitt") == 0 && strcmp(*extInOut, "ccitt") == 0)))
	{
		PdfCryptoParams *cp = pParams->pCryptoParams;
		int bDecryptOK;

		cp->method = (cp->V < 4) ? PDF_CRYPT_AUTO : cp->streamMethod;
		cp->target = PDF_CRYPT_TARGET_STREAM;
		cp->objectNumber = (uint32_t)objNum;
		cp->generationNumber = objGen;
		cp->pInput = rawStream;
		cp->lenInput = nRead;
		bDecryptOK = Decrypt(pParams);
		cp->pInput = NULL;
		cp->lenInput = 0;
		if (!bDecryptOK || NULL == cp->pszStream)
		{
			free(rawStream);
			return NULL;
		}
		unsigned char *plain = (unsigned char *)malloc(cp->lenStreamValue > 0 ? cp->lenStreamValue : 1u);
		if (NULL == plain)
		{
			free(rawStream);
			return NULL;
		}
		memcpy(plain, cp->pszStream, cp->lenStreamValue);
		nRead = (size_t)cp->lenStreamValue;
		free(rawStream);
		rawStream = plain;
	}

	/* Native passthrough for DCTDecode, JPXDecode, JBIG2Decode, or raw CCITT */
	if (strcmp(meta->encoding, "jpeg") == 0 ||
		strcmp(meta->encoding, "jpx") == 0 ||
		strcmp(meta->encoding, "jbig2") == 0 ||
		(strcmp(meta->encoding, "ccitt") == 0 && strcmp(*extInOut, "ccitt") == 0))
	{
		*outLen = nRead;
		return rawStream;
	}

	unsigned char *decBuf = NULL;
	size_t decLen = 0;
	int decodedOk = 0;

	if (strcmp(meta->primaryFilter, "FlateDecode") == 0)
	{
		if (myInflate(&decBuf, &decLen, rawStream, nRead) == MY_FLATE_OK && NULL != decBuf)
			decodedOk = 1;
	}
	else if (meta->primaryFilter[0] == '\0')
	{
		decBuf = rawStream;
		decLen = nRead;
		rawStream = NULL;
		decodedOk = 1;
	}
	else
	{
		MyContent_t tmpContent;
		memset(&tmpContent, 0, sizeof(tmpContent));
		tmpContent.Offset = (uint32_t)streamFileOffset;
		tmpContent.LengthFromPdf = (uint32_t)nRead;
		tmpContent.ObjectNumber = (uint32_t)objNum;
		tmpContent.GenerationNumber = objGen;
		mydictionaryqueuelist_Init(&(tmpContent.decodeParms), 1, 1);
		mystringqueuelist_Init(&(tmpContent.queueFilters));
		mystringqueuelist_Enqueue(&(tmpContent.queueFilters), meta->primaryFilter);
		decBuf = getDecodedStream(pParams, &decLen, &tmpContent);
		mydictionaryqueuelist_Free(&(tmpContent.decodeParms));
		mystringqueuelist_Free(&(tmpContent.queueFilters));
		if (NULL != decBuf)
			decodedOk = 1;
	}

	if (NULL != rawStream)
		free(rawStream);
	if (!decodedOk || NULL == decBuf)
		return NULL;

	int predictor = vlc_parse_int_or_ref(pParams, vlc_find_dict_key(dictBuf, "/Predictor"), 1);
	if (predictor > 1)
	{
		int cols = vlc_parse_int_or_ref(pParams, vlc_find_dict_key(dictBuf, "/Columns"), meta->width);
		int clrs = vlc_parse_int_or_ref(pParams, vlc_find_dict_key(dictBuf, "/Colors"), meta->components);
		size_t unpredLen = 0;
		unsigned char *unpred = ManageDecodeParams(decBuf, decLen, NULL, &unpredLen, predictor, cols, clrs, meta->bpc);
		if (NULL != unpred && unpredLen > 0)
		{
			free(decBuf);
			decBuf = unpred;
			decLen = unpredLen;
		}
	}

	unsigned char *finalPixels = decBuf;
	int finalComps = meta->components;
	int finalBpc = meta->bpc;
	int pngColorType = (finalComps == 1) ? 0 : 2;

	if (strcmp(meta->colorSpace, "index") == 0 && NULL != meta->paletteRgb)
	{
		if (strcmp(*extInOut, "png") == 0)
			pngColorType = 3;
		else
		{
			unsigned char *rgb = vlc_indexed_to_rgb8(decBuf, meta->width, meta->height, meta->bpc, meta->paletteRgb, meta->paletteEntries);
			if (NULL != rgb)
			{
				finalPixels = rgb;
				finalComps = 3;
				finalBpc = 8;
			}
		}
	}
	else if (finalComps == 4 && finalBpc == 8)
	{
		unsigned char *rgb = vlc_cmyk8_to_rgb8(decBuf, meta->width, meta->height);
		if (NULL != rgb)
		{
			finalPixels = rgb;
			finalComps = 3;
			pngColorType = 2;
		}
	}

	size_t expectedBytes = (size_t)meta->height * (((size_t)meta->width * (size_t)finalComps * (size_t)finalBpc + 7u) / 8u);
	size_t actualBytes = (finalPixels == decBuf) ? decLen : expectedBytes;
	if (actualBytes < expectedBytes)
	{
		unsigned char *padded = (unsigned char *)calloc(expectedBytes, 1u);
		if (NULL != padded)
		{
			memcpy(padded, finalPixels, actualBytes);
			if (finalPixels != decBuf)
				free(finalPixels);
			finalPixels = padded;
		}
	}

	unsigned char *outBytes = NULL;
	if (strcmp(*extInOut, "png") == 0)
		outBytes = vlc_encode_png(finalPixels, meta->width, meta->height, finalBpc, pngColorType, meta->paletteRgb, meta->paletteEntries, outLen);
	else
		outBytes = vlc_encode_pnm(finalPixels, meta->width, meta->height, finalComps, finalBpc, extInOut, outLen);

	if (finalPixels != decBuf)
		free(finalPixels);
	free(decBuf);
	return outBytes;
}

static int vlc_emit_single_image_object(Params *pParams, int objNum, int pageNumber, vlcpdf_ImageType imgType)
{
	if (objNum < 1 || (uint32_t)objNum >= pParams->nObjsTableSizeFromPrescanFile ||
		NULL == pParams->myObjsTable[objNum] || pParams->myObjsTable[objNum]->Obj.Offset <= 0)
		return 1;

	long savedPos = ftell(pParams->fp);
	char dictBuf[4096];
	long streamFileOffset = -1L;

	if (!vlc_read_object_header_text(pParams, objNum, dictBuf, sizeof(dictBuf), &streamFileOffset) || streamFileOffset < 0)
	{
		if (savedPos >= 0)
			fseek(pParams->fp, savedPos, SEEK_SET);
		return 1;
	}

	char *pStmKw = strstr(dictBuf, "stream");
	if (NULL != pStmKw)
		*pStmKw = '\0';

	VlcImageMeta meta;
	if (!vlc_parse_image_dict(pParams, dictBuf, &meta, objNum))
	{
		if (savedPos >= 0)
			fseek(pParams->fp, savedPos, SEEK_SET);
		return 1;
	}

	if (meta.isImageMask && imgType == VLCPDF_IMG_TYPE_IMAGE)
		imgType = VLCPDF_IMG_TYPE_MASK;

	int encodedSize = vlc_parse_int_or_ref(pParams, vlc_find_dict_key(dictBuf, "/Length"), 0);
	if (encodedSize <= 0)
	{
		vlc_free_image_meta(&meta);
		if (savedPos >= 0)
			fseek(pParams->fp, savedPos, SEEK_SET);
		return 1;
	}

	double xPpi = 72.0, yPpi = 72.0;
	vlc_compute_image_ppi(pParams, meta.width, meta.height, &xPpi, &yPpi);

	vlcpdf_ImageFormat fmt = (vlcpdf_ImageFormat)pParams->nImageExtractFormat;
	const char *ext = "png";
	if (strcmp(meta.encoding, "jpeg") == 0)
		ext = "jpg";
	else if (strcmp(meta.encoding, "jpx") == 0)
		ext = "jp2";
	else if (strcmp(meta.encoding, "jbig2") == 0)
		ext = "jb2";
	else if (strcmp(meta.encoding, "ccitt") == 0 && fmt != VLCPDF_IMG_FMT_PNG)
		ext = "ccitt";
	else if (fmt == VLCPDF_IMG_FMT_PPM || (fmt == VLCPDF_IMG_FMT_JPEG && strcmp(meta.encoding, "jpeg") != 0))
		ext = (meta.components == 1 && meta.bpc == 1) ? "pbm" : (meta.components == 1 ? "pgm" : "ppm");

	vlcpdf_ImageInfo info;
	memset(&info, 0, sizeof(info));
	info.page_number = pageNumber;
	info.image_index = pParams->nCurrentPageImageIndex++;
	info.obj_num = objNum;
	info.obj_gen = (int32_t)pParams->myObjsTable[objNum]->Obj.Generation;
	info.is_inline = 0;
	info.image_type = imgType;
	info.width = meta.width;
	info.height = meta.height;
	info.components = meta.components;
	info.bits_per_component = meta.bpc;
	info.interpolated = meta.interpolated;
	info.x_ppi = xPpi;
	info.y_ppi = yPpi;
	info.encoded_size = (size_t)encodedSize;
	info.color_space = meta.colorSpace;
	info.encoding = meta.encoding;
	info.suggested_ext = ext;

	int ok = 1;
	if (fmt == VLCPDF_IMG_FMT_LIST || NULL == pParams->pfnImageCallback)
	{
		if (NULL != pParams->pfnImageCallback && !pParams->pfnImageCallback(pParams->pImageCallbackUser, pParams->szFileName, &info, NULL, 0))
		{
			pParams->bCancelRequested = 1;
			ok = 0;
		}
	}
	else
	{
		size_t outLen = 0;
		unsigned char *outBytes = vlc_build_output_image(pParams, dictBuf, &meta, streamFileOffset, (size_t)encodedSize, &ext, &outLen, objNum);
		info.suggested_ext = ext;
		if (NULL != outBytes && outLen > 0)
		{
			if (!pParams->pfnImageCallback(pParams->pImageCallbackUser, pParams->szFileName, &info, outBytes, outLen))
			{
				pParams->bCancelRequested = 1;
				ok = 0;
			}
			free(outBytes);
		}
	}

	int smaskObj = meta.smaskObjNum;
	int maskObj = meta.maskObjNum;
	vlc_free_image_meta(&meta);
	if (savedPos >= 0)
		fseek(pParams->fp, savedPos, SEEK_SET);

	if (ok && smaskObj > 0)
		ok = vlc_emit_single_image_object(pParams, smaskObj, pageNumber, VLCPDF_IMG_TYPE_SMASK);
	if (ok && maskObj > 0)
		ok = vlc_emit_single_image_object(pParams, maskObj, pageNumber, VLCPDF_IMG_TYPE_MASK);
	return ok;
}

int vlc_OnImageXObjectDo(Params *pParams, int objNum, int pageNumber)
{
	if (NULL == pParams || !pParams->bExtractImagesMode)
		return 1;
	return vlc_emit_single_image_object(pParams, objNum, pageNumber, VLCPDF_IMG_TYPE_IMAGE);
}
