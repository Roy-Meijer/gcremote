/* logfmt.c - sizes, speeds, times, hex and cartridge names for the log, the replies and the TV (see logfmt.h). Plain C, also built for the host tests. */
#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include "logfmt.h"

/* value / 1024^k with one decimal only when it is not whole; unit picked so the number stays below 1024 */
static char *scaled(char out[24], unsigned long long v, const char *suffix)
{
	static const char *const unit[] = { "bytes", "KB", "MB", "GB" };
	if (v < 1024) { snprintf(out, 24, "%llu %s%s", v, unit[0], suffix); return out; }
	int k = 1;
	unsigned long long div = 1024;
	while (k < 3 && v >= div * 1024) { div *= 1024; k++; }
	unsigned long long tenths = (v * 10 + div / 2) / div;                 /* rounded to 0.1 */
	if (tenths >= 10240 && k < 3) { tenths = (tenths + 512) / 1024; k++; } /* 1023.96 KB is shown as 1 MB */
	if (tenths % 10) snprintf(out, 24, "%llu.%llu %s%s", tenths / 10, tenths % 10, unit[k], suffix);
	else snprintf(out, 24, "%llu %s%s", tenths / 10, unit[k], suffix);
	return out;
}

char *fmt_size(char out[24], unsigned long long bytes) { return scaled(out, bytes, ""); }

char *fmt_speed(char out[24], unsigned long long bytes, unsigned ms)
{
	if (!ms) ms = 1;
	return scaled(out, bytes * 1000ULL / ms, "/s");
}

char *fmt_time(char out[24], unsigned ms)
{
	unsigned s = ms / 1000;
	if (ms < 1000) snprintf(out, 24, "%u ms", ms);
	else if (s < 60) snprintf(out, 24, "%u s", s);
	else if (s < 3600) {
		if (s % 60) snprintf(out, 24, "%u min %u s", s / 60, s % 60);
		else snprintf(out, 24, "%u min", s / 60);
	} else {
		unsigned m = (s % 3600) / 60;
		if (m) snprintf(out, 24, "%u h %u min", s / 3600, m);
		else snprintf(out, 24, "%u h", s / 3600);
	}
	return out;
}

void fmt_log_stamp(char out[LOG_STAMP_LEN + 1], time_t when)
{
	if (when < 0) { memcpy(out, "--:--:-- ", LOG_STAMP_LEN + 1); return; }
	unsigned s = (unsigned)(when % 86400);
	snprintf(out, LOG_STAMP_LEN + 1, "%02u:%02u:%02u ", s / 3600, s / 60 % 60, s % 60);
}

char *fmt_hex(char out[12], unsigned v, int digits)
{
	if (digits < 1) digits = 1;
	if (digits > 8) digits = 8;
	snprintf(out, 12, "0x%0*X", digits, v);
	return out;
}

/* A character that may not be in a file name (or is not printable ASCII) becomes '_'. */
static char safe(unsigned char c, int in_title)
{
	if (c < 0x20 || c > 0x7E) return '_';
	if (in_title && strchr("\\/:*?\"<>|", c)) return '_';
	return (char)c;
}

/* title (trimmed, no characters a file name may not hold) and game code of a cartridge: GBA code plus maker (6 characters), Game Boy colour game code (4), else none */
void cart_parts(const unsigned char *hdr, int gb, char title[24], char code[8])
{
	int n = 0;
	code[0] = 0;
	if (gb) {
		/* hdr starts at $0100: title $0134, a later colour game has a 4 character game code at $013F and a shorter title */
		int cgb = hdr[0x43] & 0x80, tlen = 0x44;
		if (cgb && isalnum(hdr[0x3F]) && isalnum(hdr[0x40]) && isalnum(hdr[0x41]) && isalnum(hdr[0x42])) {
			memcpy(code, hdr + 0x3F, 4);
			code[4] = 0;
			tlen = 0x3F;
		}
		for (int i = 0x34; i < tlen && hdr[i] >= 0x20 && hdr[i] < 0x7F; i++) title[n++] = safe(hdr[i], 1);
		while (n && title[n - 1] == ' ') n--;
		title[n] = 0;
	} else {
		memcpy(title, hdr + 0xA0, 12);
		title[12] = 0;
		n = (int)strlen(title);
		while (n && title[n - 1] == ' ') title[--n] = 0;
		for (char *p = title; *p; p++) *p = safe((unsigned char)*p, 1);
		snprintf(code, 8, "%.4s%.2s", (const char *)hdr + 0xAC, (const char *)hdr + 0xB0);
		for (char *p = code; *p; p++) *p = safe((unsigned char)*p, 0);
	}
}

char *cart_name(char out[48], const unsigned char *hdr, int gb)
{
	char title[24], code[8];
	cart_parts(hdr, gb, title, code);
	if (code[0]) snprintf(out, 48, "%s [%s]", title[0] ? title : gb ? "Game Boy" : "GBA", code);
	else snprintf(out, 48, "%s", title[0] ? title : "Game Boy");
	return out;
}
