/*
 * gba_impl.h - a GBA as a folder: DEVN_GBPLAYER (inside a Game Boy Player) or DEVN_GBALINK_FMT (link cable, by port), see devnames.h,
 * included into main.c after config_impl.h.
 *   <title> [<ID><maker>].gba   the cartridge's ROM: dumped once into .gcremote/gba (when it goes in, with cache_roms on), then read from there
 *   <title> [<ID><maker>].sav   its save: read, written (old one backed up first) or deleted (cleared)
 *   gba_bios.bin                the GBA's BIOS
 * A Game Boy cartridge in the Player is read through the picture as a whole
 * (a few minutes) into .gcremote/gb, then shows as <title>.gb and <title>.sav (read only).
 * All link work happens in one low-priority worker thread (the protocol busy-waits); others ask it.
 */

#include "gbalink.h"
#include "gbplink.h"
#include "gbpsio.h"          /* SAVE_SIZE_UNCLEAR */
#include <zlib.h>

/* the GBA is on the link cable, or inside a Game Boy Player (gbplink.c, no cable) */
static int gba_gbp;
static int link_info(int c, u8 *h, s32 *rom, u32 *save) { return gba_gbp ? gbpl_info(h, rom, save) : gbal_info(c, h, rom, save); }
static int link_read(int c, const u8 *h, u32 off, u8 *b, u32 n) { return gba_gbp ? gbpl_read(h, off, b, n) : gbal_read(c, h, off, b, n); }
static int link_save_read(int c, const u8 *h, u8 *b, u32 n) { return gba_gbp ? gbpl_save_read(h, b, n) : gbal_save_read(c, h, b, n); }
static int link_save_write(int c, const u8 *h, const u8 *b, u32 n) { return gba_gbp ? gbpl_save_write(h, b, n) : gbal_save_write(c, h, b, n); }
static int link_save_size(int c, const u8 *h, u32 n) { return gba_gbp ? gbpl_save_size(h, n) : gbal_save_size(c, h, n); }
static int link_bios(int c, u8 *b) { return gba_gbp ? gbpl_bios(b) : gbal_bios(c, b); }

#define GBA_RESULT_INUSE 89      /* refused: another transfer is writing or changing this save right now */
#define GBA_RESULT_NOTSENT 88    /* internal: the request never reached the cartridge (busy, or the worker did not take it): nothing was written */
#define GBA_RESULT_BUSY 91       /* refused: the ROM is being dumped */
#define GBA_RESULT_SIZE 92       /* refused: not the size of this cartridge's save */
#define GBA_RESULT_LINK 93       /* the GBA did not answer */
#define GBA_RESULT_TYPE 95       /* a Game Boy cartridge whose save cannot be written (only read) */
#define GBA_RESULT_VERIFY 94     /* the save did not read back right; the old one was put back */
#define GBA_RESULT_WRITE 96      /* the write failed; the old save was put back and checked */
#define GBA_RESULT_HALF 97       /* the write failed and the old save could not be put back: the cartridge may hold a mix; the old save is in the backups folder */
#define GBA_RESULT_HALF_LOST 98  /* the same, and no backup of the old save could be made either */
#define GBA_RESULT_STAGE 87      /* the new save could not be safely staged on SD */
#define GBA_CHUNK       262144   /* a ROM is read in parts of this size, each checked; 64 KiB parts cost a fifth of the speed in the Player */
#define GBA_BIOS_SIZE   0x4000
#define GBA_BIOS_NAME   "gba_bios.bin"

typedef struct {
	int cart;                    /* a cartridge is in (a Game Boy one: once it is read completely) */
	int gb;                      /* a Game Boy cartridge; hdr holds $0100-$014F */
	u8 hdr[0xC0];
	u32 romsize, savesize;
	u32 generation;
	int save_unclear;            /* an EEPROM save whose data does not show its size: savesize was settled (gba_settle_size) */
	char name[48];               /* cart_name(): "<title> [<ID><maker>]" */
	char cache[40];              /* its file name in .gcremote/gba */
} gba_info_t;

static gba_info_t gba_cur;                 /* only changed by the worker, under gba_state */
static mutex_t gba_state;
static int gba_state_ready;
static int gba_chn = -1;
static atomic_int gba_dumping, gba_want_dump;
static atomic_uint gba_dumped;             /* bytes of the running dump in the .part file */
static atomic_int gba_dump_failed;
static atomic_int gba_dump_ahead;          /* the dump that runs was started when the cartridge went in, not by a copy */

enum { GREQ_SAVE_READ = 1, GREQ_SAVE_WRITE, GREQ_SAVE_CLEAR, GREQ_BIOS, GREQ_SAVE_VERIFY, GREQ_SAVE_SIZE };   /* verify: the save as the cartridge holds it now; size: of an EEPROM save of unclear size */
static struct { int op; u8 *buf; u32 size; int result; atomic_int state; } gba_req;   /* state: 0 free, 1 asked, 2 done, 3 running (the worker uses buf: nobody may free it) */
static mutex_t gba_req_lock;
static atomic_int gba_sav_writer;          /* a client has the .sav open for writing: a second one is refused until the first is done */
static atomic_int gba_changing;            /* gba_change_save is running: no second one, and no new ROM dump starts meanwhile */
static sem_t gba_save_wake;
static int gba_save_worker_ready;
static void *gba_save_worker(void *arg);
static void gba_pending_scan(void);

typedef struct {
	u32 generation, size;
	int dev;
	char name[48];
} gba_retry_t;
static gba_retry_t gba_retry_offer;         /* protected by gba_state */

/* the cartridge's save, read when it went in (Game Boy and GBA alike); under gba_state */
#define SAVE_MAX 0x20000
static struct { int valid; u8 hdr[0xC0]; u32 size; u8 data[SAVE_MAX] ATTRIBUTE_ALIGN(32); } cart_save;

static void cart_save_set(const u8 *hdr, const u8 *data, u32 size)
{
	LWP_MutexLock(gba_state);
	cart_save.valid = 0;
	if (data && size <= SAVE_MAX) {
		memcpy(cart_save.hdr, hdr, sizeof(cart_save.hdr));
		memcpy(cart_save.data, data, size);
		cart_save.size = size;
		cart_save.valid = 1;
	}
	LWP_MutexUnlock(gba_state);
}

/* a copy of the save of the cartridge with this header, if it is in RAM */
static u8 *cart_save_copy(const u8 *hdr, u32 size)
{
	u8 *out = NULL;
	LWP_MutexLock(gba_state);
	if (cart_save.valid && cart_save.size == size && !memcmp(cart_save.hdr, hdr, sizeof(cart_save.hdr)) && (out = memalign(32, size)))
		memcpy(out, cart_save.data, size);
	LWP_MutexUnlock(gba_state);
	return out;
}

static void gba_snapshot(gba_info_t *out)
{
	if (!gba_state_ready) { memset(out, 0, sizeof(*out)); return; }
	LWP_MutexLock(gba_state);
	*out = gba_cur;
	LWP_MutexUnlock(gba_state);
}

/* a short fingerprint of a cartridge header: hacks often keep the title and code of the game they come from */
static u32 header_fp(const u8 *p, u32 n)
{
	u32 c = 0xFFFFFFFF;
	for (u32 i = 0; i < n; i++) {
		c ^= p[i];
		for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320 ^ (c >> 1) : c >> 1;
	}
	return ~c;
}

static u32 cart_fp(const gba_info_t *g) { return header_fp(g->hdr, g->gb ? 0x50 : 0xC0); }

static void gba_make_names(gba_info_t *g)
{
	cart_name(g->name, g->hdr, 0);
	snprintf(g->cache, sizeof(g->cache), "%.4s%.2s-%02x-%u-%08x.gba", (char *)g->hdr + 0xAC, (char *)g->hdr + 0xB0, g->hdr[0xBD], g->romsize, (unsigned)header_fp(g->hdr, 0xC0));
	for (char *p = g->cache; *p; p++) if (!isalnum((u8)*p) && *p != '-' && *p != '.') *p = '_';
}

/* "/<card>/.gcremote/<sub>/<file>"; -1 without a card. need: the bytes a new file will take (0: only to look for one).
 * Caller holds st_lock. The card is home_dev(). While that is the FlippyDrive and the disc holds the bus, a file that is
 * already on an SD card (or its .part) is found there, and a new one goes to the first SD card with room (work_dev). A look
 * for a file that is not on home_dev() also looks on the SD cards, so a file kept there while the FlippyDrive was busy is found later. */
static int cache_path(const char *sub, const char *file, char *out, u64 need)
{
	int h = home_dev();
	if (h < 0) return -1;
	if (dev_busy(h) || !need) {
		char probe[PATH_MAX_LEN];
		int home_has = 0;
		if (!dev_busy(h)) {
			snprintf(probe, sizeof(probe), "/%s/%s/%s/%s", devices[h].folder, conf_dir, sub, file);
			home_has = x_exists(probe);
		}
		if (!home_has) {
			int found = -1;
			for (int d = 1; d <= 3 && found < 0; d++) {
				if (!devices[d].mounted || devices[d].kind != DEV_FAT || d == h) continue;
				snprintf(probe, sizeof(probe), "/%s/%s/%s/%s", devices[d].folder, conf_dir, sub, file);
				if (x_exists(probe)) { found = d; break; }
				if (snprintf(probe, sizeof(probe), "/%s/%s/%s/%s.part", devices[d].folder, conf_dir, sub, file) < (int)sizeof(probe) && x_exists(probe)) found = d;
			}
			if (found >= 0) h = found;
			else if (need && dev_busy(h)) h = work_dev(need);
		}
	}
	char dir[96];
	snprintf(dir, sizeof(dir), "/%s/%s", devices[h].folder, conf_dir);
	if (!x_isdir(dir) && x_mkdir(dir)) return -1;
	snprintf(dir, sizeof(dir), "/%s/%s/%s", devices[h].folder, conf_dir, sub);
	if (!x_isdir(dir) && x_mkdir(dir)) return -1;
	return snprintf(out, PATH_MAX_LEN, "%s/%s", dir, file) < PATH_MAX_LEN ? 0 : -1;
}

static int gba_cache_path(const char *file, char *out, u64 need) { return cache_path("gba", file, out, need); }

/* the subject of every cartridge line: the device that holds the cartridge (devnames.h label), so the Player and the cable read the same */
static const char *gba_log_folder(void) { return devices[GBA_DEV].folder; }
/* what a cartridge is called in a sentence: a GBA cartridge, a Game Boy cartridge, a Game Boy Color cartridge (the header says colour only) */
static const char *cart_kind(const u8 *hdr, int gb) { return !gb ? LW_GBA_CART : hdr[0x43] == 0xC0 ? LW_GBC_CART : LW_GB_CART; }
/* the folder a ROM is kept in, as the log says it: /<card>/.gcremote/<sub>, from the path of the file in it */
static const char *cache_dir_text(const char *file_path, char *out, int n)
{
	snprintf(out, n, "%s", file_path);
	char *slash = strrchr(out, '/');
	if (slash) *slash = 0;
	return out;
}
/* "16 MB, save 128 KB" or "16 MB, no save" */
static const char *cart_sizes(char *out, int n, u32 rom, u32 save)
{
	char a[24], b[24];
	if (save) snprintf(out, n, "%s, save %s", fmt_size(a, rom), fmt_size(b, save));
	else snprintf(out, n, "%s, no save", fmt_size(a, rom));
	return out;
}

