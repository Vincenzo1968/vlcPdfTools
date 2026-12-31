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

#ifndef MYOCTAL_INCLUDED
#define MYOCTAL_INCLUDED

#include "vlcpdf_Internal.h"

int GetOctalChar(unsigned char c1, unsigned char c2, unsigned char c3, unsigned char *pChar, int *bOctalOverflow);

#endif // MYOCTAL_INCLUDED
