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
#include <malloc.h>
#include <string.h>
#include <wchar.h>

#include "vlc_TernarySearchTree.h"

static int tstEnumRec(tnode_t *p, wchar_t *buf, size_t pos, pfnOnTstWord OnWord, void *user);

void tstInit(TernarySearchTree_t *pTree)
{
	pTree->pRoot = NULL;
}

tnode_t *tstInsertRecursive(tnode_t *p, const wchar_t *s, const void *pData, uint32_t dataSize, wchar_t *pReserved)
{
	if (NULL == p)
	{
		p = (tnode_t *)malloc(sizeof(tnode_t));
		if (NULL == p)
		{
			return NULL;
		}
		p->splitchar = *s;
		p->lokid = p->eqkid = p->hikid = NULL;
		// p->pData = NULL;
	}

	if (*s < p->splitchar)
	{
		p->lokid = tstInsertRecursive(p->lokid, s, pData, dataSize, pReserved);
	}
	else if (*s == p->splitchar)
	{
		if (0 != *s)
			p->eqkid = tstInsertRecursive(p->eqkid, ++s, pData, dataSize, pReserved);
		else
			p->eqkid = (tnode_t *)((uintptr_t)p->eqkid + 1u);
	}
	else
	{
		p->hikid = tstInsertRecursive(p->hikid, s, pData, dataSize, pReserved);
	}

	return p;
}

void tstFreeRecursive(TernarySearchTree_t *pTree, tnode_t *p)
{
	if (p)
	{
		tstFreeRecursive(pTree, p->lokid);

		if (p->splitchar)
		{
			tstFreeRecursive(pTree, p->eqkid);
		}

		tstFreeRecursive(pTree, p->hikid);

		free(p);
	}

	pTree->pRoot = NULL;
}

uint32_t tstTraverseRecursive(tnode_t *p, pfnOnTraverseTst OnTraverse, uint32_t count)
{
	if (!p)
		return count;

	count = tstTraverseRecursive(p->lokid, OnTraverse, count);

	if (p->splitchar)
	{
		count = tstTraverseRecursive(p->eqkid, OnTraverse, count);
	}
	else
	{
		count++;
		if (NULL != OnTraverse)
		{
			tdata_t *pDataStruct = (tdata_t *)p->eqkid;

			if (!p->eqkid)
				return count;

			if (!OnTraverse(pDataStruct->key, pDataStruct->data, pDataStruct->dataSize))
				return count;
		}
	}

	count = tstTraverseRecursive(p->hikid, OnTraverse, count);

	return count;
}

uint32_t tstTraverseDescRecursive(tnode_t *p, pfnOnTraverseTst OnTraverse, uint32_t count)
{
	if (!p)
		return count;

	count = tstTraverseDescRecursive(p->hikid, OnTraverse, count);

	if (p->splitchar)
	{
		count = tstTraverseDescRecursive(p->eqkid, OnTraverse, count);
	}
	else
	{
		count++;
		if (NULL != OnTraverse)
		{
			tdata_t *pDataStruct = (tdata_t *)p->eqkid;

			if (!p->eqkid)
				return count;

			if (!OnTraverse(pDataStruct->key, pDataStruct->data, pDataStruct->dataSize))
				return count;
		}
	}

	count = tstTraverseDescRecursive(p->lokid, OnTraverse, count);

	return count;
}

uint32_t tstPartialMatchSearchRecursive(tnode_t *p, const wchar_t *s, pfnOnTraverseTst OnTraverse, uint32_t count)
{
	if (!p)
		return count;

	if (*s == L'.' || *s < p->splitchar)
		count = tstPartialMatchSearchRecursive(p->lokid, s, OnTraverse, count);

	if (*s == L'.' || *s == p->splitchar)
		if (p->splitchar && *s)
			count = tstPartialMatchSearchRecursive(p->eqkid, s + 1, OnTraverse, count);

	if (*s == 0 && p->splitchar == 0)
	{
		tdata_t *pDataStruct = (tdata_t *)p->eqkid;

		count++;

		if (NULL != OnTraverse)
			if (!OnTraverse(pDataStruct->key, pDataStruct->data, pDataStruct->dataSize))
				return count;
	}

	if (*s == L'.' || *s > p->splitchar)
		count = tstPartialMatchSearchRecursive(p->hikid, s, OnTraverse, count);

	return count;
}