/* where this cartridge's ROM is kept: .gcremote/gba, or .gcremote/gb for a Game Boy one */
static int gba_rom_cached(const gba_info_t *g, char *path)
{
	return !cache_path(g->gb ? "gb" : "gba", g->cache, path, 0) && x_filesize(path) == (s64)g->romsize;
}

/* ---------- Game Boy cartridges ---------- */

static gbpl_gb_t gb_st;                    /* worker only */
static atomic_int gb_rom_opens;            /* .gb files open while cache_roms is off: their ROM is collected live */
#define GB_LIVE 0xFFFFFFFFu                /* vf->mcap of such a file */
/* cache_roms off: a GBA ROM is read for a copy into this ring, gba_dumped bytes so far; under gba_state for
 * the pointer, the ring keeps the last ring_cap bytes */
static u8 *ring;
static u32 ring_cap;
static atomic_int ring_opens;              /* GBA ROM files open while cache_roms is off */
static int gb_rom_keep;                    /* this cartridge's ROM was collected for a copy: kept while RAM allows */
#define RAM_RESERVE (6u << 20)             /* a ROM kept in RAM for the next copy leaves this much free */

/* memory is short: ROM copies kept in RAM for a next copy go (one being copied right now stays) */
static void ram_release(void)
{
	if (!ring_opens && !gba_dumping && !gba_want_dump) {
		LWP_MutexLock(gba_state);
		free(ring);
		ring = NULL;
		ring_cap = 0;
		gba_dumped = 0;
		LWP_MutexUnlock(gba_state);
	}
	if (gb_rom_keep && !gb_rom_opens) { gb_rom_keep = 0; if (!cfg.rom_cache) gbpl_gb_want_rom(0); }
}

/* free memory for malloc: the heap's unused part plus what is left above it */
static u32 ram_free(void)
{
#ifdef GCREMOTE_HOST
	return 64u << 20;
#else
	struct mallinfo mi = mallinfo();
	u32 top = (u32)SYS_GetArena1Hi(), brk = (u32)sbrk(0);
	return (top > brk ? top - brk : 0) + mi.fordblks;
#endif
}
#define GBA_LIVE 0xFFFFFFFEu               /* vf->mcap of such a file */
static int gb_live, gb_done, gb_loaded;    /* the Game Boy program runs; this cartridge is complete; progress loaded */
static int gb_rom_known;                   /* its ROM was read before: only the save is read */
static u32 gb_saved_at;
static gbpl_read_watch gb_read_watch;       /* worker only */
enum { GB_READ_NONE = 0, GB_READ_HEADER = -1, GB_READ_NO_HEADER = -2, GB_READ_NO_DATA = -3,
       GB_READ_FINISHING = -4, GB_READ_FAILED = -5 };
static atomic_int gb_read_status;          /* positive values are the percentage plus one */

static void gb_read_report(int status)
{
	int old = atomic_exchange(&gb_read_status, status);
	if (old == status) return;
	if (status == GB_READ_NO_HEADER) log_warning(WARN_PLAYER_READ, DEVN_GBPLAYER, "read error: no valid header, reinsert after the waiting message");
	else if (status == GB_READ_NO_DATA) log_warning(WARN_PLAYER_READ, DEVN_GBPLAYER, "read stalled: no valid data arriving");
	else if (old == GB_READ_NO_HEADER || old == GB_READ_NO_DATA) log_warning_resolved(WARN_PLAYER_READ);
}

static void gb_read_clear(void)
{
	gb_read_watch = (gbpl_read_watch){0};
	gb_read_report(GB_READ_NONE);
}

static void gb_read_text(char *out, size_t n)
{
	int status = atomic_load(&gb_read_status);
	const char *text = status == GB_READ_HEADER ? "Reading header" : status == GB_READ_NO_HEADER ? "Error: retry" :
	                   status == GB_READ_NO_DATA ? "Read stalled" : status == GB_READ_FINISHING ? "Finishing" :
	                   status == GB_READ_FAILED ? "Read failed" : "";
	if (status > 0) snprintf(out, n, "Reading %d%%", status - 1);
	else snprintf(out, n, "%s", text);
}

/* "<title>" and the cache name "<title>-<global checksum>-<header checksum>" */
static void gb_names(const u8 *hdr, char *name, int nmax, char *key, int kmax)
{
	char nm[48], title[24], code[8];
	cart_name(nm, hdr, 1);
	cart_parts(hdr, 1, title, code);
	snprintf(name, nmax, "%s", nm);
	snprintf(key, kmax, "%s%s-%02x%02x-%02x-%08x", title[0] ? title : "GB", code, hdr[0x4E], hdr[0x4F], hdr[0x4D], (unsigned)header_fp(hdr, 0x50));
	for (char *p = key; *p; p++) if (!isalnum((u8)*p) && *p != '-') *p = '_';
}

static int gb_write(const char *path, const u8 *data, u32 n, u32 off)
{
	static flippyfileinfo fi ATTRIBUTE_ALIGN(32);
	static u8 bounce[IO_SIZE] ATTRIBUTE_ALIGN(32);
	vfile vf;
	if (x_open(path, &vf, &fi, 1, off)) return -1;
	int r = 0;
	for (u32 o = 0; !r && o < n; o += IO_SIZE) {
		u32 m = n - o > IO_SIZE ? IO_SIZE : n - o;
		memcpy(bounce, data + o, m);
		r = x_write(&vf, bounce, m, off + o);
	}
	if (x_close(&vf)) r = -1;
	return r;
}

static int gb_read(const char *path, u8 *data, u32 n)
{
	static flippyfileinfo fi ATTRIBUTE_ALIGN(32);
	static u8 bounce[IO_SIZE] ATTRIBUTE_ALIGN(32);
	vfile vf;
	if (x_filesize(path) != (s64)n || x_open(path, &vf, &fi, 0, 0)) return -1;
	int r = 0;
	for (u32 o = 0; !r && o < n; o += IO_SIZE) {
		u32 m = n - o > IO_SIZE ? IO_SIZE : n - o;
		r = x_read(&vf, bounce, m, o);
		memcpy(data + o, bounce, m);
	}
	x_close(&vf);
	return r;
}

/* progress on the card ([backup] cache_roms): <key>.part (ROM, then save) and <key>.got (flags);
 * load = 1 takes them back when a reading starts */
static void gb_progress(int load)
{
	u8 *rom, *save, *got;
	if (!cfg.rom_cache || gbpl_gb_parts(&rom, &save, &got) || !rom) return;
	char name[24], key[40], part[PATH_MAX_LEN], gotp[PATH_MAX_LEN], f[48];
	gb_names(gb_st.hdr, name, sizeof(name), key, sizeof(key));
	u32 nrom = gb_st.romsize / 2048, nsave = gb_st.need - nrom;
	ST_LOCK();
	snprintf(f, sizeof(f), "%s.part", key);
	int ok = !cache_path("gb", f, part, (u64)(nrom + nsave) * 2048 * 2);
	snprintf(f, sizeof(f), "%s.got", key);
	ok = ok && !cache_path("gb", f, gotp, nrom + nsave);
	if (ok && load) {
		u8 *g2 = malloc(nrom + nsave);
		if (g2 && !gb_read(gotp, g2, nrom + nsave)) {
			u8 *all = malloc((nrom + nsave) * 2048);
			if (all && !gb_read(part, all, (nrom + nsave) * 2048)) {
				u32 n = 0;
				for (u32 i = 0; i < nrom + nsave; i++) {
					if (!g2[i] || got[i] || i >= nrom) continue;        /* the save is always read fresh */
					memcpy(i < nrom ? rom + i * 2048 : save + (i - nrom) * 2048, all + i * 2048, 2048);
					got[i] = 1;
					n++;
				}
				gb_st.have += n;
				if (n) log_info(DEVN_GBPLAYER, "%u of %u blocks of %s from the last time", (unsigned)n, (unsigned)(nrom + nsave), name);
			}
			free(all);
		}
		free(g2);
	} else if (ok) {                                                /* only blocks not on the card yet */
		static u8 *saved;
		static u32 nsaved;
		if (!saved || nsaved != nrom + nsave || x_filesize(part) != (s64)(nrom + nsave) * 2048) {
			int h = home_dev();
			struct statvfs sv;
			char root[16];
			if (h >= 0 && devices[h].kind == DEV_FAT) {             /* not without room (the FlippyDrive does not tell) */
				snprintf(root, sizeof(root), "%s:/", devices[h].name);
				if (!statvfs(root, &sv) && (u64)sv.f_bavail * sv.f_frsize < (u64)(nrom + nsave) * 2048 * 2) ok = 0;
			}
			free(saved);
			saved = calloc(nrom + nsave, 1);
			nsaved = saved ? nrom + nsave : 0;
			if (!saved || (ok && (gb_write(part, rom, nrom * 2048, 0) || (nsave && gb_write(part, save, nsave * 2048, nrom * 2048))))) ok = 0;
			if (ok) memcpy(saved, got, nrom + nsave);
		}
		/* runs of new blocks in one write each: one open per block made the GameCube miss pictures for up to 8 s */
		for (u32 i = 0; ok && i < nrom + nsave;) {
			if (!got[i] || saved[i]) { i++; continue; }
			u32 j = i + 1, end = i < nrom ? nrom : nrom + nsave;
			while (j < end && got[j] && !saved[j]) j++;
			if (gb_write(part, i < nrom ? rom + i * 2048 : save + (i - nrom) * 2048, (j - i) * 2048, i * 2048)) ok = 0;
			else memset(saved + i, 1, j - i);
			i = j;
		}
		if (ok) gb_write(gotp, got, nrom + nsave, 0);
	}
	ST_UNLOCK();
}

/* a cartridge read before: only its save, as it is now */
static int gb_save_only(const char *name, const char *key)
{
	u8 *rom, *save, *got;
	if (gbpl_gb_parts(&rom, &save, &got)) return -1;
	u8 hdr[0xC0] = {0};
	memcpy(hdr, gb_st.hdr, 0x50);
	cart_save_set(hdr, gb_st.savesize ? save : NULL, gb_st.savesize);
	if (gb_st.savesize) { char sz[24]; log_info(DEVN_GBPLAYER, "save of %s read (%s)", name, fmt_size(sz, gb_st.savesize)); }
	(void)key;
	return 0;
}

