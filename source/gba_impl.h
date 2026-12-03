/*
 * gba_impl.h - a GBA as a folder: /gba-player (inside a Game Boy Player) or /gba-link-<port> (link cable),
 * included into main.c after config_impl.h.
 *   <title> [<ID><maker>].gba   the cartridge's ROM: dumped once into .gcremote/gba, then read from there
 *   <title> [<ID><maker>].sav   its save: read, written (old one backed up first) or deleted (cleared)
 *   gba_bios.bin                the GBA's BIOS
 * All link work happens in one low-priority worker thread (the protocol busy-waits); others ask it.
 */

#include "gbalink.h"
#include "gbplink.h"

/* the GBA is on the link cable, or inside a Game Boy Player (gbplink.c, no cable) */
static int gba_gbp;
static int link_info(int c, u8 *h, s32 *rom, u32 *save) { return gba_gbp ? gbpl_info(h, rom, save) : gbal_info(c, h, rom, save); }
static int link_dump_begin(int c, const u8 *h) { return gba_gbp ? gbpl_dump_begin(h) : gbal_dump_begin(c, h); }
static int link_dump_next(int c, u8 *b, u32 n) { return gba_gbp ? gbpl_dump_next(b, n) : gbal_dump_next(c, b, n); }
static int link_save_read(int c, const u8 *h, u8 *b, u32 n) { return gba_gbp ? gbpl_save_read(h, b, n) : gbal_save_read(c, h, b, n); }
static int link_save_write(int c, const u8 *h, const u8 *b, u32 n) { return gba_gbp ? gbpl_save_write(h, b, n) : gbal_save_write(c, h, b, n); }
static int link_bios(int c, u8 *b) { return gba_gbp ? gbpl_bios(b) : gbal_bios(c, b); }

#define GBA_RESULT_BUSY 91       /* refused: the ROM is being dumped */
#define GBA_RESULT_SIZE 92       /* refused: not the size of this cartridge's save */
#define GBA_RESULT_LINK 93       /* the GBA did not answer */
#define GBA_CHUNK       65536
#define GBA_BIOS_SIZE   0x4000
#define GBA_BIOS_NAME   "gba_bios.bin"

typedef struct {
	int cart;                    /* a cartridge is in */
	u8 hdr[0xC0];
	u32 romsize, savesize;
	char name[40];               /* "<title> [<ID><maker>]" */
	char cache[40];              /* its file name in .gcremote/gba */
} gba_info_t;

static gba_info_t gba_cur;                 /* only changed by the worker, under gba_state */
static mutex_t gba_state;
static int gba_chn = -1;
static atomic_int gba_dumping, gba_want_dump;
static atomic_uint gba_dumped;             /* bytes of the running dump in the .part file */
static atomic_int gba_dump_failed;

enum { GREQ_SAVE_READ = 1, GREQ_SAVE_WRITE, GREQ_SAVE_CLEAR, GREQ_BIOS };
static struct { int op; u8 *buf; u32 size; int result; atomic_int state; } gba_req;   /* state: 0 free, 1 asked, 2 done */
static mutex_t gba_req_lock;

static void gba_snapshot(gba_info_t *out)
{
	LWP_MutexLock(gba_state);
	*out = gba_cur;
	LWP_MutexUnlock(gba_state);
}

static void gba_make_names(gba_info_t *g)
{
	char title[13];
	memcpy(title, g->hdr + 0xA0, 12);
	title[12] = 0;
	int n = strlen(title);
	while (n && title[n - 1] == ' ') title[--n] = 0;
	for (char *p = title; *p; p++) if ((u8)*p < 0x20 || (u8)*p > 0x7E || strchr("\\/:*?\"<>|", *p)) *p = '_';
	snprintf(g->name, sizeof(g->name), "%s [%.4s%.2s]", n ? title : "GBA", (char *)g->hdr + 0xAC, (char *)g->hdr + 0xB0);
	for (char *p = g->name; *p; p++) if ((u8)*p < 0x20 || (u8)*p > 0x7E) *p = '_';
	snprintf(g->cache, sizeof(g->cache), "%.4s%.2s-%02x-%u.gba", (char *)g->hdr + 0xAC, (char *)g->hdr + 0xB0, g->hdr[0xBD], g->romsize);
	for (char *p = g->cache; *p; p++) if (!isalnum((u8)*p) && *p != '-' && *p != '.') *p = '_';
}