uint32_t tstNearNeighborSearchRecursive(tnode_t *p, const wchar_t *s, int d, pfnOnTraverseTst OnTraverse, uint32_t count)
{
	wchar_t c;
	int keylen = 0;

	if (!p || d < 0)
		return count;

	if (d > 0 || *s < p->splitchar)
		count = tstNearNeighborSearchRecursive(p->lokid, s, d, OnTraverse, count);

	if (0 == p->splitchar)
	{
		keylen = 0;
		c = s[keylen];
		while (L'\0' != c)
		{
			keylen++;
			c = s[keylen];
		}

		if (keylen <= d)
		{
			tdata_t *pDataStruct = (tdata_t *)p->eqkid;

			count++;

			if (NULL != OnTraverse)
				if (!OnTraverse(pDataStruct->key, pDataStruct->data, pDataStruct->dataSize))
					return count;
		}
	}
	else
	{
		count = tstNearNeighborSearchRecursive(p->eqkid, *s ? s + 1 : s, (*s == p->splitchar) ? d : d - 1, OnTraverse, count);
	}

	if (d > 0 || *s > p->splitchar)
		count = tstNearNeighborSearchRecursive(p->hikid, s, d, OnTraverse, count);

	return count;
}

tnode_t *tstPrefixSearchRoot(tnode_t *p, const wchar_t *s)
{
	if (!p)
		return NULL;

	if (*s < p->splitchar)
	{
		return tstPrefixSearchRoot(p->lokid, s);
	}
	else if (*s > p->splitchar)
	{
		return tstPrefixSearchRoot(p->hikid, s);
	}
	else
	{
		if (0 == *s)
		{
			return p;
		}
		return tstPrefixSearchRoot(p->eqkid, ++s);
	}
}

uint32_t tstPrefixSearch(tnode_t *p, const wchar_t *s, pfnOnTraverseTst OnTraverse)
{
	tnode_t *pPrefix = NULL;

	pPrefix = tstPrefixSearchRoot(p, s);
	if (NULL != pPrefix)
	{
		return tstTraverseRecursive(pPrefix, OnTraverse, 0);
	}
	else
	{
		return 0;
	}
}

static int tstEnumRec(tnode_t *p, wchar_t *buf, size_t pos, pfnOnTstWord OnWord, void *user)
{
	int r;

	if (!p)
		return 0;

	if ((r = tstEnumRec(p->lokid, buf, pos, OnWord, user)) != 0)
		return r;

	if (0 == p->splitchar)
	{
		buf[pos] = L'\0';
		if ((r = OnWord(buf, user)) != 0)
			return r;
	}
	else if (pos + 1 < TST_ENUM_MAX_WORD)
	{
		buf[pos] = p->splitchar;
		if ((r = tstEnumRec(p->eqkid, buf, pos + 1, OnWord, user)) != 0)
			return r;
	}

	return tstEnumRec(p->hikid, buf, pos, OnWord, user);
}

uint32_t tstGetWordCount(tnode_t *p, const wchar_t *s)
{
	if (NULL == p || NULL == s)
		return 0;

	while (NULL != p)
	{
		if (*s < p->splitchar)
		{
			p = p->lokid;
		}
		else if (*s > p->splitchar)
		{
			p = p->hikid;
		}
		else
		{
			if (L'\0' == *s)
				return (uint32_t)(uintptr_t)p->eqkid;
			s++;
			p = p->eqkid;
		}
	}
	return 0;
}

static int tstEnumCountRec(tnode_t *p, wchar_t *buf, size_t pos, pfnOnTstWordCount OnWord, void *user)
{
	int r;

	if (NULL == p)
		return 0;

	if ((r = tstEnumCountRec(p->lokid, buf, pos, OnWord, user)) != 0)
		return r;

	if (0 == p->splitchar)
	{
		buf[pos] = L'\0';
		if ((r = OnWord(buf, (uint32_t)(uintptr_t)p->eqkid, user)) != 0)
			return r;
	}
	else if (pos + 1 < TST_ENUM_MAX_WORD)
	{
		buf[pos] = p->splitchar;
		if ((r = tstEnumCountRec(p->eqkid, buf, pos + 1, OnWord, user)) != 0)
			return r;
	}

	return tstEnumCountRec(p->hikid, buf, pos, OnWord, user);
}

int tstEnumWordsWithCount(tnode_t *p, pfnOnTstWordCount OnWord, void *user)
{
	wchar_t *buf;
	int r;

	if (NULL == p || NULL == OnWord)
		return 0;

	buf = (wchar_t *)malloc((TST_ENUM_MAX_WORD + 1) * sizeof(wchar_t));
	if (NULL == buf)
		return 0;

	r = tstEnumCountRec(p, buf, 0, OnWord, user);

	free(buf);
	return r;
}

int tstEnumWords(tnode_t *p, pfnOnTstWord OnWord, void *user)
{
	wchar_t *buf;
	int r;

	if (!p || !OnWord)
		return 0;

	buf = (wchar_t *)malloc((TST_ENUM_MAX_WORD + 1) * sizeof(wchar_t));
	if (!buf)
		return 0;

	r = tstEnumRec(p, buf, 0, OnWord, user);

	free(buf);
	return r;
}