/* the whole cartridge is in: <key>.gb and <key>.sav into .gcremote/gb, progress files away */
static int gb_finish(void)
{
	u8 *rom, *save, *got;
	if (gbpl_gb_parts(&rom, &save, &got)) return -1;
	char name[24], key[40], path[PATH_MAX_LEN], kept[PATH_MAX_LEN], f[48];
	gb_names(gb_st.hdr, name, sizeof(name), key, sizeof(key));
	ST_LOCK();
	snprintf(f, sizeof(f), "%s.gb", key);
	int r = cache_path("gb", f, path, gb_st.romsize) || gb_write(path, rom, gb_st.romsize, 0);
	snprintf(kept, sizeof(kept), "%s", path);
	u8 hdr[0xC0] = {0};
	memcpy(hdr, gb_st.hdr, 0x50);
	if (!r) cart_save_set(hdr, gb_st.savesize ? save : NULL, gb_st.savesize);
	snprintf(f, sizeof(f), "%s.part", key);
	if (!r && !cache_path("gb", f, path, 0)) x_delete(path);
	snprintf(f, sizeof(f), "%s.got", key);
	if (!r && !cache_path("gb", f, path, 0)) x_delete(path);
	ST_UNLOCK();
	if (r) log_err(DEVN_GBPLAYER, "reading %s failed: could not write to the device", name);
	else {
		char dir[96];
		u32 asked = gbpl_gb_asked();
		if (asked) log_info(DEVN_GBPLAYER, "%s: asked the reader %u time%s for blocks it had missed", name, (unsigned)asked, asked == 1 ? "" : "s");
		log_info(DEVN_GBPLAYER, "%s read, kept in %s", name, cache_dir_text(kept, dir, sizeof(dir)));
	}
	return r;
}

/* the worker while the Game Boy program runs: watch the picture, keep and finish the reading */
static void gb_work(void)
{
	static u8 last_hdr[0x50];
	static u32 last_pct = 101;
	static int want = -1;
	if (gb_rom_opens > 0) gb_rom_keep = 1;
	else if (gb_rom_keep && ram_free() < RAM_RESERVE) gb_rom_keep = 0;
	int w = (cfg.rom_cache && !(gb_loaded && gb_rom_known)) || gb_rom_opens > 0 || gb_rom_keep;
	if (w != want) { gbpl_gb_want_rom(w); want = w; }
	int added = gbpl_gb_collect(800, &gb_st);
	gbpl_gb_seek_needed();
	int reporting = gbpl_cart_inserted() && !gb_done;
	int stalled = reporting && gbpl_read_stalled(&gb_read_watch, now_ms(), gb_st.frames);
	if (reporting) gbpl_gb_rearm_after_removal(stalled);
	if (!reporting) gb_read_clear();
	if (!gb_st.need) {                                              /* out, or not read far enough yet */
		if (!gb_st.cart) { memset(last_hdr, 0, sizeof(last_hdr)); if (gb_done) cart_save_set(NULL, NULL, 0); gb_rom_keep = 0; }
		gb_done = gb_loaded = 0;
		if (reporting) gb_read_report(stalled ? GB_READ_NO_HEADER : GB_READ_HEADER);
		return;
	}
	if (memcmp(last_hdr, gb_st.hdr, 0x50)) {                       /* a new cartridge */
		memcpy(last_hdr, gb_st.hdr, 0x50);
		gb_done = gb_loaded = 0;
		last_pct = 101;
		gb_saved_at = now_ms();
	}
	char name[24], key[40];
	gb_names(gb_st.hdr, name, sizeof(name), key, sizeof(key));
	if (!gb_loaded) {
		gba_info_t g;
		memset(&g, 0, sizeof(g));
		g.gb = 1;
		g.romsize = gb_st.romsize;
		snprintf(g.cache, sizeof(g.cache), "%s.gb", key);
		char path[PATH_MAX_LEN];
		ST_LOCK();
		int have = gba_rom_cached(&g, path);
		ST_UNLOCK();
		gb_rom_known = have || !cfg.rom_cache;
		if (!cfg.rom_cache) log_info(DEVN_GBPLAYER, "reading the save of %s (the ROM is read when it is copied)", name);
		else if (have) log_info(DEVN_GBPLAYER, "%s read before, reading its save only", name);
		else {
			char sz[64], tm[24];
			log_info(DEVN_GBPLAYER, "reading %s (%s, about %s)", name, cart_sizes(sz, sizeof(sz), gb_st.romsize, gb_st.savesize), fmt_time(tm, gb_st.need * 130));   /* one block of 2 KB comes about every 0.13 s */
			gb_progress(1);
		}
		gb_loaded = 1;
	}
	if (gb_done) return;
	if (gb_rom_known) {                                             /* the ROM is on the card already: the save, fresh */
		u32 of, n = gbpl_gb_save_got(&of);
		if (n == of) {
			if (reporting) gb_read_report(GB_READ_FINISHING);
			gb_done = !gb_save_only(name, key);
			if (reporting) gb_read_report(gb_done ? GB_READ_NONE : GB_READ_FAILED);
		} else if (reporting) gb_read_report(stalled ? GB_READ_NO_DATA : 1 + (int)(n * 100 / of));
		return;
	}
	u32 pct = gb_st.have * 100 / gb_st.need;
	if (added && pct / 10 != last_pct / 10) { log_info(DEVN_GBPLAYER, "reading %s, %u%%", name, (unsigned)pct); last_pct = pct; }
	if (gb_st.have == gb_st.need) {
		if (reporting) gb_read_report(GB_READ_FINISHING);
		gb_done = !gb_finish();
		if (reporting) gb_read_report(gb_done ? GB_READ_NONE : GB_READ_FAILED);
	} else {
		if (reporting) gb_read_report(stalled ? GB_READ_NO_DATA : 1 + (int)pct);
		if (added && now_ms() - gb_saved_at > 30000) { gb_progress(0); gb_saved_at = now_ms(); }
	}
}

/* ---------- the worker ---------- */

enum { PLAYER_ABSENT, PLAYER_EMPTY, PLAYER_READING, PLAYER_UNREADABLE, PLAYER_READY, PLAYER_IGNORED, PLAYER_WAIT_CART };
static atomic_int player_status;
static atomic_int link_ui;      /* port and state in one snapshot, independent of the currently readable folder */

static void gba_link_ui_set(int channel, tv_device_state state)
{
	atomic_store(&link_ui, (channel + 1) * TV_DEV_COUNT + state);
}

static int gba_link_ui_get(tv_device_state *state)
{
	int snapshot = atomic_load(&link_ui);
	*state = snapshot % TV_DEV_COUNT;
	return snapshot / TV_DEV_COUNT;
}

/* An EEPROM save whose data does not show whether it holds 512 bytes or 8 KiB (SAVE_SIZE_UNCLEAR, an empty one for
 * example): the size settled for this cartridge before (a save written to it may have set it), else the size of its
 * newest backup (one is made before every change, so a cleared save keeps its size), else 512 bytes. The GBA is told.
 * -> 0 when settled before, 1 from a backup, 2 the 512 bytes */
static int gba_settle_size(int chn, gba_info_t *g)
{
	u32 now = g->savesize & ~SAVE_SIZE_UNCLEAR, want = 0x200;
	int how = 2;
	if (gba_cur.cart && gba_cur.save_unclear && !memcmp(gba_cur.hdr, g->hdr, sizeof(g->hdr))) { want = gba_cur.savesize; how = 0; }
	else {
		char n[64], dir[96];
		dirlist bl;
		int h = home_dev();
		char newest[16] = "";                       /* the stamp of the newest backup seen: one made while the FlippyDrive was busy is on an SD card */
		snprintf(n, sizeof(n), "%s [%08x].sav", g->name, (unsigned)cart_fp(g));
		ST_LOCK();
		for (int k = 0; k <= 3 && h >= 0; k++) {
			int d = k ? k : h;
			if (k && (d == h || !devices[d].mounted || devices[d].kind != DEV_FAT)) continue;
			snprintf(dir, sizeof(dir), "/%s/%s/backups/gba", devices[d].folder, conf_dir);
			if (!bk_list(dir, n, &bl)) {
				if (bl.n && (bl.e[bl.n - 1].size == 0x200 || bl.e[bl.n - 1].size == 0x2000) && strncmp(bl.e[bl.n - 1].name, newest, 15) > 0) {
					want = (u32)bl.e[bl.n - 1].size;
					how = 1;
					snprintf(newest, sizeof(newest), "%.15s", bl.e[bl.n - 1].name);
				}
				free(bl.e);
			}
		}
		ST_UNLOCK();
	}
	if (now != want && !link_save_size(chn, g->hdr, want)) now = want;
	g->savesize = now;
	g->save_unclear = 1;
	return how;
}

/* [backup] cache_roms on: a GBA cartridge that goes in is read into the cache in the background, so a copy later
 * comes from the card. Not without room on the card (the FlippyDrive does not tell) or memory to spare; a copy that
 * starts meanwhile follows the same read (gba_read). The worker holds it back while a save change runs. */
static void gba_read_on_insert(const gba_info_t *g)
{
	if (!cfg.rom_cache || gba_want_dump || gba_dumping) return;
	char path[PATH_MAX_LEN], sz[24];
	u64 total = 0, free = 0;
	ST_LOCK();
	int h = home_dev();
	int cached = h >= 0 && gba_rom_cached(g, path);
	h = work_dev(g->romsize);                         /* an SD card, while the FlippyDrive is busy with the disc */
	int busy = dev_busy(h);
	int known = h >= 0 && devices[h].kind == DEV_FAT && !fat_space(h, &total, &free);
	ST_UNLOCK();
	if (h < 0 || cached) return;
	if (busy) {
		log_info(gba_log_folder(), "%s not read on insertion: the FlippyDrive is busy reading the disc and no SD card has room (%s needed)", g->name, fmt_size(sz, g->romsize));
		return;
	}
	if (known && free < (u64)g->romsize + (1u << 20)) {
		log_info(gba_log_folder(), "%s not read on insertion: not enough room on /%s (%s needed)", g->name, devices[h].folder, fmt_size(sz, g->romsize));
		return;
	}
	if (ram_free() < RAM_RESERVE + GBA_CHUNK) {
		log_info(gba_log_folder(), "%s not read on insertion: not enough memory", g->name);
		return;
	}
	gba_dump_failed = 0;
	gba_dumped = 0;
	gba_dump_ahead = 1;
	gba_want_dump = 1;
}

