#ifndef GBA_NAMES_H
#define GBA_NAMES_H

#include <string.h>

static inline void gba_file_parts(const unsigned char *hdr, char title[24], char code[8])
{
	int n = 0;
	while (n < 12 && hdr[0xA0 + n]) n++;
	while (n && hdr[0xA0 + n - 1] == ' ') n--;
	for (int i = 0; i < n; i++) {
		unsigned char c = hdr[0xA0 + i];
		title[i] = c < 32 || c > 126 || strchr("\\/:*?\"<>|", c) ? '_' : (char)c;
	}
	title[n] = 0;
	n = 0;
	for (int field = 0; field < 2; field++) {
		int start = field ? 0xB0 : 0xAC, len = field ? 2 : 4;
		for (int i = 0; i < len && hdr[start + i]; i++) {
			unsigned char c = hdr[start + i];
			code[n++] = c < 32 || c > 126 ? '_' : (char)c;
		}
	}
	code[n] = 0;
}

#endif
