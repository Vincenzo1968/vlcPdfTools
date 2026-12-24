// Copyright (C) 2026 Vincenzo Lo Cicero
// Author: Vincenzo Lo Cicero (vincenzolocicero68@gmail.com)
// License: GPL-3.0-or-later

#ifndef VLC_PDF_EXTRAS_INCLUDED
#define VLC_PDF_EXTRAS_INCLUDED

#include "vlcpdf_Internal.h"
#include "vlc_Scanner.h"

int vlc_GetOutlineImpl(Params *pParams, const char *pszFileName, vlcpdf_OutlineCallback cb, void *user_data);
int vlc_ExtractAnnotationsImpl(Params *pParams, const char *pszFileName, vlcpdf_AnnotationCallback cb, void *user_data);
int vlc_ExtractAttachmentsImpl(Params *pParams, const char *pszFileName, int32_t include_data, vlcpdf_AttachmentCallback cb, void *user_data);

#endif // VLC_PDF_EXTRAS_INCLUDED