static void gba_poll(void)
{
	gba_info_t g;
	memset(&g, 0, sizeof(g));
	int inserted = 0, attached = gbpl_present(&inserted);
	int prev_player = atomic_load(&player_status);
	if (!attached) atomic_store(&player_status, PLAYER_ABSENT);
	else if (!inserted && prev_player != PLAYER_WAIT_CART) atomic_store(&player_status, PLAYER_EMPTY);
	else if (inserted && (prev_player == PLAYER_ABSENT || prev_player == PLAYER_EMPTY || prev_player == PLAYER_WAIT_CART))
		atomic_store(&player_status, PLAYER_READING);
	int seen;
	int chn = gbal_find(&seen);
	if (chn < 0) gba_link_ui_set(seen, seen < 0 ? TV_DEV_DIM : TV_DEV_WARN);
	int player = PLAYER_ABSENT;
	gba_gbp = gb_live = 0;
	gbpl_note[0] = 0;
	gbpl_note_level = 0;
	if (chn < 0) {
		int f = gbpl_find(attached);
		if (attached) player = gbpl_cart_inserted() || gbpl_note_level ? PLAYER_UNREADABLE : PLAYER_EMPTY;
		if (f >= 0) { chn = 0; gba_gbp = 1; gb_live = f == 1; }
		if (gb_live || gbpl_gb_preparing()) atomic_store(&gb_reader_until, now_ms() + 10000);
	} else if (chn >= 0 && attached) player = PLAYER_IGNORED;
	if (!gb_live || !gbpl_cart_inserted()) gb_read_clear();
	if (gb_live) {
		if (!gbpl_cart_inserted()) gb_done = gb_loaded = 0;
		if (gb_done && gb_st.cart) {
			char key[40];
			g.cart = g.gb = 1;
			memcpy(g.hdr, gb_st.hdr, 0x50);
			g.romsize = gb_st.romsize;
			g.savesize = gb_st.savesize;
			gb_names(gb_st.hdr, g.name, sizeof(g.name), key, sizeof(key));
			snprintf(g.cache, sizeof(g.cache), "%s.gb", key);
		}
	} else if (chn >= 0) {
		s32 rom = 0;
		int r = link_info(chn, g.hdr, &rom, &g.savesize);
		if (!gba_gbp) gba_link_ui_set(chn, r == 2 ? TV_DEV_READING : r == 1 ? TV_DEV_DIM :
		                                   r == 0 && rom > 0 ? TV_DEV_READY : TV_DEV_WARN);
		if (r == 2) { atomic_store(&player_status, player); return; }  /* keep the previous filesystem view while the new cartridge is measured */
		if (r < 0) chn = -1;
		else if (r == 0 && rom > 0) { g.cart = 1; g.romsize = rom; gba_make_names(&g); }
	}
	int settled = g.cart && !g.gb && (g.savesize & SAVE_SIZE_UNCLEAR) ? gba_settle_size(chn, &g) : -1;
	if (!g.cart) { memset(g.hdr, 0, sizeof(g.hdr)); g.savesize = 0; }
	if (gba_gbp)
		player = g.cart ? PLAYER_READY : !gbpl_cart_inserted() ? (gb_live && !gbpl_gb_preparing() ? PLAYER_WAIT_CART : PLAYER_EMPTY) :
		         gb_live ? PLAYER_READING : PLAYER_UNREADABLE;
	atomic_store(&player_status, player);
	static char shown[96];
	int healthy = player == PLAYER_READY || player == PLAYER_WAIT_CART;
	if (gbpl_note[0] && strcmp(shown, gbpl_note)) {
		if (gbpl_note_level >= 2) log_err(DEVN_GBPLAYER, "%s", gbpl_note);
		else if (gbpl_note_level == 1) log_warning(healthy ? WARN_HISTORY : WARN_PLAYER_SETUP, DEVN_GBPLAYER, "%s", gbpl_note);
		else log_info(DEVN_GBPLAYER, "%s", gbpl_note);
	}
	if (player != prev_player && (healthy || !attached)) log_warning_resolved(WARN_PLAYER_SETUP);
	snprintf(shown, sizeof(shown), "%s", gbpl_note);
	static char folder[16] = DEVN_GBPLAYER;                   /* gbplayer, or gbalink-2..4 by controller port */
	static char label[48] = DEVL_GBPLAYER;                   /* descriptive label for SITE CARDS */
	char want[16], want_label[48], gone[16];
	snprintf(gone, sizeof(gone), "%s", folder);
	if (gba_gbp) { snprintf(want, sizeof(want), DEVN_GBPLAYER); snprintf(want_label, sizeof(want_label), DEVL_GBPLAYER); }
	else if (chn >= 0) { snprintf(want, sizeof(want), DEVN_GBALINK_FMT, chn + 1); snprintf(want_label, sizeof(want_label), DEVL_GBALINK_FMT, chn + 1); }
	else { snprintf(want, sizeof(want), "%s", folder); snprintf(want_label, sizeof(want_label), "%s", label); }
	LWP_MutexLock(gba_state);
	int was_cart = gba_cur.cart;
	int changed = (chn >= 0) != devices[GBA_DEV].mounted || g.cart != gba_cur.cart || memcmp(g.hdr, gba_cur.hdr, sizeof(g.hdr)) || strcmp(want, folder);
	g.generation = gba_cur.generation + (changed != 0);
	snprintf(folder, sizeof(folder), "%s", want);
	snprintf(label, sizeof(label), "%s", want_label);
	devices[GBA_DEV].folder = folder;
	devices[GBA_DEV].label = label;
	gba_cur = g;
	gba_chn = chn;
	devices[GBA_DEV].mounted = chn >= 0;
	LWP_MutexUnlock(gba_state);
	if (changed && !g.gb) {                                         /* a GBA cartridge: its save into RAM now */
		cart_save_set(NULL, NULL, 0);
		if (!gba_dumping) gba_dumped = 0;                           /* the ring held another cartridge */
		if (g.cart && g.savesize && g.savesize <= SAVE_MAX) {
			u8 *buf = memalign(32, g.savesize);
			if (buf && !link_save_read(chn, g.hdr, buf, g.savesize)) cart_save_set(g.hdr, buf, g.savesize);
			free(buf);
		}
	}
	if (changed) {
		char sz[64];
		if (chn < 0) log_info(gone, "not found");
		else if (g.cart) {
			log_info(want, "%s %s found, %s", cart_kind(g.hdr, g.gb), g.name, cart_sizes(sz, sizeof(sz), g.romsize, g.savesize));
			if (settled > 0) log_info(want, "%s: its EEPROM save does not show its size: %s", g.name, settled == 1 ? "as big as its newest backup" : "512 bytes until a save of 8 KiB is written to it");
		}
		else if (player == PLAYER_UNREADABLE && gba_gbp) {
			if (prev_player != PLAYER_UNREADABLE) log_info(want, "cartridge present, ROM not readable yet");
		}
		else if (!gb_live) log_info(want, was_cart ? "cartridge removed" : "no cartridge");
		if (player == PLAYER_IGNORED) log_info(DEVN_GBPLAYER, "ignored, using %s", want);
	}
	if (changed && g.cart && !g.gb) gba_read_on_insert(&g);
}

/* one part of the ROM; a part whose checks do not match (a word lost on the way) is read again, up to 3 times */
static u32 gba_reread;                     /* parts read again in the copy that runs */
static int gba_read_part(const gba_info_t *g, u32 off, u8 *buf, u32 n)
{
	for (int t = 0; ; t++) {
		int r = link_read(gba_chn, g->hdr, off, buf, n);
		if (r != -2) return r;
		if (t == 3) return -2;
		gba_reread++;
	}
}

/* why a ROM copy stopped, from gba_read_part's answer */
static const char *gba_part_why(int r)
{
	return r == -2 ? "a part did not arrive intact in 4 tries" : r > 0 ? "the cartridge was taken out or changed" : "the " LW_GBA_FULL " stopped answering";
}

static void gba_reread_note(const gba_info_t *g)
{
	char sz[24];
	if (gba_reread) log_info(gba_log_folder(), "%s: %u part%s of %s read again (a check did not match)", g->name, (unsigned)gba_reread, gba_reread == 1 ? "" : "s", fmt_size(sz, GBA_CHUNK));
}

/* how long a ROM copy takes, to the nearest minute, as measured on the console on 6 Dec: 136 KiB/s in the Game Boy
 * Player, 14.3 KiB/s over the cable */
static u32 gba_copy_ms(u32 romsize)
{
	u32 per_min = gba_gbp ? 136u * 1024 * 60 : 14643u * 60, m = (romsize + per_min / 2) / per_min;
	return (m ? m : 1) * 60000;
}

static void gba_dump_yield(void);

/* cache_roms off: the ROM into the ring, from the start; readers follow gba_dumped */
static void gba_dump_ram(const gba_info_t *g)
{
	u32 want = (g->romsize + GBA_CHUNK - 1) & ~(GBA_CHUNK - 1);
	if (want > 8u << 20) want = 8u << 20;                      /* the rest of RAM stays free for everything else */
	LWP_MutexLock(gba_state);
	if (!ring || ring_cap != want) {
		free(ring);
		ring = NULL;
		for (ring_cap = want; ring_cap >= GBA_CHUNK && !(ring = memalign(32, ring_cap)); ring_cap = (ring_cap / 2) & ~(u32)(GBA_CHUNK - 1));   /* whole chunks: none may straddle the end */
		if (!ring) ring_cap = 0;
	}
	LWP_MutexUnlock(gba_state);
	int ok = ring && g->cart && gba_chn >= 0, why = 0;
	gba_reread = 0;
	if (ok) { char sz[24], tm[24]; log_info(gba_log_folder(), "reading %s for the copy (%s, about %s)", g->name, fmt_size(sz, g->romsize), fmt_time(tm, gba_copy_ms(g->romsize))); }
	for (u32 off = 0; ok && off < g->romsize; off += GBA_CHUNK) {
		u32 n = g->romsize - off > GBA_CHUNK ? GBA_CHUNK : g->romsize - off;
		gba_dump_yield();
		if ((why = gba_read_part(g, off, ring + off % ring_cap, n))) ok = 0;
		else gba_dumped = off + n;
	}
	if (ok) gba_reread_note(g);
	if (!ok) {
		gba_dump_failed = 1;
		log_err(gba_log_folder(), "reading %s failed: %s", g->name, gba_part_why(why));
		if (why < 0 && why != -2) gba_chn = -1;
	}
}

static void gba_serve_request(void);

/* between two parts of a ROM read: a request (a save change, the BIOS) is served, and a save change keeps the cable
 * until it is done, so it never waits for the whole read (about 19 minutes for 16 MB over the cable) */
static void gba_dump_yield(void)
{
	while (!quitting) {
		if (gba_req.state == 1) { gba_serve_request(); continue; }
		if (!gba_changing) return;
		usleep(20000);
	}
}

/* the same cartridge is still in after the last part: one pulled out during a part can give data that passes the checks */
static int gba_still_in(const gba_info_t *g)
{
	u8 h[0xC0];
	s32 rom = 0;
	u32 save = 0;
	return gba_chn >= 0 && !link_info(gba_chn, h, &rom, &save) && rom == (s32)g->romsize && !memcmp(h, g->hdr, sizeof(h));
}

