/*
 * memcard_impl.h - memory cards as folders /mca and /mcb, saves shown as .gci (included into main.c).
 * Saves are backed up to /<card>/.gcremote/backups before delete or replace. Runs with st_lock held.
 */

#include <ogc/card.h>

#define MC_BLOCK      8192
#define MC_MAX_SIZE   (64 + 2043 * MC_BLOCK)     /* the biggest card */

#define MC_RESULT_NO_BACKUP 90           /* refused: the backup copy could not be made */

static u8 *mc_work[2];                         /* CARD_Mount work areas, 32-byte aligned */
static int mc_inited;

static int mc_chan(int dev) { return devices[dev].name[2] == 'a' ? 0 : 1; }

/* the SD slot device that shares this memory card slot */
static int mc_sd_dev(int dev) { return mc_chan(dev) == 0 ? 1 : 2; }

static int mc_try_mount(int dev)
{
	int chn = mc_chan(dev);
	if (devices[mc_sd_dev(dev)].mounted) return 0;        /* an SD Gecko is in that slot */
	if (!mc_inited) { CARD_Init("GCRM", "00"); mc_inited = 1; }
	if (!mc_work[chn]) mc_work[chn] = memalign(32, CARD_WORKAREA);
	if (!mc_work[chn]) return 0;
	s32 mem = 0, sect = 0;
	if (CARD_ProbeEx(chn, &mem, &sect) < 0) return 0;
	int r = CARD_Mount(chn, mc_work[chn], NULL);
	if (r != CARD_ERROR_READY && r != CARD_ERROR_BROKEN && r != CARD_ERROR_ENCODING) return 0;
	return 1;
}

static void mc_unmount(int dev)
{
	CARD_Unmount(mc_chan(dev));
}

/* Dolphin-style name; characters a file name cannot have become _ */
static void mc_name(const card_dir *d, char *out, int max)
{
	char fn[CARD_FILENAMELEN + 1];
	memcpy(fn, d->filename, CARD_FILENAMELEN);
	fn[CARD_FILENAMELEN] = 0;
	for (char *p = fn; *p; p++) if (*p == '/' || *p == '\\' || *p == ':' || *p == '*' || *p == '?' || *p == '"' || *p == '<' || *p == '>' || *p == '|' || (u8)*p < 32) *p = '_';
	snprintf(out, max, "%.2s-%.4s-%s.gci", d->company, d->gamecode, fn);
}

/* finds a save by its .gci name; 0 when found */
static int mc_find(int dev, const char *name, card_dir *out)
{
	card_dir d;
	int chn = mc_chan(dev);
	int r = CARD_FindFirst(chn, &d, true);
	while (r == CARD_ERROR_READY) {
		char n[80];
		mc_name(&d, n, sizeof(n));
		if (!strcasecmp(n, name)) { *out = d; return 0; }
		r = CARD_FindNext(&d);
	}
	return -1;
}

static s64 mc_filesize(int dev, const char *name)
{
	card_dir d;
	return mc_find(dev, name, &d) ? -1 : (s64)(64 + d.filelen);
}

static int mc_listdir(int dev, dirlist *dl)
{
	card_dir d;
	int chn = mc_chan(dev);
	int r = CARD_FindFirst(chn, &d, true);
	while (r == CARD_ERROR_READY) {
		char n[80];
		card_stat st;
		int y = 2000, m = 1, day = 1;
		mc_name(&d, n, sizeof(n));
		if (CARD_GetStatus(chn, d.fileno, &st) == CARD_ERROR_READY) {
			time_t t = (time_t)st.time + DIFF_SEC_1970_2000_MC;
			struct tm tmv;
			if (gmtime_r(&t, &tmv)) { y = tmv.tm_year + 1900; m = tmv.tm_mon + 1; day = tmv.tm_mday; }
		}
		if (dirlist_add(dl, n, 0, 64 + (u64)d.filelen, y, m, day) < 0) return -1;
		r = CARD_FindNext(&d);
	}
	return 0;
}

