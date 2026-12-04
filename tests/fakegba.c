/* Fake GBA on the link cable for the Linux build. In the run dir: "gba.link" = a GBA without
 * cartridge, "gba.rom" = a GBA with this cartridge, "gba.sav" = its save. Dumps run at 1 MB/s;
 * every cable action is logged to gba.log. */
#include <stdio.h>
#include <stdlib.h>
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

/* "<prefix>.failwrite" holds how many of the next writes fail half way (the first half of the data is on the
 * cartridge, the rest is rubbish); GCREMOTE_TEST_WRITE_MS makes every write take that long (and the
 * data arrives at the end, so a write cut short leaves the old save) */
static int fail_this_write(const char *file)
{
	long left = 0;
	FILE *c = fopen(file, "r");
	if (c) { if (fscanf(c, "%ld", &left) != 1) left = 0; fclose(c); }
	if (left <= 0) return 0;
	c = fopen(file, "w");
	if (c) { fprintf(c, "%ld\n", left - 1); fclose(c); }
	return 1;
}

static void slow_write(void)
{
	if (getenv("GCREMOTE_TEST_WRITE_MS")) usleep(atoi(getenv("GCREMOTE_TEST_WRITE_MS")) * 1000);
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
	slow_write();
	int fail = fail_this_write("gba.failwrite");
	static u8 tmp[0x20000];
	memcpy(tmp, buf ? buf : zero, size);
	if (fail) memset(tmp + size / 2, 0xAA, size - size / 2);      /* the first half arrived, the rest is rubbish */
	long bad = 0;                                                  /* "gba.corrupt": how many of the next writes report success but come out wrong */
	FILE *cc = fopen("gba.corrupt", "r");
	if (cc) { if (fscanf(cc, "%ld", &bad) != 1) bad = 0; fclose(cc); }
	if (bad > 0) {
		tmp[0] ^= 0xFF;
		cc = fopen("gba.corrupt", "w");
		if (cc) { fprintf(cc, "%ld\n", bad - 1); fclose(cc); }
	}
	FILE *f = fopen("gba.sav", "wb");
	r = f && fwrite(tmp, 1, size, f) == size ? 0 : -1;
	if (f) fclose(f);
	if (fail) r = -1;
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
int gbpl_info(u8 *hdr, s32 *romsize, u32 *savesize) { return -1; }
int gbpl_dump_begin(const u8 *hdr) { return -1; }
int gbpl_dump_next(u8 *buf, u32 n) { return -1; }
int gbpl_save_read(const u8 *hdr, u8 *buf, u32 size) { return -1; }
int gbpl_save_write(const u8 *hdr, const u8 *buf, u32 size) { return -1; }
int gbpl_bios(u8 *buf) { return -1; }
void gbp_dma(int write, u32 reg, u8 *buf) { memset(buf, 0, 32); }
void gbpl_stop(void) {}
void gbpl_mode(int mode) { (void)mode; }
void gbpl_gb_forget(void) {}
void gbpl_gb_want_rom(int on) { (void)on; }
int gbpl_gb_rom_get(u32 off, u8 *dst, u32 len) { (void)off; (void)dst; (void)len; return -1; }

/* A fake Game Boy cartridge in the Player: "gb.rom" (its header at $0100) and "gb.sav" in the run dir.
 * "gb.corrupt" holds how many of the next writes come out wrong (one byte flipped). Every action goes to gba.log. */
static u8 gb_save[0x20000];
static u32 gb_savesize;

static long gb_load(void)
{
	long n = fsize("gb.rom"), s = fsize("gb.sav");
	if (n < 0x150) return -1;
	gb_savesize = s > 0 && s <= (long)sizeof(gb_save) ? (u32)s : 0;
	FILE *f = fopen("gb.sav", "rb");
	if (f) { if (gb_savesize && fread(gb_save, 1, gb_savesize, f) != gb_savesize) gb_savesize = 0; fclose(f); }
	return n;
}

int gbpl_find(void) { return fsize("gb.rom") >= 0 ? 1 : -1; }

int gbpl_gb_collect(u32 ms, gbpl_gb_t *st)
{
	memset(st, 0, sizeof(*st));
	usleep(ms > 100 ? 100000 : ms * 1000);
	long n = gb_load();
	if (n < 0) return 0;
	FILE *f = fopen("gb.rom", "rb");
	if (f) { fseek(f, 0x100, SEEK_SET); if (fread(st->hdr, 1, 0x50, f) != 0x50) memset(st->hdr, 0, 0x50); fclose(f); }
	st->cart = 1;
	st->romsize = n;
	st->savesize = gb_savesize;
	st->need = st->have = 1;
	st->state = 3;
	return 0;
}

int gbpl_gb_parts(u8 **rom, u8 **save, u8 **got)
{
	static u8 g1 = 1;
	static u8 romb[1];
	gb_load();
	*rom = romb; *save = gb_save; *got = &g1;
	return 0;
}

u32 gbpl_gb_save_got(u32 *of) { *of = 1; return 1; }

int gbpl_gb_save_write(const u8 *save, u32 size)
{
	if (size != gb_savesize) return -1;
	static u8 zero[0x20000];
	static u8 tmp[0x20000];
	slow_write();
	memcpy(tmp, save ? save : zero, size);
	int fail = fail_this_write("gb.failwrite");
	if (fail) memset(tmp + size / 2, 0xAA, size - size / 2);      /* the first half arrived, the rest is rubbish */
	long left = 0;
	FILE *c = fopen("gb.corrupt", "r");
	if (c) { if (fscanf(c, "%ld", &left) != 1) left = 0; fclose(c); }
	if (left > 0) {
		tmp[0] ^= 0xFF;
		c = fopen("gb.corrupt", "w");
		if (c) { fprintf(c, "%ld\n", left - 1); fclose(c); }
	}
	FILE *f = fopen("gb.sav", "wb");
	int r = f && fwrite(tmp, 1, size, f) == size ? 0 : -1;
	if (f) fclose(f);
	note(save ? "gb save write" : "gb save clear");
	return fail ? -1 : r;
}

int gbpl_gb_save_fresh(u8 *save, u32 size)
{
	gb_load();
	if (size != gb_savesize) return -1;
	memcpy(save, gb_save, size);
	note("gb save verify");
	return 0;
}
int gbpl_gb_writable(const u8 *hdr) { return hdr[0x47] != 0xFC; }
