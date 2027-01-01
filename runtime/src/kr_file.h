/* File paths supplied by SDL and by the disc reader. Also used by builds without SDL.
 * SPDX-License-Identifier: Apache-2.0 (with the project's AI Attribution Addendum)
 */
#ifndef KR_FILE_H
#define KR_FILE_H

#include <stdio.h>
#ifdef _WIN32
#include <errno.h>
#include <stdint.h>
#include <wchar.h>
#endif

/* Paths are UTF-8. Windows' fopen takes the local code page, so it goes through _wfopen. */
static inline FILE *kr_open_utf8(const char *path, const char *mode) {
#ifdef _WIN32
    wchar_t wide[4096], wmode[8];
    size_t n = 0;
    for (const unsigned char *s = (const unsigned char *)path; *s; ) {
        uint32_t cp;
        int more;
        if (*s < 0x80) { cp = *s; more = 0; }
        else if ((*s & 0xE0) == 0xC0) { cp = *s & 0x1Fu; more = 1; }
        else if ((*s & 0xF0) == 0xE0) { cp = *s & 0x0Fu; more = 2; }
        else if ((*s & 0xF8) == 0xF0) { cp = *s & 0x07u; more = 3; }
        else goto invalid;
        s++;
        for (int i = 0; i < more; i++, s++) {
            if ((*s & 0xC0) != 0x80) goto invalid;
            cp = cp << 6 | (*s & 0x3Fu);
        }
        if ((more == 1 && cp < 0x80u) || (more == 2 && cp < 0x800u) || (more == 3 && cp < 0x10000u) ||
            (cp >= 0xD800u && cp <= 0xDFFFu) || cp > 0x10FFFFu) goto invalid;
        if (cp >= 0x10000u) {
            if (n + 2 >= sizeof wide / sizeof wide[0]) goto too_long;
            cp -= 0x10000u;
            wide[n++] = (wchar_t)(0xD800u | cp >> 10);
            wide[n++] = (wchar_t)(0xDC00u | (cp & 0x3FFu));
        } else {
            if (n + 1 >= sizeof wide / sizeof wide[0]) goto too_long;
            wide[n++] = (wchar_t)cp;
        }
    }
    wide[n] = 0;
    for (n = 0; mode[n] && n + 1 < sizeof wmode / sizeof wmode[0]; n++) wmode[n] = (wchar_t)mode[n];
    if (mode[n]) goto invalid;
    wmode[n] = 0;
    return _wfopen(wide, wmode);
invalid:
    errno = EINVAL;
    return NULL;
too_long:
    errno = ENAMETOOLONG;
    return NULL;
#else
    return fopen(path, mode);
#endif
}

#endif