static void put16(u8 *p, u16 v) { p[0] = v >> 8; p[1] = v; }
static void put32(u8 *p, u32 v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static u16 get16(const u8 *p) { return p[0] << 8 | p[1]; }
static u32 get32(const u8 *p) { return (u32)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

/* ---------- backups ---------- */

static flippyfileinfo bk_fi ATTRIBUTE_ALIGN(32);

/* the card for settings and backups: the one gcremote was started from, else the first card */
static int home_dev(void)
{
	if (launch_dev >= 0 && launch_dev < NDEV && devices[launch_dev].mounted && devices[launch_dev].kind != DEV_MEMCARD) return launch_dev;
	for (int i = 0; i < NDEV; i++) if (devices[i].mounted && devices[i].kind != DEV_MEMCARD) return i;
	return -1;
}

/* sets the FAT hidden attribute on a folder (SD cards; the FlippyDrive API has no attributes) */
static void hide_dir(const char *path)
{
#ifndef GCREMOTE_HOST
	char rest[PATH_MAX_LEN], fp[PATH_MAX_LEN + 8];
	int dev = split_path(path, rest);
	if (dev < 0 || devices[dev].kind != DEV_FAT) return;
	fat_path(dev, rest, fp, sizeof(fp));
	int a = FAT_getAttr(fp);
	if (a >= 0 && !(a & ATTR_HIDDEN)) FAT_setAttr(fp, a | ATTR_HIDDEN);
#else
	(void)path;
#endif
}

static int bk_mkdir(const char *path)
{
	return x_isdir(path) || !x_mkdir(path) ? 0 : -1;
}

/* Saves data as /<card>/.gcremote/backups/<sub>/<date>-<time>-<name>. 0 when the copy is on
 * the card with the right size. Caller holds st_lock. */
static int backup_save(const char *sub, const char *name, const u8 *data, u32 n)
{
	int b = home_dev();
	if (b < 0) { say("Backup: no SD card to keep it on\n"); return -1; }
	char dir[96], path[PATH_MAX_LEN];
	snprintf(dir, sizeof(dir), "/%s/%s", devices[b].name, conf_dir);
	int fresh = !x_isdir(dir);
	if (bk_mkdir(dir)) return -1;
	if (fresh) hide_dir(dir);
	snprintf(dir, sizeof(dir), "/%s/%s/backups", devices[b].name, conf_dir);
	if (bk_mkdir(dir)) return -1;
	snprintf(dir, sizeof(dir), "/%s/%s/backups/%s", devices[b].name, conf_dir, sub);
	if (bk_mkdir(dir)) return -1;
	time_t now = time(NULL);                     /* the console's clock runs on local time */
	struct tm tmv;
	gmtime_r(&now, &tmv);
	for (int k = 1; ; k++) {
		char extra[8] = "";
		if (k > 1) snprintf(extra, sizeof(extra), "-%d", k);
		if (snprintf(path, sizeof(path), "%s/%04d%02d%02d-%02d%02d%02d%s-%s", dir, tmv.tm_year + 1900, tmv.tm_mon + 1,
		             tmv.tm_mday, tmv.tm_hour, tmv.tm_min, tmv.tm_sec, extra, name) >= (int)sizeof(path)) return -1;
		if (!x_exists(path)) break;
		if (k == 50) return -1;
	}
	vfile vf;
	if (x_open(path, &vf, &bk_fi, 1, 0)) return -1;
	int r = 0;
	for (u32 off = 0; off < n && !r; off += 65536)
		r = x_write(&vf, data + off, n - off > 65536 ? 65536 : n - off, off);
	if (x_close(&vf)) r = -1;
	if (!r && x_filesize(path) != (s64)n) r = -1;
	if (r) { x_delete(path); say("Backup: could not write %s\n", path); return -1; }
	say("Backup saved: %s\n", path);
	return 0;
}

/* reads a whole save into vf->mem as a .gci */
static int mc_open_read(int dev, const char *name, vfile *vf)
{
	card_dir d;
	card_stat st;
	card_file f;
	int chn = mc_chan(dev);
	u8 attr = 0;
	if (mc_find(dev, name, &d)) return FLIPPY_RESULT_NO_FILE;
	if (CARD_GetStatus(chn, d.fileno, &st) != CARD_ERROR_READY) return FLIPPY_RESULT_DISK_ERR;
	CARD_GetAttributes(chn, d.fileno, &attr);
	u32 total = 64 + d.filelen;
	u8 *mem = memalign(32, (total + 31) & ~31);
	if (!mem) return FLIPPY_RESULT_NOT_ENOUGH_CORE;
	u8 *h = mem;
	memset(h, 0xFF, 64);
	memcpy(h + 0x00, d.gamecode, 4);
	memcpy(h + 0x04, d.company, 2);
	h[0x06] = 0xFF;
	h[0x07] = st.banner_fmt;
	memcpy(h + 0x08, d.filename, CARD_FILENAMELEN);
	put32(h + 0x28, st.time);
	put32(h + 0x2C, st.icon_addr);
	put16(h + 0x30, st.icon_fmt);
	put16(h + 0x32, st.icon_speed);
	h[0x34] = attr;
	h[0x35] = 0;
	put16(h + 0x36, 5);                                      /* first block: not meaningful outside the card */
	put16(h + 0x38, d.filelen / MC_BLOCK);
	put16(h + 0x3A, 0xFFFF);
	put32(h + 0x3C, st.comment_addr);
	if (CARD_OpenEntry(chn, &d, &f) != CARD_ERROR_READY) { free(mem); return FLIPPY_RESULT_DISK_ERR; }
	int bad = 0;
	for (u32 off = 0; off < d.filelen && !bad; off += MC_BLOCK)
		if (CARD_Read(&f, mem + 64 + off, MC_BLOCK, off) != CARD_ERROR_READY) bad = 1;
	CARD_Close(&f);
	if (bad) { free(mem); return FLIPPY_RESULT_DISK_ERR; }
	vf->mem = mem;
	vf->mcap = total;
	vf->size = total;
	return 0;
}

/* an upload collects the .gci in memory; it reaches the card on close */
static int mc_open_write(int dev, const char *name, vfile *vf)
{
	vf->mem = memalign(32, MC_MAX_SIZE);
	if (!vf->mem) return FLIPPY_RESULT_NOT_ENOUGH_CORE;
	vf->mcap = MC_MAX_SIZE;
	vf->size = 0;
	return 0;
}

/* .gcs and .sav are a .gci behind an extra header; .sav also has some fields byte-swapped
 * (the same conversion Dolphin does on import). */
static void mc_convert(vfile *vf)
{
	u32 skip = 0;
	if (!strcasecmp(vf->mext, ".gcs")) skip = 0x110;
	else if (!strcasecmp(vf->mext, ".sav")) skip = 0x80;
	if (!skip || vf->size < skip + 64) return;
	memmove(vf->mem, vf->mem + skip, vf->size - skip);
	vf->size -= skip;
	if (!strcasecmp(vf->mext, ".sav")) {
		u8 *h = vf->mem, t;
		t = h[0x06]; h[0x06] = h[0x07]; h[0x07] = t;           /* banner flags and the unused byte */
		for (int i = 0x2C; i < 0x40; i += 2) { t = h[i]; h[i] = h[i + 1]; h[i + 1] = t; }
	}
}

/* puts a .gci (already checked) on the card as a new save; 0, DENIED (no room) or DISK_ERR */
static int mc_write_gci(int chn, const u8 *h, u32 n, const char *nm)
{
	card_dir d;
	memset(&d, 0, sizeof(d));
	d.chn = chn;
	d.filelen = n - 64;
	d.permissions = h[0x34];
	memcpy(d.filename, h + 0x08, CARD_FILENAMELEN);
	memcpy(d.gamecode, h, 4);
	memcpy(d.company, h + 4, 2);
	d.showall = true;
	card_file f;
	int r = CARD_CreateEntry(chn, &d, &f);
	if (r == CARD_ERROR_INSSPACE || r == CARD_ERROR_NOENT) { say("Memory card: not enough room for %s\n", nm); return FLIPPY_RESULT_DENIED; }
	if (r != CARD_ERROR_READY) return FLIPPY_RESULT_DISK_ERR;
	for (u32 off = 0; off < d.filelen && !r; off += MC_BLOCK)
		if (CARD_Write(&f, h + 64 + off, MC_BLOCK, off) != CARD_ERROR_READY) r = 1;
	card_stat st;
	if (!r && CARD_GetStatus(chn, f.filenum, &st) == CARD_ERROR_READY) {
		st.banner_fmt = h[0x07];
		st.time = get32(h + 0x28);
		st.icon_addr = get32(h + 0x2C);
		st.icon_fmt = get16(h + 0x30);
		st.icon_speed = get16(h + 0x32);
		st.comment_addr = get32(h + 0x3C);
		if (CARD_SetStatus(chn, f.filenum, &st) != CARD_ERROR_READY) r = 1;
		CARD_SetAttributes(chn, f.filenum, h[0x34]);
	}
	CARD_Close(&f);
	if (r) { CARD_DeleteEntry(chn, &d); return FLIPPY_RESULT_DISK_ERR; }
	return 0;
}

/* a copy of the save in the backups folder; 0 when it is safely there */
static int mc_backup(int dev, const char *nm, const vfile *cur)
{
	return backup_save(mc_chan(dev) ? "mcb" : "mca", nm, cur->mem, (u32)cur->size);
}

static int mc_close_write(int dev, vfile *vf)
{
	int chn = mc_chan(dev);
	mc_convert(vf);
	const u8 *h = vf->mem;
	u32 n = (u32)vf->size;
	if (n < 64 + MC_BLOCK || (n - 64) % MC_BLOCK || get16(h + 0x38) != (n - 64) / MC_BLOCK) {
		say("Memory card: not a .gci file (%u bytes)\n", n);
		return FLIPPY_RESULT_INVALID_PARAMETER;
	}
	char nm[80];
	card_dir d, existing;
	memset(&d, 0, sizeof(d));
	memcpy(d.filename, h + 0x08, CARD_FILENAMELEN);
	memcpy(d.gamecode, h, 4);
	memcpy(d.company, h + 4, 2);
	mc_name(&d, nm, sizeof(nm));
	if (mc_find(dev, nm, &existing)) {
		int r = mc_write_gci(chn, h, n, nm);
		if (!r) say("Memory card %c: imported %s\n", chn ? 'B' : 'A', nm);
		return r;
	}
	/* replacing a save: keep a copy first, and put the old one back if the new one fails */
	vfile old = { 0 };
	int r = mc_open_read(dev, nm, &old);
	if (r) return r;
	if (mc_backup(dev, nm, &old)) { free(old.mem); return MC_RESULT_NO_BACKUP; }
	r = CARD_DeleteEntry(chn, &existing);
	if (r != CARD_ERROR_READY) { free(old.mem); return r == CARD_ERROR_NOPERM ? FLIPPY_RESULT_DENIED : FLIPPY_RESULT_DISK_ERR; }
	r = mc_write_gci(chn, h, n, nm);
	if (r) {
		int r2 = mc_write_gci(chn, old.mem, (u32)old.size, nm);
		say("Memory card %c: replacing %s failed, old save %s\n", chn ? 'B' : 'A', nm, r2 ? "NOT put back (it is in the backups folder)" : "put back");
	} else say("Memory card %c: replaced %s (old one in the backups folder)\n", chn ? 'B' : 'A', nm);
	free(old.mem);
	return r;
}

static int mc_delete(int dev, const char *name)
{
	card_dir d;
	char nm[80];
	if (mc_find(dev, name, &d)) return FLIPPY_RESULT_NO_FILE;
	mc_name(&d, nm, sizeof(nm));
	vfile cur = { 0 };
	int r = mc_open_read(dev, nm, &cur);
	if (r) return r;
	r = mc_backup(dev, nm, &cur);
	free(cur.mem);
	if (r) return MC_RESULT_NO_BACKUP;             /* no copy, no delete */
	r = CARD_DeleteEntry(mc_chan(dev), &d);
	return r == CARD_ERROR_READY ? 0 : r == CARD_ERROR_NOPERM ? FLIPPY_RESULT_DENIED : FLIPPY_RESULT_DISK_ERR;
}
