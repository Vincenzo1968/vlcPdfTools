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

#ifndef VLC_LOCALE_INDEPENDENT_H
#define VLC_LOCALE_INDEPENDENT_H

// Character classification, case mapping and number parsing that do not depend
// on the locale of the host program. The wctype.h functions and atof()/strtod()
// change behavior with LC_CTYPE and LC_NUMERIC: in the "C" locale non-ASCII
// letters have no case, and with a comma decimal separator "0.5" reads as 0.
// The library never calls setlocale(), so it must not rely on it.

#include <stdint.h>

int vlc_iswalpha(uint32_t c);
int vlc_iswalnum(uint32_t c);
int vlc_iswlower(uint32_t c);
int vlc_iswupper(uint32_t c);
int vlc_iswspace(uint32_t c);
uint32_t vlc_towlower(uint32_t c);
uint32_t vlc_towupper(uint32_t c);

// Like strtod() with a '.' decimal separator (decimal notation only).
double vlc_strtod(const char *s, char **endptr);
double vlc_atof(const char *s);

#endif