/* Dumps the whole ROM into <cache>.part, then renames it. Readers follow gba_dumped. */
static void gba_dump(void)
{
	gba_info_t g;
	gba_snapshot(&g);
	char part[PATH_MAX_LEN] = "", final[PATH_MAX_LEN], r1[PATH_MAX_LEN], r2[PATH_MAX_LEN];
	u8 *buf = memalign(32, GBA_CHUNK);
	static flippyfileinfo fi ATTRIBUTE_ALIGN(32);
	int ok = buf && g.cart && gba_chn >= 0;
	gba_dumped = 0;
	gba_dump_failed = 0;
	if (!cfg.rom_cache) { free(buf); gba_dump_ram(&g); return; }
	ST_LOCK();
	if (ok && (gba_cache_path(g.cache, final, g.romsize) || snprintf(part, sizeof(part), "%s.part", final) >= (int)sizeof(part))) ok = 0;
	ST_UNLOCK();
	gba_reread = 0;
	if (ok) { char sz[24], tm[24]; log_info(gba_log_folder(), "reading %s (%s, about %s)", g.name, fmt_size(sz, g.romsize), fmt_time(tm, gba_copy_ms(g.romsize))); }
	int write_ok = ok, why = 0;
	for (u32 off = 0; ok && write_ok && off < g.romsize; off += GBA_CHUNK) {
		u32 n = g.romsize - off > GBA_CHUNK ? GBA_CHUNK : g.romsize - off;
		gba_dump_yield();
		if (quitting) { ok = 0; why = 1; break; }
		if ((why = gba_read_part(&g, off, buf, n))) { ok = 0; break; }
		vfile vf;
		ST_LOCK();
		if (x_open(part, &vf, &fi, 1, off)) write_ok = 0;
		else {
			if (x_write(&vf, buf, n, off)) write_ok = 0;
			if (x_close(&vf)) write_ok = 0;
		}
		ST_UNLOCK();
		if (write_ok) gba_dumped = off + n;
	}
	if (ok && write_ok) {
		gba_dump_yield();
		if (!gba_still_in(&g)) { ok = 0; why = 1; }
	}
	ST_LOCK();
	if (ok && write_ok) {
		int dev = split_path(part, r1), r;
		split_path(final, r2);
		if (devices[dev].kind == DEV_FLIPPY) r = flippy_rename_cached(r1, r2);
		else {
			char f1[PATH_MAX_LEN + 8], f2[PATH_MAX_LEN + 8];
			fat_path(dev, r1, f1, sizeof(f1));
			fat_path(dev, r2, f2, sizeof(f2));
			r = rename(f1, f2) == 0 ? 0 : 100 + errno;
		}
		if (r) write_ok = 0;
	}
	if (!(ok && write_ok) && part[0]) x_delete(part);
	ST_UNLOCK();
	if (ok && write_ok) { char dir[96]; gba_reread_note(&g); log_info(gba_log_folder(), "%s read, kept in %s", g.name, cache_dir_text(final, dir, sizeof(dir))); }
	else if (!ok && why > 0 && (gba_dump_ahead || quitting)) {     /* nobody asked for this read: taking the cartridge out is no error */
		gba_dump_failed = 1;
		log_info(gba_log_folder(), "reading %s stopped: %s, nothing kept", g.name, quitting ? "gcremote is ending" : "the cartridge was taken out or changed");
	} else {
		gba_dump_failed = 1;
		log_err(gba_log_folder(), "reading %s failed: %s", g.name, ok ? "could not write to the device" : gba_part_why(why));
		if (!ok && why < 0 && why != -2) gba_chn = -1;
	}
	free(buf);
}

static void gba_serve_request(void)
{
	int asked = 1;
	if (!atomic_compare_exchange_strong(&gba_req.state, &asked, 3)) return;   /* the caller gave up before the worker took it */
	gba_info_t g;
	gba_snapshot(&g);
	int r = -1;
	if (gba_chn >= 0) {
		switch (gba_req.op) {
		case GREQ_SAVE_READ:
			if (g.cart && g.gb) {                                  /* read when it went in; only our writes change it */
				u8 *c = cart_save_copy(g.hdr, gba_req.size);
				if (c) { memcpy(gba_req.buf, c, gba_req.size); free(c); r = 0; }
				else {                                                 /* not known (after a failed write): look again */
					r = gbpl_gb_save_fresh(gba_req.buf, gba_req.size);
					if (!r) cart_save_set(g.hdr, gba_req.buf, gba_req.size);
				}
			} else r = g.cart ? link_save_read(gba_chn, g.hdr, gba_req.buf, gba_req.size) : 1;
			break;
		case GREQ_SAVE_VERIFY:
			if (g.cart && g.gb) r = gbpl_gb_save_fresh(gba_req.buf, gba_req.size);
			else r = g.cart ? link_save_read(gba_chn, g.hdr, gba_req.buf, gba_req.size) : 1;
			break;
		case GREQ_SAVE_WRITE:
			if (g.cart && g.gb) r = gbpl_gb_save_write(gba_req.buf, gba_req.size);
			else r = g.cart ? link_save_write(gba_chn, g.hdr, gba_req.buf, gba_req.size) : 1;
			break;
		case GREQ_SAVE_CLEAR:
			if (g.cart && g.gb) {
				u8 *z = calloc(1, gba_req.size);
				r = z ? gbpl_gb_save_write(z, gba_req.size) : -1;
				free(z);
			} else r = g.cart ? link_save_write(gba_chn, g.hdr, NULL, gba_req.size) : 1;
			break;
		case GREQ_BIOS: r = link_bios(gba_chn, gba_req.buf); break;
		case GREQ_SAVE_SIZE:
			r = g.cart && !g.gb && g.save_unclear ? link_save_size(gba_chn, g.hdr, gba_req.size) : 1;
			if (!r) {
				LWP_MutexLock(gba_state);
				gba_cur.savesize = gba_req.size;
				LWP_MutexUnlock(gba_state);
				cart_save_set(NULL, NULL, 0);                      /* the save kept in RAM had the other size */
			}
			break;
		}
	}
	if (r < 0 && !gba_gbp && gba_chn >= 0 && gbal_why()[0]) log_info(gba_log_folder(), "the cable gave up: %s", gbal_why());
	gba_req.result = r == 0 ? 0 : r == 2 && gba_req.op != GREQ_SAVE_READ ? GBA_RESULT_TYPE : r > 0 ? FLIPPY_RESULT_NO_FILE : GBA_RESULT_LINK;
	gba_req.state = 2;
}

static void *gba_thread(void *arg)
{
	u32 last = 0;
	while (!quitting) {
		if (gba_req.state == 1) gba_serve_request();
		else if (gba_want_dump && !gba_changing) {                  /* a save change owns the cable: the dump waits for it */
			gba_dumping = 1;
			gba_dump();
			gba_want_dump = 0;
			gba_dump_ahead = 0;
			gba_dumping = 0;
		} else if (!dev_handles[GBA_DEV] && !gba_changing && (!last || now_ms() - last >= RESCAN_MS)) {
			gba_poll();
			last = now_ms() ? now_ms() : 1;
		} else if (gb_live) gb_work();
		else usleep(20000);
	}
	return NULL;
}

/* How long a request may wait for the worker to TAKE it (it may be busy with a poll). Once the worker has taken
 * it nothing gives up: the caller's buffers are in use until it is done (a Game Boy save takes minutes). */
static u32 gba_req_wait_ms(void)
{
#ifdef GCREMOTE_HOST
	if (getenv("GCREMOTE_TEST_REQ_WAIT_MS")) return atoi(getenv("GCREMOTE_TEST_REQ_WAIT_MS"));
#endif
	return 120000;
}

/* runs one request in the worker; never with st_lock held */
static int gba_request_ex(int op, u8 *buf, u32 size, int change)
{
	/* a dump that runs or is wanted serves requests between its parts (gba_dump_yield) */
#ifdef GCREMOTE_HOST
	if (change && op == GREQ_SAVE_WRITE && getenv("GCREMOTE_TEST_DROP_WRITE")) {   /* n: the n-th write is not taken */
		int n = atoi(getenv("GCREMOTE_TEST_DROP_WRITE"));
		if (n <= 1) { unsetenv("GCREMOTE_TEST_DROP_WRITE"); return GBA_RESULT_NOTSENT; }
		char b[16]; snprintf(b, sizeof(b), "%d", n - 1); setenv("GCREMOTE_TEST_DROP_WRITE", b, 1);
	}
	if (change && op == GREQ_SAVE_READ && getenv("GCREMOTE_TEST_DROP_READ")) {    /* n: the next n reads are not taken */
		int n = atoi(getenv("GCREMOTE_TEST_DROP_READ"));
		if (n > 0) { char b[16]; snprintf(b, sizeof(b), "%d", n - 1); setenv("GCREMOTE_TEST_DROP_READ", b, 1); return GBA_RESULT_NOTSENT; }
	}
	if (change && op == GREQ_SAVE_VERIFY && getenv("GCREMOTE_TEST_DROP_VERIFY")) {   /* n: the next n verifies are not taken (3 in a row make one fail) */
		int n = atoi(getenv("GCREMOTE_TEST_DROP_VERIFY"));
		if (n > 0) { char b[16]; snprintf(b, sizeof(b), "%d", n - 1); setenv("GCREMOTE_TEST_DROP_VERIFY", b, 1); return GBA_RESULT_NOTSENT; }
	}
	if (change && op == GREQ_SAVE_VERIFY && getenv("GCREMOTE_TEST_BUSY_VERIFY")) {
		int n = atoi(getenv("GCREMOTE_TEST_BUSY_VERIFY"));
		if (n > 0) { char b[16]; snprintf(b, sizeof(b), "%d", n - 1); setenv("GCREMOTE_TEST_BUSY_VERIFY", b, 1); return GBA_RESULT_BUSY; }
	}
#endif
	LWP_MutexLock(gba_req_lock);
	gba_req.op = op;
	gba_req.buf = buf;
	gba_req.size = size;
	gba_req.state = 1;
	u32 t0 = now_ms(), limit = gba_req_wait_ms();
	for (;;) {
		int st = gba_req.state;
		if (st == 2) break;
		if (st == 1 && (quitting || now_ms() - t0 > limit)) {              /* not taken yet: it may be withdrawn */
			int asked = 1;
			if (atomic_compare_exchange_strong(&gba_req.state, &asked, 0)) { LWP_MutexUnlock(gba_req_lock); return change ? GBA_RESULT_NOTSENT : GBA_RESULT_LINK; }
			continue;                                                    /* the worker took it just now */
		}
		usleep(20000);
		smb_wait_tick();
	}
	int r = gba_req.result;
	gba_req.state = 0;
	LWP_MutexUnlock(gba_req_lock);
	return r;
}

static int gba_request(int op, u8 *buf, u32 size) { return gba_request_ex(op, buf, size, 0); }

/* a request of a save change: BUSY (a dump is running) is waited out; NOTSENT means nothing reached the cartridge */
static int gba_change_request(int op, u8 *buf, u32 size)
{
	u32 t0 = now_ms();
	int notsent = 0;
	for (;;) {
		int r = gba_request_ex(op, buf, size, 1);
		if (r == GBA_RESULT_NOTSENT && op != GREQ_SAVE_WRITE && op != GREQ_SAVE_CLEAR && ++notsent < 3) continue;   /* reading is harmless to repeat */
		if (r != GBA_RESULT_BUSY || now_ms() - t0 > 1800000) return r;
		usleep(100000);
		smb_wait_tick();
	}
}

