typedef struct tagQdfInheritedPageAttrs {
	char *pszMediaBox, *pszCropBox, *pszResources, *pszRotate;
} QdfInheritedPageAttrs;

static void QdfFreeInheritedAttrs(QdfInheritedPageAttrs *a) {
	if (!a) return;
	free(a->pszMediaBox); free(a->pszCropBox); free(a->pszResources); free(a->pszRotate);
	memset(a, 0, sizeof(*a));
}
static char *QdfStrDup(const char *s) {
	if (!s) return NULL;
	size_t n = strlen(s); char *d = (char *)malloc(n + 1);
	if (d) memcpy(d, s, n + 1);
	return d;
}
static void QdfCopyInheritedAttrs(QdfInheritedPageAttrs *dst, const QdfInheritedPageAttrs *src) {
	memset(dst, 0, sizeof(*dst));
	if (!src) return;
	dst->pszMediaBox = QdfStrDup(src->pszMediaBox); dst->pszCropBox = QdfStrDup(src->pszCropBox);
	dst->pszResources = QdfStrDup(src->pszResources); dst->pszRotate = QdfStrDup(src->pszRotate);
}
static int QdfIsSpace(unsigned char c) {
	return (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\0');
}
static int QdfIsDelim(unsigned char c) {
	return QdfIsSpace(c) || c == '(' || c == ')' || c == '<' || c == '>' || c == '[' || c == ']' || c == '{' || c == '}' || c == '/' || c == '%';
}
static size_t QdfSkipParens(const unsigned char *b, size_t len, size_t pos) {
	int d = 1; pos++;
	while (pos < len && d > 0) {
		if (b[pos] == '\\') pos += 2;
		else if (b[pos] == '(') { d++; pos++; }
		else if (b[pos] == ')') { d--; pos++; }
		else pos++;
	}
	return (pos > len) ? len : pos;
}
static size_t QdfSkipValue(const unsigned char *buf, size_t len, size_t pos) {
	while (pos < len) {
		if (QdfIsSpace(buf[pos])) pos++;
		else if (buf[pos] == '%') { while (pos < len && buf[pos] != '\n' && buf[pos] != '\r') pos++; }
		else break;
	}
	if (pos >= len) return len;
	if (buf[pos] == '<' && pos + 1 < len && buf[pos + 1] == '<') {
		int d = 1; pos += 2;
		while (pos < len && d > 0) {
			if (buf[pos] == '(') pos = QdfSkipParens(buf, len, pos);
			else if (buf[pos] == '<' && pos + 1 < len && buf[pos + 1] == '<') { d++; pos += 2; }
			else if (buf[pos] == '>' && pos + 1 < len && buf[pos + 1] == '>') { d--; pos += 2; }
			else pos++;
		}
		return (pos > len) ? len : pos;
	}
	if (buf[pos] == '[') {
		int d = 1; pos++;
		while (pos < len && d > 0) {
			if (buf[pos] == '(') pos = QdfSkipParens(buf, len, pos);
			else if (buf[pos] == '[') { d++; pos++; }
			else if (buf[pos] == ']') { d--; pos++; }
			else pos++;
		}
		return (pos > len) ? len : pos;
	}
	if (buf[pos] == '(') return QdfSkipParens(buf, len, pos);
	if (buf[pos] == '<') { pos++; while (pos < len && buf[pos] != '>') pos++; return (pos < len) ? pos + 1 : len; }
	if (buf[pos] == '/') { pos++; while (pos < len && !QdfIsDelim(buf[pos])) pos++; return pos; }
	size_t a0 = pos;
	while (pos < len && !QdfIsDelim(buf[pos])) pos++;
	int dig = (pos > a0);
	for (size_t k = a0; k < pos; k++) if (buf[k] < '0' || buf[k] > '9') { dig = 0; break; }
	if (dig) {
		size_t p2 = pos; while (p2 < len && QdfIsSpace(buf[p2])) p2++;
		size_t g0 = p2; while (p2 < len && buf[p2] >= '0' && buf[p2] <= '9') p2++;
		if (p2 > g0 && p2 < len && QdfIsSpace(buf[p2])) {
			size_t p3 = p2; while (p3 < len && QdfIsSpace(buf[p3])) p3++;
			if (p3 < len && buf[p3] == 'R' && (p3 + 1 >= len || QdfIsDelim(buf[p3 + 1]))) return p3 + 1;
		}
	}
	return pos;
}
static size_t QdfFindTopDict(const unsigned char *b, size_t len, size_t *outEnd) {
	size_t i = 0;
	while (i + 1 < len && !(b[i] == '<' && b[i + 1] == '<')) i++;
	if (i + 1 >= len) { *outEnd = 0; return 0; }
	size_t ds = i + 2, p = ds; int d = 1;
	while (p < len && d > 0) {
		if (b[p] == '(') p = QdfSkipParens(b, len, p);
		else if (b[p] == '<' && p + 1 < len && b[p + 1] == '<') { d++; p += 2; }
		else if (b[p] == '>' && p + 1 < len && b[p + 1] == '>') { d--; if (d == 0) break; p += 2; }
		else p++;
	}
	*outEnd = p; return ds;
}
static int QdfFindDictKey(const unsigned char *b, size_t len, const char *key, size_t *vs, size_t *ve) {
	size_t de = 0, pos = QdfFindTopDict(b, len, &de), kl = strlen(key);
	if (pos == 0) return 0;
	while (pos < de) {
		while (pos < de && QdfIsSpace(b[pos])) pos++;
		if (pos >= de) break;
		if (b[pos] == '%') { while (pos < de && b[pos] != '\n' && b[pos] != '\r') pos++; continue; }
		if (b[pos] != '/') break;
		size_t ks = ++pos; while (pos < de && !QdfIsDelim(b[pos])) pos++;
		size_t nlen = pos - ks; while (pos < de && QdfIsSpace(b[pos])) pos++;
		size_t v0 = pos, v1 = QdfSkipValue(b, de, v0);
		if (nlen == kl && memcmp(b + ks, key, kl) == 0) { if (vs) *vs = v0; if (ve) *ve = v1; return 1; }
		pos = v1;
	}
	return 0;
}
static int QdfParseIndirectRef(const unsigned char *b, size_t s, size_t e, uint32_t *out) {
	while (s < e && QdfIsSpace(b[s])) s++;
	if (s >= e || b[s] < '0' || b[s] > '9') return 0;
	uint32_t num = 0; while (s < e && b[s] >= '0' && b[s] <= '9') { num = num * 10u + (uint32_t)(b[s++] - '0'); }
	while (s < e && QdfIsSpace(b[s])) s++;
	if (s >= e || b[s] < '0' || b[s] > '9') return 0;
	while (s < e && b[s] >= '0' && b[s] <= '9') s++;
	while (s < e && QdfIsSpace(b[s])) s++;
	if (s < e && b[s] == 'R') { *out = num; return 1; }
	return 0;
}
static int QdfLoadObjectBytes(Params *pParams, uint32_t objNum, unsigned char **outBuf, size_t *outLen) {
	*outBuf = NULL; *outLen = 0;
	if (objNum == 0 || objNum >= ((pParams->myPdfTrailer.Size > 0 && (uint32_t)pParams->myPdfTrailer.Size > pParams->nObjsTableSizeFromPrescanFile) ? (uint32_t)pParams->myPdfTrailer.Size : pParams->nObjsTableSizeFromPrescanFile) || !pParams->myObjsTable[objNum]) return 0;
	uint32_t otype = pParams->myObjsTable[objNum]->Obj.Type;
	if (0 == otype && pParams->myObjsTable[objNum]->Obj.Offset > 0) otype = OBJ_TYPE_IN_USE;
	if (OBJ_TYPE_STREAM == otype) {
		pParams->nObjToParse = (int)objNum;
		if (!LoadFirstBlock(pParams, (int)objNum, "QdfLoadObjectBytes")) return 0;
		pParams->blockCurPos = 0;
		if (pParams->blockLen == 0) return 0;
		unsigned char *b = (unsigned char *)malloc((size_t)pParams->blockLen + 1);
		if (!b) return 0;
		memcpy(b, pParams->myBlock, (size_t)pParams->blockLen); b[pParams->blockLen] = '\0';
		*outBuf = b; *outLen = (size_t)pParams->blockLen; return 1;
	}
	if (OBJ_TYPE_IN_USE != otype) return 0;
	size_t cap = 4096, len = 0; int ch;
	if (fseek(pParams->fp, pParams->myObjsTable[objNum]->Obj.Offset, SEEK_SET) != 0) return 0;
	unsigned char *b = (unsigned char *)malloc(cap);
	if (!b) return 0;
	while ((ch = fgetc(pParams->fp)) != EOF) {
		if (len + 4 >= cap) { cap *= 2; unsigned char *t = (unsigned char *)realloc(b, cap); if (!t) { free(b); return 0; } b = t; }
		b[len++] = (unsigned char)ch;
		if (len >= 6 && memcmp(b + len - 6, "endobj", 6) == 0 && (len == 6 || QdfIsDelim(b[len - 7]))) break;
		if (len >= 6 && memcmp(b + len - 6, "stream", 6) == 0 && (len == 6 || QdfIsDelim(b[len - 7]))) break;
	}
	b[len] = '\0'; *outBuf = b; *outLen = len; return 1;
}
static void QdfUpdateAttr(char **dst, const unsigned char *b, size_t vs, size_t ve) {
	free(*dst); *dst = (char *)malloc(ve - vs + 1);
	if (*dst) { memcpy(*dst, b + vs, ve - vs); (*dst)[ve - vs] = '\0'; }
}
static int QdfCollectPages(Params *pParams, uint32_t nodeObj, const QdfInheritedPageAttrs *par,
						   uint32_t **pObjs, QdfInheritedPageAttrs **pAttrs, uint32_t *pCnt, uint32_t *pCap, unsigned char *vis) {
	if (nodeObj == 0 || nodeObj >= ((pParams->myPdfTrailer.Size > 0 && (uint32_t)pParams->myPdfTrailer.Size > pParams->nObjsTableSizeFromPrescanFile) ? (uint32_t)pParams->myPdfTrailer.Size : pParams->nObjsTableSizeFromPrescanFile) || vis[nodeObj]) return 1;
	vis[nodeObj] = 1;
	unsigned char *buf = NULL; size_t len = 0;
	if (!QdfLoadObjectBytes(pParams, nodeObj, &buf, &len) || !buf) return 0;
	QdfInheritedPageAttrs cur; QdfCopyInheritedAttrs(&cur, par);
	size_t vs = 0, ve = 0;
	if (QdfFindDictKey(buf, len, "MediaBox", &vs, &ve)) QdfUpdateAttr(&cur.pszMediaBox, buf, vs, ve);
	if (QdfFindDictKey(buf, len, "CropBox", &vs, &ve)) QdfUpdateAttr(&cur.pszCropBox, buf, vs, ve);
	if (QdfFindDictKey(buf, len, "Resources", &vs, &ve)) QdfUpdateAttr(&cur.pszResources, buf, vs, ve);
	if (QdfFindDictKey(buf, len, "Rotate", &vs, &ve)) QdfUpdateAttr(&cur.pszRotate, buf, vs, ve);
	int isPages = 0;
	if (QdfFindDictKey(buf, len, "Type", &vs, &ve)) {
		while (vs < ve && QdfIsSpace(buf[vs])) vs++;
		if (ve - vs >= 6 && memcmp(buf + vs, "/Pages", 6) == 0 && (vs + 6 >= ve || QdfIsDelim(buf[vs + 6]))) isPages = 1;
	} else if (QdfFindDictKey(buf, len, "Kids", &vs, &ve)) isPages = 1;
	if (isPages) {
		if (QdfFindDictKey(buf, len, "Kids", &vs, &ve)) {
			size_t p = vs; while (p < ve && buf[p] != '[') p++;
			if (p < ve) p++;
			while (p < ve && buf[p] != ']') {
				while (p < ve && QdfIsSpace(buf[p])) p++;
				if (p >= ve || buf[p] == ']') break;
				size_t r0 = p, r1 = QdfSkipValue(buf, ve, r0); uint32_t ch = 0;
				if (buf[r0] >= '0' && buf[r0] <= '9' && QdfParseIndirectRef(buf, r0, r1, &ch)) {
					if (!QdfCollectPages(pParams, ch, &cur, pObjs, pAttrs, pCnt, pCap, vis)) { QdfFreeInheritedAttrs(&cur); free(buf); return 0; }
				}
				p = r1;
			}
		}
		QdfFreeInheritedAttrs(&cur);
	} else {
		if (*pCnt >= *pCap) {
			uint32_t nc = (*pCap == 0) ? 64 : (*pCap * 2);
			uint32_t *to = (uint32_t *)realloc(*pObjs, sizeof(uint32_t) * nc);
			QdfInheritedPageAttrs *ta = (QdfInheritedPageAttrs *)realloc(*pAttrs, sizeof(QdfInheritedPageAttrs) * nc);
			if (!to || !ta) { free(to); free(ta); QdfFreeInheritedAttrs(&cur); free(buf); return 0; }
			*pObjs = to; *pAttrs = ta; *pCap = nc;
		}
		(*pObjs)[*pCnt] = nodeObj; (*pAttrs)[*pCnt] = cur; (*pCnt)++;
	}
	free(buf); return 1;
}
static void QdfScanReferences(const unsigned char *b, size_t len, uint32_t maxObj, unsigned char *reach, const unsigned char *excl, uint32_t *q, uint32_t *tail) {
	size_t i = 0;
	while (i < len) {
		if (b[i] == '(') { i = QdfSkipParens(b, len, i); continue; }
		if (b[i] == '<') { if (i + 1 < len && b[i + 1] == '<') { i += 2; continue; } i++; while (i < len && b[i] != '>') i++; if (i < len) i++; continue; }
		if (b[i] == '/') { i++; while (i < len && !QdfIsDelim(b[i])) i++; continue; }
		if (b[i] >= '0' && b[i] <= '9' && (i == 0 || QdfIsDelim(b[i - 1]))) {
			size_t p = i; uint32_t num = 0;
			while (p < len && b[p] >= '0' && b[p] <= '9') { if (num <= maxObj) num = num * 10u + (uint32_t)(b[p] - '0'); p++; }
			if (p < len && QdfIsSpace(b[p])) {
				while (p < len && QdfIsSpace(b[p])) p++;
				size_t g0 = p; while (p < len && b[p] >= '0' && b[p] <= '9') p++;
				if (p > g0 && p < len && QdfIsSpace(b[p])) {
					while (p < len && QdfIsSpace(b[p])) p++;
					if (p < len && b[p] == 'R' && (p + 1 >= len || QdfIsDelim(b[p + 1]))) {
						if (num > 0 && num < maxObj && !reach[num] && (!excl || !excl[num])) { reach[num] = 1; q[(*tail)++] = num; }
						i = p + 1; continue;
					}
				}
			}
			i = p; continue;
		}
		i++;
	}
}
static unsigned char *QdfRewriteDictObject(uint32_t objNum, const unsigned char *b, size_t len, int isCat, uint32_t rootPages, const QdfInheritedPageAttrs *at, size_t *outLen) {
	size_t de = 0, pos = QdfFindTopDict(b, len, &de);
	if (pos == 0) return NULL;
	size_t cap = len + 4096 + (at ? ((at->pszMediaBox ? strlen(at->pszMediaBox) : 0) + (at->pszCropBox ? strlen(at->pszCropBox) : 0) + (at->pszResources ? strlen(at->pszResources) : 0) + (at->pszRotate ? strlen(at->pszRotate) : 0) + 128) : 0);
	unsigned char *out = (unsigned char *)malloc(cap);
	if (!out) return NULL;
	size_t w = (size_t)snprintf((char *)out, cap, "%u 0 obj\n<< ", objNum);
	int hMB = 0, hCB = 0, hRes = 0, hRot = 0;
	while (pos < de) {
		while (pos < de && QdfIsSpace(b[pos])) pos++;
		if (pos >= de) break;
		if (b[pos] == '%') { while (pos < de && b[pos] != '\n' && b[pos] != '\r') pos++; continue; }
		if (b[pos] != '/') break;
		size_t k0 = pos, n0 = ++pos; while (pos < de && !QdfIsDelim(b[pos])) pos++;
		size_t nl = pos - n0; while (pos < de && QdfIsSpace(b[pos])) pos++;
		size_t v0 = pos, v1 = QdfSkipValue(b, de, v0); pos = v1;
		int skip = 0;
		if (isCat) {
			int keep = ((nl == 4 && !memcmp(b + n0, "Type", 4)) || (nl == 7 && !memcmp(b + n0, "Version", 7)) || (nl == 4 && !memcmp(b + n0, "Lang", 4)) || (nl == 8 && !memcmp(b + n0, "MarkInfo", 8)) || (nl == 8 && !memcmp(b + n0, "Metadata", 8)) || (nl == 17 && !memcmp(b + n0, "ViewerPreferences", 17)) || (nl == 10 && !memcmp(b + n0, "PageLayout", 10)) || (nl == 8 && !memcmp(b + n0, "PageMode", 8)) || (nl == 12 && !memcmp(b + n0, "OCProperties", 12)));
			if (!keep) skip = 1;
		} else {
			if ((nl == 6 && !memcmp(b + n0, "Parent", 6)) || (nl == 6 && !memcmp(b + n0, "Annots", 6)) || (nl == 1 && !memcmp(b + n0, "B", 1))) skip = 1;
			else if (nl == 8 && !memcmp(b + n0, "MediaBox", 8)) hMB = 1;
			else if (nl == 7 && !memcmp(b + n0, "CropBox", 7)) hCB = 1;
			else if (nl == 9 && !memcmp(b + n0, "Resources", 9)) hRes = 1;
			else if (nl == 6 && !memcmp(b + n0, "Rotate", 6)) hRot = 1;
		}
		if (!skip) {
			size_t el = v1 - k0;
			if (w + el + 128 >= cap) { cap = (w + el + 128) * 2; unsigned char *t = (unsigned char *)realloc(out, cap); if (!t) { free(out); return NULL; } out = t; }
			memcpy(out + w, b + k0, el); w += el; out[w++] = ' ';
		}
	}
	if (isCat) w += (size_t)snprintf((char *)out + w, cap - w, "/Pages %u 0 R ", rootPages);
	else {
		w += (size_t)snprintf((char *)out + w, cap - w, "/Parent %u 0 R ", rootPages);
		if (at) {
			if (!hMB && at->pszMediaBox) w += (size_t)snprintf((char *)out + w, cap - w, "/MediaBox %s ", at->pszMediaBox);
			if (!hCB && at->pszCropBox) w += (size_t)snprintf((char *)out + w, cap - w, "/CropBox %s ", at->pszCropBox);
			if (!hRes && at->pszResources) w += (size_t)snprintf((char *)out + w, cap - w, "/Resources %s ", at->pszResources);
			if (!hRot && at->pszRotate) w += (size_t)snprintf((char *)out + w, cap - w, "/Rotate %s ", at->pszRotate);
		}
	}
	w += (size_t)snprintf((char *)out + w, cap - w, ">>\nendobj\n\n");
	*outLen = w; return out;
}
typedef struct tagQdfSubsetState {
	int active;
	uint32_t rootPagesObj, selPageCount, maxObj;
	uint32_t *selPageObjs;
	unsigned char *pReachable, *pPageIsSelected;
	QdfInheritedPageAttrs *pAttrsByObj;
} QdfSubsetState;

static void QdfFreeSubsetState(QdfSubsetState *st) {
	if (!st) return;
	free(st->selPageObjs); free(st->pReachable); free(st->pPageIsSelected);
	if (st->pAttrsByObj) { for (uint32_t k = 0; k <= st->maxObj; k++) QdfFreeInheritedAttrs(&st->pAttrsByObj[k]); free(st->pAttrsByObj); }
	memset(st, 0, sizeof(*st));
}
static int QdfPreparePageSubset(Params *pParams, uint32_t maxObj, QdfSubsetState *st) {
	memset(st, 0, sizeof(*st)); st->maxObj = maxObj;
	if (pParams->fromPage <= 0 && pParams->toPage <= 0) return 1;
	st->active = 1;
	uint32_t rootObj = (pParams->myPdfTrailer.Root.Number > 0) ? (uint32_t)pParams->myPdfTrailer.Root.Number : 0;
	unsigned char *cb = NULL; size_t cl = 0, vs = 0, ve = 0;
	if (!rootObj || !QdfLoadObjectBytes(pParams, rootObj, &cb, &cl) || !QdfFindDictKey(cb, cl, "Pages", &vs, &ve) || !QdfParseIndirectRef(cb, vs, ve, &st->rootPagesObj) || !st->rootPagesObj || st->rootPagesObj >= maxObj) {
		free(cb); snprintf(pParams->szError, 8192, "ERROR ExportPdfToQdf: cannot resolve /Pages root.\\n"); myShowErrorMessage(pParams, pParams->szError, 1); return 0;
	}
	free(cb);
	uint32_t *allObjs = NULL, tot = 0, cap = 0; QdfInheritedPageAttrs *allA = NULL, emp = {0};
	unsigned char *vis = (unsigned char *)calloc(maxObj + 1, 1);
	if (!vis || !QdfCollectPages(pParams, st->rootPagesObj, &emp, &allObjs, &allA, &tot, &cap, vis)) {
		free(vis); for (uint32_t k = 0; k < tot; k++) { QdfFreeInheritedAttrs(&allA[k]); }
		free(allObjs); free(allA);
		snprintf(pParams->szError, 8192, "ERROR ExportPdfToQdf: cannot traverse /Pages tree.\\n"); myShowErrorMessage(pParams, pParams->szError, 1); return 0;
	}
	free(vis);
	uint32_t fP = (pParams->fromPage > 0) ? (uint32_t)pParams->fromPage : 1;
	uint32_t lP = (pParams->toPage > 0 && (uint32_t)pParams->toPage < tot) ? (uint32_t)pParams->toPage : tot;
	if (tot == 0 || fP > tot || fP > lP) {
		for (uint32_t k = 0; k < tot; k++) { QdfFreeInheritedAttrs(&allA[k]); }
		free(allObjs); free(allA);
		snprintf(pParams->szError, 8192, "ERROR ExportPdfToQdf: page range %u..%u out of bounds (%u pages).\\n", fP, lP, tot); myShowErrorMessage(pParams, pParams->szError, 1); return 0;
	}
	st->selPageCount = lP - fP + 1; st->selPageObjs = (uint32_t *)malloc(sizeof(uint32_t) * st->selPageCount);
	st->pReachable = (unsigned char *)calloc(maxObj + 1, 1); st->pPageIsSelected = (unsigned char *)calloc(maxObj + 1, 1);
	unsigned char *excl = (unsigned char *)calloc(maxObj + 1, 1);
	st->pAttrsByObj = (QdfInheritedPageAttrs *)calloc(maxObj + 1, sizeof(QdfInheritedPageAttrs));
	uint32_t *q = (uint32_t *)malloc(sizeof(uint32_t) * (maxObj + 1)), qH = 0, qT = 0;
	for (uint32_t k = 0; k < tot; k++) {
		uint32_t po = allObjs[k];
		if (k + 1 >= fP && k + 1 <= lP) { st->selPageObjs[k + 1 - fP] = po; if (po < maxObj) { st->pPageIsSelected[po] = 1; st->pAttrsByObj[po] = allA[k]; memset(&allA[k], 0, sizeof(QdfInheritedPageAttrs)); } }
		else { if (po < maxObj) excl[po] = 1; QdfFreeInheritedAttrs(&allA[k]); }
	}
	free(allObjs); free(allA);
	st->pReachable[rootObj] = st->pReachable[st->rootPagesObj] = 1;
	if (pParams->myPdfTrailer.Info.Number > 0 && (uint32_t)pParams->myPdfTrailer.Info.Number < maxObj) { uint32_t io = (uint32_t)pParams->myPdfTrailer.Info.Number; st->pReachable[io] = 1; q[qT++] = io; }
	for (uint32_t k = 0; k < st->selPageCount; k++) if (st->selPageObjs[k] < maxObj && !st->pReachable[st->selPageObjs[k]]) { st->pReachable[st->selPageObjs[k]] = 1; q[qT++] = st->selPageObjs[k]; }
	if (QdfLoadObjectBytes(pParams, rootObj, &cb, &cl) && cb) { size_t wl = 0; unsigned char *wb = QdfRewriteDictObject(rootObj, cb, cl, 1, st->rootPagesObj, NULL, &wl); free(cb); if (wb) { QdfScanReferences(wb, wl, maxObj, st->pReachable, excl, q, &qT); free(wb); } }
	while (qH < qT) {
		uint32_t co = q[qH++]; unsigned char *b2 = NULL; size_t l2 = 0;
		if (!QdfLoadObjectBytes(pParams, co, &b2, &l2) || !b2) continue;
		if (co < maxObj && st->pPageIsSelected[co]) { size_t wl = 0; unsigned char *wb = QdfRewriteDictObject(co, b2, l2, 0, st->rootPagesObj, &st->pAttrsByObj[co], &wl); free(b2); if (wb) { QdfScanReferences(wb, wl, maxObj, st->pReachable, excl, q, &qT); free(wb); } }
		else { QdfScanReferences(b2, l2, maxObj, st->pReachable, excl, q, &qT); free(b2); }
	}
	free(excl); free(q); return 1;
}
