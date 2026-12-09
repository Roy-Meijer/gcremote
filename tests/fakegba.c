/* Fake GBA on the link cable for the Linux build. In the run dir: "gba.link" = a GBA without
 * cartridge, "gba.rom" = a GBA with this cartridge, "gba.sav" = its save. Dumps run at 1 MB/s;
 * every cable action is logged to gba.log.
 * The cartridge slot is watched like the payload does (gba/watch.h, the same rules): a thread checks gba.rom every
 * GCREMOTE_TEST_GBA_TICK_MS (default 150, the real one is about 1000) with two header reads, a cartridge is reported
 * (gbal_info) only after two stable valid checks in a row and a "measuring" time of GCREMOTE_TEST_GBA_MEASURE_MS
 * (default 50; gbal_info says 2 meanwhile), and going away is noticed the same way. gba.log gets "cart reading",
 * "cart found", "cart removed" and "cart bounce" (a candidate that vanished before it was reported).
 * "gba.bounce": one character per header read while gba.rom exists, '1' = the read is right, '0' = it gives garbage
 * (a cartridge that is being pushed in); the characters are used up, then reads are right again.
 * "gba.flaky": a number; that many of the next ROM part reads fail their checks (-2, as a lost word would), each is
 * logged as "read flaky <offset>".
 * GCREMOTE_TEST_GBA_SLOW: ROM parts are read that many times slower (a read that is still running when the test acts). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <sys/stat.h>
#include <unistd.h>
#include "../source/gbalink.h"
#include "../gba/watch.h"
#include "../source/gbpsio.h"        /* SAVE_SIZE_UNCLEAR */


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

static pthread_mutex_t wm = PTHREAD_MUTEX_INITIALIZER;
static watch_t w;
static s32 w_rom = -1;
static int w_started;

static int env_ms(const char *name, int def) { return getenv(name) ? atoi(getenv(name)) : def; }

/* one read of the cartridge header; no cartridge: the bus reads as zeros */
static void cart_read(u8 *hdr)
{
	memset(hdr, 0, WATCH_LEN);
	FILE *f = fopen("gba.rom", "rb");
	if (!f) return;
	if (fread(hdr, 1, WATCH_LEN, f) != WATCH_LEN) memset(hdr, 0, WATCH_LEN);
	fclose(f);
	FILE *b = fopen("gba.bounce", "r");
	if (!b) return;
	char pat[256];
	size_t n = fread(pat, 1, sizeof(pat) - 1, b);
	fclose(b);
	if (!n) { remove("gba.bounce"); return; }
	pat[n] = 0;
	if (pat[0] == '0') for (int i = 0; i < WATCH_LEN; i++) hdr[i] ^= 0x5A;     /* garbage */
	if (n > 1) { b = fopen("gba.bounce", "w"); if (b) { fputs(pat + 1, b); fclose(b); } }
	else remove("gba.bounce");
}

static void cart_pair(u8 *a, u8 *b) { cart_read(a); usleep(16000); cart_read(b); }

static void *watch_thread(void *arg)
{
	for (;;) {
		usleep(env_ms("GCREMOTE_TEST_GBA_TICK_MS", 150) * 1000);
		u8 a[WATCH_LEN], b[WATCH_LEN];
		int present = fsize("gba.rom") >= 0 || fsize("gba.link") >= 0;
		pthread_mutex_lock(&wm);
		if (!present) { watch_init(&w); w_rom = -1; pthread_mutex_unlock(&wm); continue; }     /* a GBA that is off has no payload */
		pthread_mutex_unlock(&wm);
		cart_pair(a, b);
		pthread_mutex_lock(&wm);
		int ev = watch_tick(&w, a, b);
		if (ev == WE_BOUNCE) note("cart bounce");
		else if (ev == WE_REMOVED) note("cart removed");
		else if (ev == WE_READING) {
			note("cart reading");
			pthread_mutex_unlock(&wm);
			usleep(env_ms("GCREMOTE_TEST_GBA_MEASURE_MS", 50) * 1000);               /* measuring the size and the save type */
			long n = fsize("gba.rom");
			cart_pair(a, b);
			pthread_mutex_lock(&wm);
			int ok = n >= WATCH_LEN && watch_stable(a, b) && !memcmp(a, w.cand, WATCH_LEN);
			w_rom = n;
			watch_found(&w, ok);
			if (w.state == WS_FOUND) note("cart found");
		}
		pthread_mutex_unlock(&wm);
	}
	return NULL;
}