static void gba_start(void)
{
	if (LWP_MutexInit(&gba_state, false) || LWP_MutexInit(&gba_req_lock, false)) {
		log_err(LS_GCREMOTE, "could not initialise cartridge worker locks");
		return;
	}
	gba_state_ready = 1;
	lwp_t th;
	if (start_thread_prio(&th, gba_thread, NULL, 64 * 1024, 20, "the Game Boy Advance cable")) return;
	if (!LWP_SemInit(&gba_save_wake, 0, 1) &&
	    !start_thread(&th, gba_save_worker, NULL, 64 * 1024, "the cartridge save writer"))
		gba_save_worker_ready = 1;
	ST_LOCK();
	gba_pending_scan();
	ST_UNLOCK();
}

/* ---------- the folder ---------- */

enum { GBA_ROM = 1, GBA_SAV, GBA_BIOS };

static int gba_which(const char *name, const gba_info_t *g)
{
	char n[64];
	if (!gb_live && !strcasecmp(name, GBA_BIOS_NAME)) return GBA_BIOS;
	if (!g->cart) return 0;
	snprintf(n, sizeof(n), "%s.%s", g->name, g->gb ? "gb" : "gba");
	if (!strcasecmp(name, n)) return GBA_ROM;
	snprintf(n, sizeof(n), "%s.sav", g->name);
	if (g->savesize && !strcasecmp(name, n)) return GBA_SAV;
	return 0;
}

static int gba_listdir(dirlist *dl)
{
	gba_info_t g;
	gba_snapshot(&g);
	char n[64];
	if (g.cart) {
		snprintf(n, sizeof(n), "%s.%s", g.name, g.gb ? "gb" : "gba");
		if (dirlist_add(dl, n, 0, g.romsize, 2026, 1, 1) < 0) return -1;
		snprintf(n, sizeof(n), "%s.sav", g.name);
		if (g.savesize && dirlist_add(dl, n, 0, g.savesize, 2026, 1, 1) < 0) return -1;
	}
	if (gb_live) return 0;
	return dirlist_add(dl, GBA_BIOS_NAME, 0, GBA_BIOS_SIZE, 2026, 1, 1) < 0 ? -1 : 0;
}

static s64 gba_filesize(const char *name)
{
	gba_info_t g;
	gba_snapshot(&g);
	switch (gba_which(name, &g)) {
	case GBA_ROM: return g.romsize;
	case GBA_SAV: return g.savesize;
	case GBA_BIOS: return GBA_BIOS_SIZE;
	}
	return -1;
}

/* reads a whole small cache file into memory; 0 when it has exactly n bytes */
static int gba_load_file(const char *path, u8 *buf, u32 n)
{
	static flippyfileinfo fi ATTRIBUTE_ALIGN(32);
	vfile vf;
	if (x_filesize(path) != (s64)n || x_open(path, &vf, &fi, 0, 0)) return -1;
	int r = x_read(&vf, buf, n, 0);
	x_close(&vf);
	return r;
}

/* The caller holds st_lock (once); cable work is done with it released. */
static int gba_open(const char *name, vfile *vf, int write, u32 offset)
{
	gba_info_t g;
	gba_snapshot(&g);
	int kind = gba_which(name, &g);
	size_t nl = strlen(name);
	if (!kind && write && g.cart && g.savesize && nl > 4 && !strcasecmp(name + nl - 4, ".sav"))
		kind = GBA_SAV;                                            /* any name: it is the save for this cartridge */
	vf->fd = kind;
	vf->mem = NULL;
	vf->cart_generation = g.generation;
	if (!kind) return write ? FLIPPY_RESULT_DENIED : FLIPPY_RESULT_NO_FILE;
	if (kind == GBA_SAV && !write) {                            /* the save read when the cartridge went in */
		u8 *buf = cart_save_copy(g.hdr, g.savesize);
		if (!buf && g.gb && (buf = memalign(32, g.savesize))) {     /* unknown after a failed write: look again */
			ST_UNLOCK();
			int r = gba_request(GREQ_SAVE_VERIFY, buf, g.savesize);
			ST_LOCK();
			if (r) { free(buf); return r; }
			cart_save_set(g.hdr, buf, g.savesize);
		}
		if (buf) { vf->mem = buf; vf->mcap = vf->size = g.savesize; return 0; }
		if (g.gb) return FLIPPY_RESULT_NO_FILE;
	}
	if (kind == GBA_SAV && write) {                             /* collected here, written on close */
		if (offset) return FLIPPY_RESULT_DENIED;
		if (gba_changing) return GBA_RESULT_INUSE;
		if (atomic_exchange(&gba_sav_writer, 1)) return GBA_RESULT_INUSE;   /* released in gba_close */
		vf->mem = NULL;
		vf->mlen = 0;
		vf->mcap = SAVE_MAX;
		vf->size = 0;
		if (mem_grow(vf, SAVE_MAX)) { atomic_store(&gba_sav_writer, 0); return FLIPPY_RESULT_NOT_ENOUGH_CORE; }
		return 0;
	}
	if (write) return FLIPPY_RESULT_DENIED;                    /* the ROM and BIOS are read only */
	if (kind == GBA_ROM && g.gb && !cfg.rom_cache) { gb_rom_opens++; vf->size = g.romsize; vf->mcap = GB_LIVE; return 0; }
	if (kind == GBA_ROM && !cfg.rom_cache) {                    /* a new copy reads the cartridge again */
		if (!ring_opens++ && !gba_dumping && !gba_want_dump && !(gba_dumped >= g.romsize && g.romsize <= ring_cap))
			gba_dumped = 0;                                     /* not all in RAM from an earlier copy */
		vf->size = g.romsize;
		vf->mcap = GBA_LIVE;
		return 0;
	}
	if (kind == GBA_ROM) { vf->size = g.romsize; vf->mcap = 0; return 0; }
	u32 n = kind == GBA_SAV ? g.savesize : GBA_BIOS_SIZE;
	u8 *buf = memalign(32, n);
	if (!buf) return FLIPPY_RESULT_NOT_ENOUGH_CORE;
	char bios[PATH_MAX_LEN];
	int have = kind == GBA_BIOS && cfg.rom_cache && !gba_cache_path(GBA_BIOS_NAME, bios, 0) && !gba_load_file(bios, buf, n);
	if (!have) {
		ST_UNLOCK();
		int r = gba_request(kind == GBA_SAV ? GREQ_SAVE_READ : GREQ_BIOS, buf, n);
		ST_LOCK();
		if (r) { free(buf); return r; }
		if (kind == GBA_BIOS && cfg.rom_cache && !gba_cache_path(GBA_BIOS_NAME, bios, GBA_BIOS_SIZE)) {
			static flippyfileinfo fi ATTRIBUTE_ALIGN(32);
			vfile cf;
			if (!x_open(bios, &cf, &fi, 1, 0)) { x_write(&cf, buf, n, 0); x_close(&cf); }
		}
	}
	vf->mem = buf;
	vf->mcap = vf->size = n;
	return 0;
}

/* cache_roms off, Game Boy: the blocks as the cartridge shows them; called with st_lock held */
static int gb_read_live(void *buf, u32 len, u32 off)
{
	u32 seen = gb_st.have, still = 0, starting = 0;
	for (;;) {
		int r = gbpl_gb_rom_get(off, buf, len);
		if (r == 0) return 0;
		/* the worker starts collecting the blocks at its next pass after the open: a moment with nothing collected yet */
		if (r < 0 && (!gbpl_cart_inserted() || ++starting > 100)) return -1;
		ST_UNLOCK();
		usleep(50000);
		smb_wait_tick();
		ST_LOCK();
		if (r < 0) continue;
		if (gb_st.have != seen) { seen = gb_st.have; still = 0; }
		else if (++still > 2400) return -1;                      /* 2 minutes without a new block */
	}
}

/* cache_roms off, GBA: from the ring; a part already pushed out of it means reading from the start again */
static int gba_read_ram(void *buf, u32 len, u32 off)
{
	u32 seen = gba_dumped, still = 0;
	int started = 0;
	for (;;) {
		u32 end = gba_dumped;
		LWP_MutexLock(gba_state);
		int ok = ring && off + len <= end && (end <= ring_cap || off >= end - ring_cap + GBA_CHUNK);
		if (ok) {
			u32 a = off % ring_cap, first = ring_cap - a < len ? ring_cap - a : len;
			memcpy(buf, ring + a, first);
			memcpy((u8 *)buf + first, ring, len - first);
			end = gba_dumped;                                   /* still valid after the copy? */
			ok = end <= ring_cap || off >= end - ring_cap + GBA_CHUNK;
		}
		LWP_MutexUnlock(gba_state);
		if (ok) return 0;
		if (!gba_dumping && !gba_want_dump) {                        /* not in the ring and nothing running: read again */
			if (started && gba_dump_failed) return -1;
			started = 1;
			gba_dump_failed = 0;
			gba_dumped = 0;
			gba_want_dump = 1;
		}
		ST_UNLOCK();
		usleep(20000);
		smb_wait_tick();
		ST_LOCK();
		if (gba_dumped != seen || gba_changing) { seen = gba_dumped; still = 0; }
		else if (++still > 6000) return -1;                      /* 2 minutes without progress */
	}
}

/* ROM reads wait for the dump to get that far; the cache file is opened per read, as the
 * worker writes to the same file in between */
static int gba_read(vfile *vf, void *buf, u32 len, u32 off)
{
	if (vf->fd != GBA_ROM) {
		if (!vf->mem || (u64)off + len > vf->size) return -1;
		memcpy(buf, vf->mem + off, len);
		return 0;
	}
	if ((u64)off + len > vf->size) return -1;
	if (vf->mcap == GB_LIVE) return gb_read_live(buf, len, off);
	if (vf->mcap == GBA_LIVE) return gba_read_ram(buf, len, off);
	gba_info_t g;
	gba_snapshot(&g);
	char path[PATH_MAX_LEN];
	if (!gba_rom_cached(&g, path)) {
		if (gba_cache_path(g.cache, path, g.romsize) || strlen(path) + 5 >= sizeof(path)) return -1;
		strcat(path, ".part");
		if (!gba_dumping) { gba_dump_failed = 0; gba_dumped = 0; gba_want_dump = 1; }
		gba_dump_ahead = 0;                                     /* a copy follows it now: its failure is an error */
		ST_UNLOCK();
		u32 seen = gba_dumped, still = 0;
		while ((gba_want_dump || gba_dumping) && gba_dumped < off + len && still < 6000) {   /* 2 minutes without progress: give up */
			usleep(20000);
			smb_wait_tick();
			if (gba_dumped != seen || gba_changing) { seen = gba_dumped; still = 0; } else still++;      /* a save change holds the dump back: that is not a stall */
		}
		ST_LOCK();
		if (gba_dumped < off + len) {
			if (!gba_rom_cached(&g, path)) return -1;          /* failed, or it finished meanwhile */
		} else if (!gba_dumping && !gba_want_dump && !gba_rom_cached(&g, path)) return -1;
	}
	static flippyfileinfo fi ATTRIBUTE_ALIGN(32);
	vfile cf;
	if (x_open(path, &cf, &fi, 0, 0)) {
		if (!gba_rom_cached(&g, path) || x_open(path, &cf, &fi, 0, 0)) return -1;   /* renamed meanwhile */
	}
	int r = x_read(&cf, buf, len, off);
	x_close(&cf);
	return r;
}