int tstEnumPrefixWords(tnode_t *p, const wchar_t *prefix, pfnOnTstWord OnWord, void *user)
{
	wchar_t *buf;
	size_t n, i = 0;
	int r;

	if (!p || !prefix || !OnWord)
		return 0;

	n = wcslen(prefix);
	if (0 == n || n >= TST_ENUM_MAX_WORD)
		return 0;

	// It descends along the prefix to the node of its last character.
	while (p)
	{
		if (prefix[i] < p->splitchar)
			p = p->lokid;
		else if (prefix[i] > p->splitchar)
			p = p->hikid;
		else
		{
			if (++i == n)
				break;
			p = p->eqkid;
		}
	}

	if (!p)
		return 0;

	buf = (wchar_t *)malloc((TST_ENUM_MAX_WORD + 1) * sizeof(wchar_t));
	if (!buf)
		return 0;

	wmemcpy(buf, prefix, n);

	// Words = prefix + (eqkid subtree of the last character).
	r = tstEnumRec(p->eqkid, buf, n, OnWord, user);

	free(buf);
	return r;
}

int tstSearchRecursive(tnode_t *p, const wchar_t *s, void *pData, uint32_t *dataSize)
{
	if (!p)
		return 0;

	if (*s < p->splitchar)
	{
		return tstSearchRecursive(p->lokid, s, pData, dataSize);
	}
	else if (*s > p->splitchar)
	{
		return tstSearchRecursive(p->hikid, s, pData, dataSize);
	}
	else
	{
		if (*s == 0)
		{
			if (NULL != pData)
			{
				tdata_t *pDataStruct = (tdata_t *)p->eqkid;
				memcpy(pData, pDataStruct->data, pDataStruct->dataSize);
				*dataSize = pDataStruct->dataSize;
			}
			return 1;
		}
		return tstSearchRecursive(p->eqkid, ++s, pData, dataSize);
	}
}

void tst_cleanup(tnode_t *p)
{
	if (p)
	{
		tst_cleanup(p->lokid);

		if (p->splitchar)
			tst_cleanup(p->eqkid);

		tst_cleanup(p->hikid);

		free(p);
	}
}

int tstDeleteKey(TernarySearchTree_t *pTree, const wchar_t *s)
{
	tnode_t *p = pTree->pRoot;
	tnode_t *last_p = p;
	const wchar_t *last_s = s;

	tdata_t *pDataStruct = NULL;

	if (!s)
	{
		return 0;
	}

	while (p)
	{
		if (*s == p->splitchar)
		{
			if (*s++ == 0)
			{
				pDataStruct = (tdata_t *)p->eqkid;
				break;
			}
			p = p->eqkid;
		}
		else
		{
			last_s = s;
			if (*s < p->splitchar)
				p = p->lokid;
			else
				p = p->hikid;
			if (p->lokid || p->hikid)
			{
				last_p = p;
			}
		}
	}

	if (last_p && p) // the node holds common prefix
	{
		if (last_p->splitchar == *last_s)
		{
			if (last_p->eqkid)
			{
				if (last_p->eqkid->hikid)
				{
					tnode_t *tt = last_p->eqkid;
					last_p->eqkid = last_p->eqkid->hikid;
					free(tt);
				}
				else
				{
					tst_cleanup(last_p->eqkid);
					last_p->eqkid = NULL;
				}
			}
		}
		else if (last_p->hikid)
		{
			if (last_p->hikid->splitchar == *last_s)
			{
				tst_cleanup(last_p->hikid);
				last_p->hikid = NULL;
			}
			else if ((last_p->lokid) && (last_p->lokid->splitchar == *last_s))
			{
				tst_cleanup(last_p->lokid);
				last_p->lokid = NULL;
			}
			else if (last_p->eqkid)
			{
				goto eqkid;
			}
		}
		else if (last_p->lokid)
		{
			if (last_p->lokid->splitchar == *last_s)
			{
				tst_cleanup(last_p->lokid);
				last_p->lokid = NULL;
			}
		}
		else if (last_p->eqkid)
		{
			tnode_t *tt;
		eqkid:
			tt = last_p->eqkid;
			if (tt->splitchar == 0)
			{
				if (tt->hikid && tt->hikid->splitchar == *last_s)
				{
					tst_cleanup(tt->hikid);
					tt->hikid = NULL;
				}
			}
		}
	}

	if (NULL != pDataStruct)
	{
		if (NULL != pDataStruct->key)
			free(pDataStruct->key);
		pDataStruct->key = NULL;

		if (NULL != pDataStruct->data)
			free(pDataStruct->data);
		pDataStruct->data = NULL;

		free(pDataStruct);
		pDataStruct = NULL;
	}

	return 1;
}
