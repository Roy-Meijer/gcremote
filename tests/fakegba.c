/* Fake GBA on the link cable for the Linux build. In the run dir: "gba.link" = a GBA without
 * cartridge, "gba.rom" = a GBA with this cartridge, "gba.sav" = its save. Dumps run at 1 MB/s;
 * every cable action is logged to gba.log. */
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "../source/gbalink.h"

static FILE *dump;

static void note(const char *what)
{
	FILE *f = fopen("gba.log", "a");
	if (f) { fprintf(f, "%s\n", what); fclose(f); }
}

static long fsize(const char *n)
{
	struct stat st;
	return stat(n, &st) ? -1 : st.st_size;
}

int gbal_find(void)
{
	return fsize("gba.rom") >= 0 || fsize("gba.link") >= 0 ? 1 : -1;
}

int gbal_info(int chn, u8 *hdr, s32 *romsize, u32 *savesize)
{
	long n = fsize("gba.rom"), s = fsize("gba.sav");
	*savesize = s > 0 ? s : 0;
	if (n < 0xC0) { *romsize = -1; return 1; }
	FILE *f = fopen("gba.rom", "rb");
	if (!f || fread(hdr, 1, 0xC0, f) != 0xC0) { if (f) fclose(f); return -1; }
	fclose(f);
	*romsize = n;
	return 0;
}

static int same(const u8 *hdr, u32 *save)
{
	u8 now[0xC0];
	s32 rom;
	int r = gbal_info(1, now, &rom, save);
	return r ? r : memcmp(now, hdr, 0xC0) ? 1 : 0;
}

int gbal_dump_begin(int chn, const u8 *hdr)
{
	u32 save;
	int r = same(hdr, &save);
	if (r) return r;
	if (dump) fclose(dump);
	dump = fopen("gba.rom", "rb");
	note("dump");
	return dump ? 0 : -1;
}

int gbal_dump_next(int chn, u8 *buf, u32 n)
{
	usleep(n);                                   /* about 1 MB/s */
	return dump && fread(buf, 1, n, dump) == n ? 0 : -1;
}

int gbal_save_read(int chn, const u8 *hdr, u8 *buf, u32 size)
{
	u32 save;
	int r = same(hdr, &save);
	if (r || save != size) return r ? r : 1;
	FILE *f = fopen("gba.sav", "rb");
	r = f && fread(buf, 1, size, f) == size ? 0 : -1;
	if (f) fclose(f);
	note("save read");
	return r;
}

int gbal_save_write(int chn, const u8 *hdr, const u8 *buf, u32 size)
{
	u32 save;
	int r = same(hdr, &save);
	if (r || save != size) return r ? r : 1;
	static u8 zero[0x20000];
	FILE *f = fopen("gba.sav", "wb");
	r = f && fwrite(buf ? buf : zero, 1, size, f) == size ? 0 : -1;
	if (f) fclose(f);
	note(buf ? "save write" : "save clear");
	return r;
}

int gbal_bios(int chn, u8 *buf)
{
	for (int i = 0; i < 0x4000; i++) buf[i] = (u8)(i * 7);
	note("bios");
	return 0;
}

/* no Game Boy Player in the Linux build */
#include "../source/gbplink.h"
char gbpl_note[96];
int gbpl_find(void) { return -1; }
int gbpl_info(u8 *hdr, s32 *romsize, u32 *savesize) { return -1; }
int gbpl_dump_begin(const u8 *hdr) { return -1; }
int gbpl_dump_next(u8 *buf, u32 n) { return -1; }
int gbpl_save_read(const u8 *hdr, u8 *buf, u32 size) { return -1; }
int gbpl_save_write(const u8 *hdr, const u8 *buf, u32 size) { return -1; }
int gbpl_bios(u8 *buf) { return -1; }
void gbp_dma(int write, u32 reg, u8 *buf) { memset(buf, 0, 32); }
void gbpl_stop(void) {}
void gbpl_mode(int mode) { (void)mode; }
int gbpl_gb_collect(u32 ms, gbpl_gb_t *st) { (void)ms; memset(st, 0, sizeof(*st)); return 0; }
int gbpl_gb_parts(u8 **rom, u8 **save, u8 **got) { *rom = *save = *got = NULL; return -1; }
void gbpl_gb_forget(void) {}
u32 gbpl_gb_save_got(u32 *of) { *of = 0; return 0; }
void gbpl_gb_want_rom(int on) { (void)on; }
int gbpl_gb_rom_get(u32 off, u8 *dst, u32 len) { (void)off; (void)dst; (void)len; return -1; }