int gbal_find(int *seen)
{
	*seen = -1;
	if (fsize("gba.rom") < 0 && fsize("gba.link") < 0) return -1;
	*seen = 1;
	if (!w_started) {
		w_started = 1;
		/* a cartridge that is in when the link starts has been seen long ago (the debounce is the watch thread's job for a later one) */
		u8 a[WATCH_LEN];
		cart_read(a);
		long n = fsize("gba.rom");
		if (n >= WATCH_LEN && watch_header_ok(a)) { memcpy(w.cand, a, WATCH_LEN); memcpy(w.hdr, a, WATCH_LEN); w.state = WS_FOUND; w_rom = n; }
		pthread_t t;
		pthread_create(&t, NULL, watch_thread, NULL);
		pthread_detach(t);
	}
	return 1;
}

int gbal_info(int chn, u8 *hdr, s32 *romsize, u32 *savesize)
{
	long s = fsize("gba.sav");
	*savesize = s > 0 ? s : 0;
	if (fsize("gba.unclear") >= 0) {                     /* an EEPROM whose data does not show its size: 512 bytes until gbal_save_size names it ("gba.eepsize") */
		long e = 0;
		FILE *u = fopen("gba.eepsize", "r");
		if (u) { if (fscanf(u, "%ld", &e) != 1) e = 0; fclose(u); }
		*savesize = (u32)(e ? e : 0x200) | SAVE_SIZE_UNCLEAR;
	}
	*romsize = -1;
	pthread_mutex_lock(&wm);
	if (w.state == WS_READING) { pthread_mutex_unlock(&wm); return 2; }
	if (w.state != WS_FOUND) { pthread_mutex_unlock(&wm); return 1; }
	u8 a[WATCH_LEN], b[WATCH_LEN];
	cart_pair(a, b);
	int v = watch_verify(&w, a, b);                      /* a read right now must still match the reported cartridge */
	if (v < 0) note("cart removed");
	if (v <= 0) { pthread_mutex_unlock(&wm); return 1; }
	memcpy(hdr, a, WATCH_LEN);
	*romsize = w_rom;
	pthread_mutex_unlock(&wm);
	return 0;
}