/* equal saves; a Game Boy MBC2 keeps 4 bits per byte */
static int save_same(const gba_info_t *g, const u8 *a, const u8 *b, u32 n)
{
	u8 mask = g->gb && (g->hdr[0x47] == 5 || g->hdr[0x47] == 6) ? 0x0F : 0xFF;
	for (u32 i = 0; i < n; i++) if ((a[i] ^ b[i]) & mask) return 0;
	return 1;
}

static int gba_change_save_run(const gba_info_t *g, const u8 *data, u32 new_size);

/* a save on the cartridge is replaced or cleared only after a backup of the old one; counted as a save write
 * in progress, so a stop, restart or update waits for it. new_size: the size of data when that is the other plausible size
 * of an EEPROM whose size is unclear (0: the size g believes) */
static int gba_change_save(const gba_info_t *g, const u8 *data, u32 new_size)
{
	if (atomic_exchange(&gba_changing, 1)) return GBA_RESULT_INUSE;   /* a flag, not a lock: callers hold st_lock and backup_save takes it */
	int kind = g->gb ? TV_SAVE_GB : TV_SAVE_GBA;
	int r = save_write_begin(kind);
	if (!r) {
		r = gba_change_save_run(g, data, new_size);
		save_write_end(kind);
	}
	atomic_store(&gba_changing, 0);
	return r;
}

/* osz is the size the cartridge is believed to have: the old save is read, backed up and, when need be, put back at that size.
 * nsz is the size of the new save. They differ only for an EEPROM of unclear size that gets a save of the other size: then the
 * believed size changes after the backup is made, just before the write, and goes back when the write fails. */
static int gba_change_save_run(const gba_info_t *g, const u8 *data, u32 new_size)
{
	if (g->gb && !gbpl_gb_writable(g->hdr)) return GBA_RESULT_TYPE;      /* before anything is backed up */
	u32 osz = g->savesize, nsz = data && new_size ? new_size : osz;
	u8 *old = memalign(32, osz);
	if (!old) return FLIPPY_RESULT_NOT_ENOUGH_CORE;
	ST_UNLOCK();
	int r = gba_change_request(GREQ_SAVE_READ, old, osz);
	if (r == GBA_RESULT_NOTSENT) r = GBA_RESULT_LINK;             /* the old save could not be read three times: nothing was written, the GBA did not answer */
	ST_LOCK();
	char n[64];
	snprintf(n, sizeof(n), "%s [%08x].sav", g->name, (unsigned)cart_fp(g));        /* the fingerprint keeps a hack apart from its original */
	if (!r && data && nsz == osz && save_same(g, old, data, osz)) {          /* the same save: nothing to do */
		log_info(gba_log_folder(), "save of %s unchanged, it is already on the cartridge", g->name);
		free(old);
		return 0;
	}
	if (!r && cfg.save_backup && backup_save(g->gb ? "gb" : "gba", n, old, osz)) r = MC_RESULT_NO_BACKUP;
	if (r) { free(old); return r; }                                  /* refused before anything changed: the believed size is as it was */
	u8 *back = memalign(32, nsz > osz ? nsz : osz), *zero = calloc(1, nsz);
	if (!back || !zero) { free(back); free(zero); free(old); return FLIPPY_RESULT_NOT_ENOUGH_CORE; }
	ST_UNLOCK();
	int ok = 0, known = 0;                                       /* known: back holds what the cartridge holds now */
	int why = 0;                                                 /* what went wrong: 0 it read back different, 1 the write failed, 2 the read-back failed */
	int resized = 0;                                             /* the believed size is nsz instead of osz (until it is put back) */
	if (nsz != osz) {                                            /* only now, with the old save backed up: the other size is named to the cartridge */
		r = gba_change_request(GREQ_SAVE_SIZE, NULL, nsz);
		if (r) {                                                 /* it did not take it: nothing written; the cartridge side may have taken it, so name the old size again */
			gba_change_request(GREQ_SAVE_SIZE, NULL, osz);
			free(back); free(zero); free(old);
			ST_LOCK();
			return r;
		}
		resized = 1;
	}
	for (int t = 0; t < 2 && !ok && !r; t++) {
		known = 0;
		r = gba_change_request(data ? GREQ_SAVE_WRITE : GREQ_SAVE_CLEAR, (u8 *)data, nsz);
		if (t == 0 && (r == GBA_RESULT_BUSY || r == GBA_RESULT_NOTSENT)) {   /* the first write never reached the cartridge: nothing written, nothing to put back (on try 2 the first write did reach it) */
			const char *kind = g->gb ? LW_GB_FULL : LW_GBA_FULL;
			log_err(gba_log_folder(), "save of %s not written: the %s %s", g->name, kind, r == GBA_RESULT_BUSY ? "was busy" : "did not take the request");
			if (resized) gba_change_request(GREQ_SAVE_SIZE, NULL, osz);
			free(back); free(zero); free(old);
			ST_LOCK();
			return r == GBA_RESULT_BUSY ? GBA_RESULT_BUSY : GBA_RESULT_LINK;
		}
		if (r) { why = 1; break; }                               /* the write itself failed: no second try, the old save goes back */
		r = gba_change_request(GREQ_SAVE_VERIFY, back, nsz);
		if (r) why = 2;
		else {                                                /* written, then read back and compared */
			known = 1;
			ok = data ? save_same(g, back, data, nsz) : save_same(g, back, zero, nsz);
		}
	}
	if (!ok && r != GBA_RESULT_TYPE && r != FLIPPY_RESULT_NO_FILE) {   /* a failed write, or one that read back wrong: the old save goes back (old stays in RAM until that is checked) */
		int put_back = 0;
		if (resized) {                                           /* the old size first, then the old save at it */
			if (gba_change_request(GREQ_SAVE_SIZE, NULL, osz)) known = 0;
			else resized = 0;
		}
		for (int t = 0; t < 2 && !put_back && !resized; t++) {
			int r2 = gba_change_request(GREQ_SAVE_WRITE, old, osz);
			if (!r2) r2 = gba_change_request(GREQ_SAVE_VERIFY, back, osz);
			known = !r2;                                         /* else nothing is known about what it holds */
			put_back = !r2 && save_same(g, back, old, osz);
		}
		if (put_back) {
			log_warn(gba_log_folder(), "save of %s not written: %s, the old save is back and checked", g->name,
			    why == 1 ? "writing failed" : why == 2 ? "reading back failed after writing" : "reading back gave a wrong result");
			r = why == 1 ? GBA_RESULT_WRITE : GBA_RESULT_VERIFY;
		} else {
			ST_LOCK();
			int saved = cfg.save_backup || !backup_save(g->gb ? "gb" : "gba", n, old, osz);   /* the old save must not exist only in RAM */
			ST_UNLOCK();
			log_err(gba_log_folder(), "save of %s not written and the old save could not be put back, the cartridge may hold a mix of old and new, %s",
			    g->name, saved ? "the old save is in the " LW_BACKUPS : "no backup of the old save could be made either, it is lost when gcremote ends");
			r = saved ? GBA_RESULT_HALF : GBA_RESULT_HALF_LOST;
		}
	} else if (!ok && r == FLIPPY_RESULT_NO_FILE) {
		log_err(gba_log_folder(), "save of %s not written: the cartridge changed while it was written", g->name);
	} else if (!ok && resized && !gba_change_request(GREQ_SAVE_SIZE, NULL, osz)) resized = 0;     /* nothing was written (this type can only be read): the old size again */
	ST_LOCK();
	if (!r) {
		cart_save_set(g->hdr, back, nsz);                          /* what the cartridge holds now */
		log_info(gba_log_folder(), "save of %s %s%s", g->name, data ? "written" : "cleared", cfg.save_backup ? ", old save in the " LW_BACKUPS : "");
	} else if (known) cart_save_set(g->hdr, back, resized ? nsz : osz);     /* what it holds after the old save went back */
	else cart_save_set(NULL, NULL, 0);                              /* unknown now: looked at again on the next open */
	free(back);
	free(zero);
	free(old);
	return r;
}

static const char gba_pending_dir[] = "/.gcremote/pending-saves";
static struct {
	gba_info_t cart;
	u8 *data;
	u32 size;
	u32 checksum;
	char path[PATH_MAX_LEN];
} gba_pending;

static void gba_pending_leaf(const gba_info_t *g, char *leaf, size_t n)
{
	snprintf(leaf, n, "%s/%s-%08x.sav", gba_pending_dir, g->gb ? "gb" : "gba", (unsigned)cart_fp(g));
}

static int gba_save_size_ok(const gba_info_t *g, u64 size)
{
	return g->savesize && (size == g->savesize || (g->save_unclear && (size == 0x200 || size == 0x2000)));
}

/* Under st_lock. Never choose between two pending saves for one cartridge. */
static gba_retry_t gba_retry_lookup(const gba_info_t *g)
{
	gba_retry_t retry = {0};
	if (!g->cart || !g->savesize || (g->gb && !gbpl_gb_writable(g->hdr))) return retry;
	char leaf[PATH_MAX_LEN], path[PATH_MAX_LEN];
	gba_pending_leaf(g, leaf, sizeof(leaf));
	for (int dev = 1; dev <= 3; dev++) {
		if (!devices[dev].mounted) continue;
		fat_path(dev, leaf, path, sizeof(path));
		struct stat st;
		if (stat(path, &st)) continue;
		if (retry.dev || !S_ISREG(st.st_mode) || st.st_size <= 0 || st.st_size > SAVE_MAX ||
		    !gba_save_size_ok(g, st.st_size)) return (gba_retry_t){0};
		retry.dev = dev;
		retry.generation = g->generation;
		retry.size = st.st_size;
		snprintf(retry.name, sizeof(retry.name), "%s", g->name);
	}
	return retry;
}

/* The cartridge reader and video loop must not wait for SD I/O just to offer recovery. */
static void gba_retry_refresh(void)
{
	static u32 checked;
	gba_info_t g;
	gba_snapshot(&g);
	if (!g.cart || g.generation == checked || ST_TRYLOCK() != 0) return;
	gba_retry_t retry = gba_retry_lookup(&g);
	ST_UNLOCK();
	checked = g.generation;
	LWP_MutexLock(gba_state);
	gba_retry_offer = retry;
	LWP_MutexUnlock(gba_state);
}

static int gba_retry_snapshot(gba_retry_t *retry)
{
	*retry = (gba_retry_t){0};
	if (!gba_save_worker_ready) return 1;
	if (LWP_MutexTryLock(gba_state) != 0) return 0;
	if (gba_cur.cart && gba_retry_offer.generation == gba_cur.generation) *retry = gba_retry_offer;
	LWP_MutexUnlock(gba_state);
	return 1;
}

