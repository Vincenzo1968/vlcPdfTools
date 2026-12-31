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

#ifndef VLC_IMAGES_INCLUDED
#define VLC_IMAGES_INCLUDED

#include "vlcpdf_Internal.h"
#include "vlc_Scanner.h"

int ExtractPdfImages(Params *pParams,
					 const char *pszFileName,
					 vlcpdf_ImageFormat format,
					 vlcpdf_ImageCallback cb,
					 void *user_data);

int vlc_OnImageXObjectDo(Params *pParams, int objNum, int pageNumber);

#endif /* VLC_IMAGES_INCLUDED */