/* "/<card>/.gcremote/gba/<file>"; -1 without a card. Caller holds st_lock. */
static int gba_cache_path(const char *file, char *out)
{
	int h = home_dev();
	if (h < 0) return -1;
	char dir[96];
	snprintf(dir, sizeof(dir), "/%s/%s", devices[h].folder, conf_dir);
	if (!x_isdir(dir) && x_mkdir(dir)) return -1;
	snprintf(dir, sizeof(dir), "/%s/%s/gba", devices[h].folder, conf_dir);
	if (!x_isdir(dir) && x_mkdir(dir)) return -1;
	return snprintf(out, PATH_MAX_LEN, "%s/%s", dir, file) < PATH_MAX_LEN ? 0 : -1;
}

static int gba_rom_cached(const gba_info_t *g, char *path)
{
	return !gba_cache_path(g->cache, path) && x_filesize(path) == (s64)g->romsize;
}

/* ---------- the worker ---------- */

static void gba_poll(void)
{
	gba_info_t g;
	memset(&g, 0, sizeof(g));
	int chn = gbal_find();
	gba_gbp = 0;
	gbpl_note[0] = 0;
	if (chn < 0 && !gbpl_find()) { chn = 0; gba_gbp = 1; }
	if (chn >= 0) {
		s32 rom;
		int r = link_info(chn, g.hdr, &rom, &g.savesize);
		if (r < 0) chn = -1;
		else if (r == 0 && rom > 0) { g.cart = 1; g.romsize = rom; gba_make_names(&g); }
	}
	static char shown[96];
	if (gbpl_note[0] && strcmp(shown, gbpl_note)) say("GBA: Game Boy Player: %s\n", gbpl_note);
	snprintf(shown, sizeof(shown), "%s", gbpl_note);
	static char folder[16] = "gba";                           /* gba-player, or gba-link-2..4 by controller port */
	char want[16];
	if (gba_gbp) snprintf(want, sizeof(want), "gba-player");
	else if (chn >= 0) snprintf(want, sizeof(want), "gba-link-%d", chn + 1);
	else snprintf(want, sizeof(want), "%s", folder);
	LWP_MutexLock(gba_state);
	int changed = (chn >= 0) != devices[GBA_DEV].mounted || g.cart != gba_cur.cart || memcmp(g.hdr, gba_cur.hdr, sizeof(g.hdr)) || strcmp(want, folder);
	snprintf(folder, sizeof(folder), "%s", want);
	devices[GBA_DEV].folder = folder;
	gba_cur = g;
	gba_chn = chn;
	devices[GBA_DEV].mounted = chn >= 0;
	LWP_MutexUnlock(gba_state);
	if (changed) {
		if (chn < 0) say("GBA: not found\n");
		else if (g.cart) say("GBA%s: %s, %u KB, save %u KB\n", gba_gbp ? " (Game Boy Player)" : "", g.name, g.romsize >> 10, g.savesize >> 10);
		else say("GBA: no cartridge\n");
	}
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
	ST_LOCK();
	if (ok && (gba_cache_path(g.cache, final) || snprintf(part, sizeof(part), "%s.part", final) >= (int)sizeof(part))) ok = 0;
	ST_UNLOCK();
	if (ok && link_dump_begin(gba_chn, g.hdr)) ok = 0;
	if (ok) say("GBA: dumping %s (%u KB, about %u minutes)\n", g.name, g.romsize >> 10, g.romsize / (gba_gbp ? 4800000 : 700000) + 1);
	/* once started, the GBA sends everything: keep reading even if writing the card fails */
	int write_ok = ok;
	for (u32 off = 0; ok && off < g.romsize; off += GBA_CHUNK) {
		u32 n = g.romsize - off > GBA_CHUNK ? GBA_CHUNK : g.romsize - off;
		if (link_dump_next(gba_chn, buf, n)) { ok = 0; break; }
		if (!write_ok) continue;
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
	ST_LOCK();
	if (ok && write_ok) {
		int dev = split_path(part, r1), r;
		split_path(final, r2);
		if (devices[dev].kind == DEV_FLIPPY) r = flippy_rename(r1, r2);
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
	if (ok && write_ok) say("GBA: %s dumped and kept in %s/gba\n", g.name, conf_dir);
	else {
		gba_dump_failed = 1;
		say("GBA: dumping %s failed (%s)\n", g.name, ok ? "could not write the card" : "the GBA stopped answering");
		if (!ok) gba_chn = -1;
	}
	free(buf);
}

static void gba_serve_request(void)
{
	gba_info_t g;
	gba_snapshot(&g);
	int r = -1;
	if (gba_chn >= 0) {
		switch (gba_req.op) {
		case GREQ_SAVE_READ: r = g.cart ? link_save_read(gba_chn, g.hdr, gba_req.buf, gba_req.size) : 1; break;
		case GREQ_SAVE_WRITE: r = g.cart ? link_save_write(gba_chn, g.hdr, gba_req.buf, gba_req.size) : 1; break;
		case GREQ_SAVE_CLEAR: r = g.cart ? link_save_write(gba_chn, g.hdr, NULL, gba_req.size) : 1; break;
		case GREQ_BIOS: r = link_bios(gba_chn, gba_req.buf); break;
		}
	}
	gba_req.result = r == 0 ? 0 : r > 0 ? FLIPPY_RESULT_NO_FILE : GBA_RESULT_LINK;
	gba_req.state = 2;
}

static void *gba_thread(void *arg)
{
	u32 last = 0;
	while (!quitting) {
		if (gba_req.state == 1) gba_serve_request();
		else if (gba_want_dump) {
			gba_dumping = 1;
			gba_dump();
			gba_want_dump = 0;
			gba_dumping = 0;
		} else if (!last || now_ms() - last > 3000) {
			gba_poll();
			last = now_ms() ? now_ms() : 1;
		} else usleep(20000);
	}
	return NULL;
}

/* runs one request in the worker; never with st_lock held */
static int gba_request(int op, u8 *buf, u32 size)
{
	if (gba_dumping || gba_want_dump) return GBA_RESULT_BUSY;
	LWP_MutexLock(gba_req_lock);
	gba_req.op = op;
	gba_req.buf = buf;
	gba_req.size = size;
	gba_req.state = 1;
	for (int i = 0; gba_req.state != 2 && i < 6000; i++) usleep(20000);
	int r = gba_req.state == 2 ? gba_req.result : GBA_RESULT_LINK;
	gba_req.state = 0;
	LWP_MutexUnlock(gba_req_lock);
	return r;
}

static void gba_start(void)
{
	LWP_MutexInit(&gba_state, false);
	LWP_MutexInit(&gba_req_lock, false);
	lwp_t th;
	start_thread_prio(&th, gba_thread, NULL, 64 * 1024, 20, "the GBA link");
}

/* ---------- the folder ---------- */

enum { GBA_ROM = 1, GBA_SAV, GBA_BIOS };

static int gba_which(const char *name, const gba_info_t *g)
{
	char n[64];
	if (!strcasecmp(name, GBA_BIOS_NAME)) return GBA_BIOS;
	if (!g->cart) return 0;
	snprintf(n, sizeof(n), "%s.gba", g->name);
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
		snprintf(n, sizeof(n), "%s.gba", g.name);
		if (dirlist_add(dl, n, 0, g.romsize, 2026, 1, 1) < 0) return -1;
		snprintf(n, sizeof(n), "%s.sav", g.name);
		if (g.savesize && dirlist_add(dl, n, 0, g.savesize, 2026, 1, 1) < 0) return -1;
	}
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
	vf->fd = kind;
	vf->mem = NULL;
	if (!kind) return write ? FLIPPY_RESULT_DENIED : FLIPPY_RESULT_NO_FILE;
	if (kind == GBA_SAV && write) {                             /* collected here, written on close */
		if (offset) return FLIPPY_RESULT_DENIED;
		vf->mem = memalign(32, 0x20000);
		if (!vf->mem) return FLIPPY_RESULT_NOT_ENOUGH_CORE;
		vf->mcap = 0x20000;
		vf->size = 0;
		return 0;
	}
	if (write) return FLIPPY_RESULT_DENIED;                    /* the ROM and BIOS are read only */
	if (kind == GBA_ROM) { vf->size = g.romsize; return 0; }
	u32 n = kind == GBA_SAV ? g.savesize : GBA_BIOS_SIZE;
	u8 *buf = memalign(32, n);
	if (!buf) return FLIPPY_RESULT_NOT_ENOUGH_CORE;
	char bios[PATH_MAX_LEN];
	int have = kind == GBA_BIOS && !gba_cache_path(GBA_BIOS_NAME, bios) && !gba_load_file(bios, buf, n);
	if (!have) {
		ST_UNLOCK();
		int r = gba_request(kind == GBA_SAV ? GREQ_SAVE_READ : GREQ_BIOS, buf, n);
		ST_LOCK();
		if (r) { free(buf); return r; }
		if (kind == GBA_BIOS && !gba_cache_path(GBA_BIOS_NAME, bios)) {
			static flippyfileinfo fi ATTRIBUTE_ALIGN(32);
			vfile cf;
			if (!x_open(bios, &cf, &fi, 1, 0)) { x_write(&cf, buf, n, 0); x_close(&cf); }
		}
	}
	vf->mem = buf;
	vf->mcap = vf->size = n;
	return 0;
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
	gba_info_t g;
	gba_snapshot(&g);
	char path[PATH_MAX_LEN];
	if (!gba_rom_cached(&g, path)) {
		if (gba_cache_path(g.cache, path) || strlen(path) + 5 >= sizeof(path)) return -1;
		strcat(path, ".part");
		if (!gba_dumping) { gba_dump_failed = 0; gba_dumped = 0; gba_want_dump = 1; }
		ST_UNLOCK();
		u32 seen = gba_dumped, still = 0;
		while ((gba_want_dump || gba_dumping) && gba_dumped < off + len && still < 6000) {   /* 2 minutes without progress: give up */
			usleep(20000);
			if (gba_dumped != seen) { seen = gba_dumped; still = 0; } else still++;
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

/* a save on the cartridge is replaced or cleared only after a backup of the old one */
static int gba_change_save(const gba_info_t *g, const u8 *data)
{
	u8 *old = memalign(32, g->savesize);
	if (!old) return FLIPPY_RESULT_NOT_ENOUGH_CORE;
	ST_UNLOCK();
	int r = gba_request(GREQ_SAVE_READ, old, g->savesize);
	ST_LOCK();
	char n[64];
	snprintf(n, sizeof(n), "%s.sav", g->name);
	if (!r && cfg.mc_backup && backup_save("gba", n, old, g->savesize)) r = MC_RESULT_NO_BACKUP;
	free(old);
	if (r) return r;
	ST_UNLOCK();
	r = gba_request(data ? GREQ_SAVE_WRITE : GREQ_SAVE_CLEAR, (u8 *)data, g->savesize);
	ST_LOCK();
	if (!r) say("GBA: save of %s %s%s\n", g->name, data ? "written" : "cleared", cfg.mc_backup ? " (old one in the backups folder)" : "");
	return r;
}

static int gba_close(vfile *vf)
{
	int r = 0;
	if (vf->fd == GBA_SAV && vf->mwrite && vf->mem) {
		gba_info_t g;
		gba_snapshot(&g);
		if (!g.cart || !g.savesize) r = FLIPPY_RESULT_NO_FILE;
		else if (vf->size != g.savesize) r = GBA_RESULT_SIZE;
		else r = gba_change_save(&g, vf->mem);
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
	return gba_change_save(&g, NULL);
}