/* Keep the save outside the pending scan, on the same SD card. */
static int gba_retry_keep(const gba_info_t *g, int dev, const char *leaf)
{
	char folder[PATH_MAX_LEN], src[PATH_MAX_LEN], dest[PATH_MAX_LEN], path[PATH_MAX_LEN];
	snprintf(folder, sizeof(folder), "/%s%s/kept", devices[dev].folder, gba_pending_dir);
	if (bk_mkdir(folder)) return GBA_RESULT_STAGE;
	fat_path(dev, leaf, src, sizeof(src));
	for (int slot = 1; slot <= 1000; slot++) {
		snprintf(dest, sizeof(dest), "%s/kept/%s-%08x-%d.sav", gba_pending_dir,
		         g->gb ? "gb" : "gba", (unsigned)cart_fp(g), slot);
		fat_path(dev, dest, path, sizeof(path));
		struct stat st;
		if (!stat(path, &st)) continue;
		int err = errno;
		if (err != ENOENT) return 100 + err;
		if (rename(src, path)) return 100 + errno;
		log_info(LS_BACKUP, "pending save kept at /%s%s; will not ask again for this file", devices[dev].folder, dest);
		gba_pending_scan();
		return 0;
	}
	return FLIPPY_RESULT_EXIST;
}

static int gba_retry_action(const gba_retry_t *offered, int keep)
{
	ST_LOCK();
	gba_info_t g;
	gba_snapshot(&g);
	gba_retry_t current = gba_retry_lookup(&g);
	int kind = g.gb ? TV_SAVE_GB : TV_SAVE_GBA;
	char leaf[PATH_MAX_LEN];
	gba_pending_leaf(&g, leaf, sizeof(leaf));
	int r;
	if (current.generation != offered->generation || current.dev != offered->dev || current.size != offered->size)
		r = GBA_RESULT_STAGE;
	else if (keep)
		r = gba_changing ? GBA_RESULT_INUSE : gba_retry_keep(&g, current.dev, leaf);
	else if (gba_sav_writer || atomic_exchange(&gba_changing, 1))
		r = GBA_RESULT_INUSE;
	else {
		r = save_write_begin(kind);
		if (r) atomic_store(&gba_changing, 0);
		else {
			gba_pending.cart = g;
			gba_pending.size = current.size;
			gba_pending.data = NULL;                    /* the worker loads the existing SD file */
			snprintf(gba_pending.path, sizeof(gba_pending.path), "/%s%s", devices[current.dev].folder, leaf);
			log_info(gba_log_folder(), "retrying the save for %s from SD; leave the cartridge inserted", g.name);
			LWP_SemPost(gba_save_wake);
		}
	}
	ST_UNLOCK();
	return r;
}

static void gba_pending_scan(void)
{
	int found = 0;
	for (int dev = 1; dev <= 3; dev++) {             /* native SD slots, not FlippyDrive or memory-card emulators */
		if (!devices[dev].mounted) continue;
		char path[PATH_MAX_LEN];
		fat_path(dev, gba_pending_dir, path, sizeof(path));
		DIR *dir = opendir(path);
		if (!dir) continue;
		struct dirent *e;
		while ((e = readdir(dir))) {
			const char *dot = strrchr(e->d_name, '.');
			if (!dot || strcasecmp(dot, ".sav")) continue;
			log_warning(WARN_CART_SAVE, LS_BACKUP, "unverified cart save: /%s%s/%s (manual retry)",
			            devices[dev].folder, gba_pending_dir, e->d_name);
			found = 1;
		}
		closedir(dir);
	}
	if (!found) log_warning_resolved(WARN_CART_SAVE);
}

static int gba_stage_save(const gba_info_t *g, vfile *vf)
{
	if (g->gb && !gbpl_gb_writable(g->hdr)) return GBA_RESULT_TYPE;
	if (!gba_save_worker_ready) return GBA_RESULT_STAGE;
	if (atomic_exchange(&gba_changing, 1)) return GBA_RESULT_INUSE;
	int kind = g->gb ? TV_SAVE_GB : TV_SAVE_GBA;
	int r = save_write_begin(kind);
	if (r) { atomic_store(&gba_changing, 0); return r; }
	char leaf[PATH_MAX_LEN], path[PATH_MAX_LEN], temp[PATH_MAX_LEN + 8], dir[PATH_MAX_LEN];
	gba_pending_leaf(g, leaf, sizeof(leaf));
	int preferred = home_dev(), existing = 0;
	r = GBA_RESULT_STAGE;
	for (int dev = 1; dev <= 3; dev++) {
		if (!devices[dev].mounted) continue;
		fat_path(dev, leaf, path, sizeof(path));
		if (!access(path, F_OK)) existing = 1;
	}
	if (existing) {
		log_warning(WARN_CART_SAVE, LS_BACKUP, "%s already has an unverified save on SD; move it out of pending-saves first", g->name);
		r = GBA_RESULT_INUSE;
	} else for (int i = 0; i <= 3; i++) {
		int dev = i ? i : preferred;
		if (dev < 1 || dev > 3 || (i && dev == preferred) || !devices[dev].mounted) continue;
		snprintf(dir, sizeof(dir), "/%s/.gcremote", devices[dev].folder);
		if (bk_mkdir(dir)) continue;
		snprintf(dir, sizeof(dir), "/%s%s", devices[dev].folder, gba_pending_dir);
		if (bk_mkdir(dir)) continue;
		fat_path(dev, leaf, path, sizeof(path));
		snprintf(temp, sizeof(temp), "%s.part", path);
		int fd = open(temp, O_WRONLY | O_CREAT | O_TRUNC, 0666);
		if (fd < 0) continue;
		u32 off = 0;
		while (off < vf->size) {
			int n = write(fd, vf->mem + off, vf->size - off);
			if (n <= 0) break;
			off += n;
		}
		int failed = off != vf->size || fsync(fd);
		if (close(fd)) failed = 1;
		if (!failed && !rename(temp, path)) {
			fd = open(path, O_RDWR);
			failed = fd < 0 || fsync(fd);
			if (fd >= 0 && close(fd)) failed = 1;
			if (failed) {
				log_warning(WARN_CART_SAVE, LS_BACKUP, "could not confirm the SD copy at /%s%s", devices[dev].folder, leaf);
				break;
			}
			gba_pending.cart = *g;
			gba_pending.data = vf->mem;
			gba_pending.size = vf->size;
			gba_pending.checksum = crc32(0, vf->mem, vf->size);
			snprintf(gba_pending.path, sizeof(gba_pending.path), "/%s%s", devices[dev].folder, leaf);
			vf->mem = NULL;
			log_info(gba_log_folder(), "new save for %s kept on SD; leave the cartridge inserted", g->name);
			LWP_SemPost(gba_save_wake);
			return 0;
		}
		unlink(temp);
	}
	if (!existing) log_err(LS_BACKUP, "new save for %s could not be kept on SD; cartridge unchanged", g->name);
	save_write_end(kind);
	atomic_store(&gba_changing, 0);
	return r;
}

static void *gba_save_worker(void *arg)
{
	while (!quitting) {
		LWP_SemWait(gba_save_wake);
		if (quitting) break;
		ST_LOCK();
		gba_info_t g;
		gba_snapshot(&g);
		int r = !g.cart || g.generation != gba_pending.cart.generation ? FLIPPY_RESULT_NO_FILE : 0;
		if (!r && !gba_pending.data) {
			gba_pending.data = memalign(32, gba_pending.size);
			if (!gba_pending.data) r = FLIPPY_RESULT_NOT_ENOUGH_CORE;
			else if (gba_load_file(gba_pending.path, gba_pending.data, gba_pending.size)) r = GBA_RESULT_STAGE;
		} else if (!r && (gba_load_file(gba_pending.path, gba_pending.data, gba_pending.size) ||
		                  crc32(0, gba_pending.data, gba_pending.size) != gba_pending.checksum)) r = GBA_RESULT_STAGE;
		if (!r && (g.generation != gba_pending.cart.generation || (g.savesize != gba_pending.size && !g.save_unclear))) r = GBA_RESULT_SIZE;
		if (!r) r = gba_change_save_run(&g, gba_pending.data, g.savesize != gba_pending.size ? gba_pending.size : 0);   /* the other size of an unclear EEPROM is named after the backup */
		if (r)
			log_warning(WARN_CART_SAVE, LS_BACKUP, "cart save not verified (%s); kept at %s", reason_text(r), gba_pending.path);
		else if (x_delete(gba_pending.path))
			log_warning(WARN_CART_SAVE, LS_BACKUP, "cart save verified but could not remove %s", gba_pending.path);
		else gba_pending_scan();
		free(gba_pending.data);
		gba_pending.data = NULL;
		save_write_end(gba_pending.cart.gb ? TV_SAVE_GB : TV_SAVE_GBA);
		atomic_store(&gba_changing, 0);
		ST_UNLOCK();
	}
	return NULL;
}

static int gba_close(vfile *vf)
{
	int r = 0;
	if (vf->fd == GBA_ROM && vf->mcap == GB_LIVE) { vf->mcap = 0; gb_rom_opens--; return 0; }
	if (vf->fd == GBA_ROM && vf->mcap == GBA_LIVE) {
		vf->mcap = 0;
		if (!--ring_opens && !gba_dumping && !gba_want_dump && ram_free() < RAM_RESERVE) {
			LWP_MutexLock(gba_state);
			free(ring);
			ring = NULL;
			ring_cap = 0;
			gba_dumped = 0;
			LWP_MutexUnlock(gba_state);
		}
		return 0;
	}
	if (vf->fd == GBA_SAV && vf->mwrite) {
		if (vf->mem) {
			gba_info_t g;
			gba_snapshot(&g);
			if (vf->virtual_failed) r = FLIPPY_RESULT_DISK_ERR;
			else if (!g.cart || !g.savesize || g.generation != vf->cart_generation) r = FLIPPY_RESULT_NO_FILE;
			else {
				if (g.gb && (g.hdr[0x47] == 0x0F || g.hdr[0x47] == 0x10) && vf->size > g.savesize &&
				    (vf->size - g.savesize == 44 || vf->size - g.savesize == 48)) vf->size = g.savesize;
				int resize = vf->size != g.savesize;
				if (!gba_save_size_ok(&g, vf->size)) r = GBA_RESULT_SIZE;
				else if (vf->stage_cart_save) r = gba_stage_save(&g, vf);
				else r = gba_change_save(&g, vf->mem, resize ? (u32)vf->size : 0);       /* the believed size changes only after the backup (gba_change_save_run) */
			}
		}
		atomic_store(&gba_sav_writer, 0);
	}
	free(vf->mem);
	vf->mem = NULL;
	return r;
}

static int gba_delete(const char *name)
{
	gba_info_t g;
	gba_snapshot(&g);
	if (gba_which(name, &g) != GBA_SAV) return gba_which(name, &g) ? FLIPPY_RESULT_DENIED : FLIPPY_RESULT_NO_FILE;
	return gba_change_save(&g, NULL, 0);
}