static int same(const u8 *hdr, u32 *save)
{
	u8 now[0xC0];
	s32 rom;
	int r = gbal_info(1, now, &rom, save);
	if (r) return 1;
	return memcmp(now, hdr, 0xC0) ? 1 : 0;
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

int gbal_read(int chn, const u8 *hdr, u32 off, u8 *buf, u32 n)
{
	u32 save;
	int r = same(hdr, &save);
	if (r) return r;
	FILE *f = fopen("gba.rom", "rb");
	if (!f) return -1;
	if (!off) note("dump");
	usleep(n * env_ms("GCREMOTE_TEST_GBA_SLOW", 1));   /* about 1 MB/s, or that many times slower */
	int ok = !fseek(f, off, SEEK_SET) && fread(buf, 1, n, f) == n;
	fclose(f);
	if (!ok) return -1;
	FILE *k = fopen("gba.flaky", "r");
	int left = 0;
	if (k) { if (fscanf(k, "%d", &left) != 1) left = 0; fclose(k); }
	if (left > 0) {
		k = fopen("gba.flaky", "w");
		if (k) { fprintf(k, "%d", left - 1); fclose(k); }
		char t[48];
		snprintf(t, sizeof(t), "read flaky %u", (unsigned)off);
		note(t);
		return -2;
	}
	return 0;
}

int gbal_save_read(int chn, const u8 *hdr, u8 *buf, u32 size)
{
	u32 save;
	int r = same(hdr, &save);
	if (r || (save & ~SAVE_SIZE_UNCLEAR) != size) return r ? r : 1;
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
	if (r || (save & ~SAVE_SIZE_UNCLEAR) != size) return r ? r : 1;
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

int gbal_save_size(int chn, const u8 *hdr, u32 size)
{
	u32 save;
	if (same(hdr, &save) || !(save & SAVE_SIZE_UNCLEAR) || (size != 0x200 && size != 0x2000)) return 1;
	FILE *u = fopen("gba.eepsize", "w");
	if (!u) return -1;
	fprintf(u, "%u\n", (unsigned)size);
	fclose(u);
	char t[32];
	snprintf(t, sizeof(t), "save size %u", (unsigned)size);
	note(t);
	return 0;
}

const char *gbal_why(void) { return ""; }

int gbal_bios(int chn, u8 *buf)
{
	for (int i = 0; i < 0x4000; i++) buf[i] = (u8)(i * 7);
	note("bios");
	return 0;
}

/* no Game Boy Player in the Linux build */
#include "../source/gbplink.h"
char gbpl_note[96];
int gbpl_note_level;
int gbpl_present(int *inserted)
{
	*inserted = fsize("gb.rom") >= 0;
	return *inserted || fsize("gbp.present") >= 0;
}
int gbpl_info(u8 *hdr, s32 *romsize, u32 *savesize) { return -1; }
int gbpl_read(const u8 *hdr, u32 off, u8 *buf, u32 n) { (void)hdr; (void)off; (void)buf; (void)n; return -1; }
int gbpl_save_read(const u8 *hdr, u8 *buf, u32 size) { return -1; }
int gbpl_save_write(const u8 *hdr, const u8 *buf, u32 size) { return -1; }
int gbpl_save_size(const u8 *hdr, u32 size) { (void)hdr; (void)size; return -1; }
int gbpl_bios(u8 *buf) { return -1; }
void gbp_dma(int write, u32 reg, u8 *buf) { memset(buf, 0, 32); }
void gbpl_stop(void) {}
void gbpl_gb_forget(void) {}
void gbpl_gb_want_rom(int on) { (void)on; }
int gbpl_gb_rom_get(u32 off, u8 *dst, u32 len)
{
	FILE *f = fopen("gb.rom", "rb");
	if (!f) return -1;
	int ok = !fseek(f, off, SEEK_SET) && fread(dst, 1, len, f) == len;
	fclose(f);
	return ok ? 0 : -1;
}

/* A fake Game Boy cartridge in the Player: "gb.rom" (its header at $0100) and "gb.sav" in the run dir.
 * "gb.corrupt" holds how many of the next writes come out wrong (one byte flipped). Every action goes to gba.log. */
static u8 gb_save[0x20000];
static u32 gb_savesize;
static u8 gb_rom[0x800000];
static u8 gb_got[(sizeof(gb_rom) + sizeof(gb_save)) / 2048];

static long gb_load(void)
{
	long n = fsize("gb.rom"), s = fsize("gb.sav");
	if (n < 0x150 || n > (long)sizeof(gb_rom)) return -1;
	gb_savesize = s > 0 && s <= (long)sizeof(gb_save) ? (u32)s : 0;
	FILE *f = fopen("gb.sav", "rb");
	if (f) { if (gb_savesize && fread(gb_save, 1, gb_savesize, f) != gb_savesize) gb_savesize = 0; fclose(f); }
	return n;
}

int gbpl_find(int attached) { return attached && fsize("gb.rom") >= 0 ? 1 : -1; }
int gbpl_cart_inserted(void) { return fsize("gb.rom") >= 0; }
int gbpl_gb_preparing(void) { return 0; }
void gbpl_gb_rearm_after_removal(int stalled) { (void)stalled; }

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
	st->need = st->have = (st->romsize + 2047) / 2048 + (st->savesize + 2047) / 2048;
	st->state = 3;
	return 0;
}

int gbpl_gb_parts(u8 **rom, u8 **save, u8 **got)
{
	long n = gb_load();
	if (n < 0 || gbpl_gb_rom_get(0, gb_rom, (u32)n)) return -1;
	memset(gb_got, 1, ((u32)n + 2047) / 2048 + (gb_savesize + 2047) / 2048);
	*rom = gb_rom; *save = gb_save; *got = gb_got;
	return 0;
}

u32 gbpl_gb_save_got(u32 *of) { *of = 1; return 1; }
void gbpl_gb_seek_needed(void) {}
u32 gbpl_gb_asked(void) { return 0; }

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
