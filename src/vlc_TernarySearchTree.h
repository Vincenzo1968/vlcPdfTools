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

#ifndef MY_TERNARY_SEARCH_TREE_INCLUDED
#define MY_TERNARY_SEARCH_TREE_INCLUDED

#ifdef __cplusplus
#define BEGIN_C_DECLS \
	extern "C"        \
	{
#define END_C_DECLS }
#else
#define BEGIN_C_DECLS
#define END_C_DECLS
#endif

#define BUFFER_SIZE 4096

#include <stdint.h>

typedef struct _tdata
{
	wchar_t *key;
	uint8_t *data;
	uint32_t dataSize;
} tdata_t;

typedef struct tnode
{
	wchar_t splitchar;
	// tdata t *pData;
	struct tnode *lokid;
	struct tnode *eqkid;
	struct tnode *hikid;
} tnode_t;

typedef struct _TernarySearchTree
{
	tnode_t *pRoot;
} TernarySearchTree_t;

BEGIN_C_DECLS

typedef int (*pfnOnTraverseTst)(const wchar_t *key, void *data, uint32_t dataSize);

void tstInit(TernarySearchTree_t *pTree);

tnode_t *tstInsertRecursive(tnode_t *p, const wchar_t *s, const void *pData, uint32_t dataSize, wchar_t *pReserved);

int tstSearchRecursive(tnode_t *p, const wchar_t *s, void *pData, uint32_t *dataSize);

uint32_t tstPartialMatchSearchRecursive(tnode_t *p, const wchar_t *s, pfnOnTraverseTst OnTraverse, uint32_t count);

uint32_t tstNearNeighborSearchRecursive(tnode_t *p, const wchar_t *s, int d, pfnOnTraverseTst OnTraverse, uint32_t count);

void tstFreeRecursive(TernarySearchTree_t *pTree, tnode_t *p);

uint32_t tstTraverseRecursive(tnode_t *p, pfnOnTraverseTst OnTraverse, uint32_t count);

uint32_t tstTraverseDescRecursive(tnode_t *p, pfnOnTraverseTst OnTraverse, uint32_t count);

int tstDeleteKey(TernarySearchTree_t *pTree, const wchar_t *s);

tnode_t *tstPrefixSearchRoot(tnode_t *p, const wchar_t *s);

uint32_t tstPrefixSearch(tnode_t *p, const wchar_t *s, pfnOnTraverseTst OnTraverse);

// Enumeration of the words contained in the tree (keys are not stored in the nodes; they are
// reconstructed while traversing the tree). The callback receives the complete word; a return value != 0 stops the process.
// Words are yielded in ascending order. Words longer than TST_ENUM_MAX_WORD are ignored.
#define TST_ENUM_MAX_WORD 4096
typedef int (*pfnOnTstWord)(const wchar_t *word, void *user);

// All the words in the tree. Returns the non-zero value that interrupted the enumeration, or 0 if completed (or in the event of a memory error).
typedef int (*pfnOnTstWordCount)(const wchar_t *word, uint32_t count, void *user);

// Returns the occurrence count of 's' in the tree (0 if not found).
uint32_t tstGetWordCount(tnode_t *p, const wchar_t *s);

// All the words in the tree with their occurrence count.
int tstEnumWordsWithCount(tnode_t *p, pfnOnTstWordCount OnWord, void *user);

int tstEnumWords(tnode_t *p, pfnOnTstWord OnWord, void *user);

// Only words that begin with 'prefix' (including the word equal to the prefix itself). 'prefix' is non-empty.
int tstEnumPrefixWords(tnode_t *p, const wchar_t *prefix, pfnOnTstWord OnWord, void *user);

END_C_DECLS

#endif // MY_TERNARY_SEARCH_TREE_INCLUDED
