/*
 * memcard_impl.h - memory cards as folders (DEVN_MEMCARD_A and DEVN_MEMCARD_B in devnames.h), saves shown as .gci (included into main.c).
 * card.raw is the whole card as a Dolphin raw image; uploading any .raw imports its saves.
 * Saves are backed up to /<card>/.gcremote/backups before delete or replace. Runs with st_lock held.
 */

#include <ogc/card.h>

#define MC_BLOCK      8192
#define MC_MAX_SIZE   (64 + 2043 * MC_BLOCK)     /* the biggest card */
#define MC_RAW_NAME   "card.raw"
#define MC_RAW_MAX    (2048 * MC_BLOCK)
#define MC_DIRLEN     127
#define MC_KEEP_MAX   (2u << 20)            /* the most of replaced saves a raw import keeps in memory for putting them back */

static u8 *mc_work[2];                         /* CARD_Mount work areas, 32-byte aligned */
static int mc_inited;

/* the subject of every line about a memory card: its device label from devnames.h */
#define MC_FOLDER(chn) ((chn) ? DEVN_MEMCARD_B : DEVN_MEMCARD_A)
static int mc_chan(int dev) { return devices[dev].name[2] == 'a' ? 0 : 1; }

/* CARD_Mount waits for ever when the card never finishes (a locked card, a DSP that does not answer): started here
 * and waited for a limited time. A mount that is cut off is undone; the work area stays, the library may still write to it,
 * and the slot is left alone until the next start (its callbacks may still run and hold the bus: a second mount would
 * start on top of them). */
#define MC_MOUNT_MS 6000
#define MC_MOUNT_TIMEOUT (-1000)
/* the library calls this (from the interrupt) when the card is taken out: a swap quicker than the rescan is noticed by it, the
 * slot would still look the same (a card in it, the same size) */
static void mc_detach_cb(s32 chn, s32 result) { (void)result; if (chn >= 0 && chn < 2) atomic_store(&mc_detached[chn], 1); }

static int mc_mount_bounded(int chn, void *work)
{
	atomic_store(&mc_detached[chn], 0);
#ifdef GCREMOTE_HOST
	return CARD_Mount(chn, work, mc_detach_cb);
#else
	int r = CARD_MountAsync(chn, work, mc_detach_cb, NULL);
	if (r < 0) return r;
	u32 t0 = now_ms();
	while ((r = CARD_GetErrorCode(chn)) == CARD_ERROR_BUSY) {
		if ((u32)(now_ms() - t0) >= MC_MOUNT_MS) { CARD_Unmount(chn); return MC_MOUNT_TIMEOUT; }
		usleep(5000);
	}
	return r;
#endif
}

static int mc_try_mount(int dev)
{
	int chn = mc_chan(dev);
	if (probe_block(dev)) return 0;                     /* an SD Gecko or MMCE is in that slot */
	if (!mc_inited) { CARD_Init("GCRM", "00"); mc_inited = 1; }
	if (!mc_work[chn]) mc_work[chn] = memalign(32, CARD_WORKAREA);
	if (!mc_work[chn]) return 0;
	s32 mem = 0, sect = 0;
	if (CARD_ProbeEx(chn, &mem, &sect) < 0) return 0;
	int r = mc_mount_bounded(chn, mc_work[chn]);
	if (r == MC_MOUNT_TIMEOUT) {
		dev_dead[dev] = 1;
		{ char tm[24]; log_err(MC_FOLDER(chn), "did not finish mounting in %s, left alone until the next start", fmt_time(tm, MC_MOUNT_MS)); }
		return 0;
	}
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

/* finds a save by its .gci name; 0 when found. The name is made from the card's name with characters a file name cannot have turned
 * into _ (mc_name), so two saves can have the same one, or differ only in letter case: the exact name wins, and when it is still not
 * clear which save is meant none is found, so nothing is replaced or deleted by a name that fits two saves. */
static int mc_find(int dev, const char *name, card_dir *out)
{
	card_dir d, first, exact;
	int chn = mc_chan(dev), hits = 0, exact_hits = 0;
	memset(&first, 0, sizeof(first));
	memset(&exact, 0, sizeof(exact));
	int r = CARD_FindFirst(chn, &d, true);
	while (r == CARD_ERROR_READY) {
		char n[80];
		mc_name(&d, n, sizeof(n));
		if (!strcasecmp(n, name)) {
			if (!hits++) first = d;
			if (!strcmp(n, name) && !exact_hits++) exact = d;
		}
		r = CARD_FindNext(&d);
	}
	if (exact_hits == 1) { *out = exact; return 0; }
	if (!exact_hits && hits == 1) { *out = first; return 0; }
	if (hits > 1) log_warn(MC_FOLDER(chn), "more than one save is called %s, it is not touched", name);
	return -1;
}

/* card size in blocks, system blocks included; 0 if it is not a size Dolphin's raw format has */
static u32 mc_card_blocks(int dev)
{
	s32 mem = 0, sect = 0;
	if (CARD_ProbeEx(mc_chan(dev), &mem, &sect) < 0 || sect != MC_BLOCK) return 0;
	for (u32 mb = 4; mb <= 128; mb *= 2) if ((u32)mem == mb) return mb * 16;
	return 0;
}

/* Space usable by saves; the first five blocks belong to the card. */
static int mc_space(int dev, u32 *total, u32 *free)
{
	u32 blocks = mc_card_blocks(dev), used = 0;
	if (blocks <= 5) return -1;
	card_dir d;
	int r = CARD_FindFirst(mc_chan(dev), &d, true);
	while (r == CARD_ERROR_READY) {
		used += (d.filelen + MC_BLOCK - 1) / MC_BLOCK;
		r = CARD_FindNext(&d);
	}
	if (r != CARD_ERROR_NOFILE) return -1;
	*total = blocks - 5;
	*free = used < *total ? *total - used : 0;
	return 0;
}

static s64 mc_filesize(int dev, const char *name)
{
	card_dir d;
	if (!strcasecmp(name, MC_RAW_NAME)) { u32 b = mc_card_blocks(dev); return b ? (s64)b * MC_BLOCK : -1; }
	return mc_find(dev, name, &d) ? -1 : (s64)(64 + d.filelen);
}

static int mc_listdir(int dev, dirlist *dl)
{
	card_dir d;
	int chn = mc_chan(dev);
	u32 blocks = mc_card_blocks(dev);
	if (blocks) {
		time_t now = time(NULL);
		struct tm tmv;
		gmtime_r(&now, &tmv);
		if (dirlist_add(dl, MC_RAW_NAME, 0, (u64)blocks * MC_BLOCK, tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday) < 0) return -1;
	}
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

static int home_dev(void)
{
	return data_dev >= 0 && devices[data_dev].mounted ? data_dev : -1;
}

static int fat_space(int dev, u64 *total, u64 *free);

/* is d the FlippyDrive while the disc holds the shared bus? Then every FlippyDrive call answers "busy". */
static int dev_busy(int d)
{
	return d >= 0 && devices[d].kind == DEV_FLIPPY && !di_flippy_ok();
}

/* the device for a new backup or cache file of `need` bytes: home_dev(), except while that is the FlippyDrive and the disc
 * holds the bus: then the first SD card that is there with room (1 MiB more than needed). Without such a card it stays the
 * FlippyDrive, and the call fails as busy. Existing backups are not moved. Caller holds st_lock. */
static int work_dev(u64 need)
{
	int h = home_dev();
	if (!dev_busy(h)) return h;
	for (int d = 1; d <= 3; d++) {
		u64 total, free;
		if (devices[d].mounted && devices[d].kind == DEV_FAT && !fat_space(d, &total, &free) && free >= need + (1u << 20)) return d;
	}
	return h;
}

/* set by the last backup_save / mc_temp_copy: it failed because the FlippyDrive was busy with the disc and no SD card had room */
static int bk_busy_why;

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
/* a backup's name is "YYYYMMDD-HHMMSS-<name>", or "YYYYMMDD-HHMMSS-<k>-<name>" for the k-th in one second.
 * Returns k (1 for the plain form), or 0 when e is not a backup of the save called name. */
static int bk_number_of(const char *rest, const char *name)
{
	if (!strcmp(rest, name)) return 1;
	int k = 0, n = 0;
	while (isdigit((u8)rest[n])) k = k * 10 + rest[n++] - '0';
	return n && k > 1 && rest[n] == '-' && !strcmp(rest + n + 1, name) ? k : 0;
}

/* Backups of a cartridge save are named "<title> [<fingerprint>].sav"; before the fingerprint they were "<title>.sav":
 * those older ones count for the "unchanged since the newest" check only (retention never deletes them: a hack can share
 * its original's title). */
static int bk_number(const char *e, const char *name)
{
	for (int i = 0; i < 15; i++)
		if (i == 8 ? e[i] != '-' : !isdigit((u8)e[i])) return 0;
	if (e[15] != '-') return 0;
	const char *rest = e + 16;
	int k = bk_number_of(rest, name);
	size_t nl = strlen(name);
	if (!k && nl > 15 && !strcmp(name + nl - 4, ".sav") && name[nl - 15] == ' ' && name[nl - 14] == '[' && name[nl - 5] == ']') {
		int hex = 1;
		for (int i = nl - 13; i < (int)nl - 5; i++) if (!isxdigit((u8)name[i])) hex = 0;
		if (hex) {
			char old[PATH_MAX_LEN];
			snprintf(old, sizeof(old), "%.*s.sav", (int)nl - 15, name);
			k = bk_number_of(rest, old);
		}
	}
	return k;
}

/* < 0 when a is older than b */
static int bk_order(const char *a, const char *b, const char *name)
{
	int c = strncmp(a, b, 15);
	return c ? c : bk_number(a, name) - bk_number(b, name);
}

/* the backups of one save in dir ("<date>-<time>[-k]-<name>"), oldest first; the caller frees the list */
static int bk_list(const char *dir, const char *name, dirlist *out)
{
	dirlist dl = { 0 };
	memset(out, 0, sizeof(*out));
	if (x_listdir(dir, &dl) < 0) return -1;
	for (int i = 0; i < dl.n; i++)
		if (!dl.e[i].isdir && bk_number(dl.e[i].name, name)) dirlist_add(out, dl.e[i].name, 0, dl.e[i].size, 0, 0, 0);
	free(dl.e);
	for (int i = 1; i < out->n; i++)                           /* oldest first */
		for (int k = i; k > 0 && bk_order(out->e[k - 1].name, out->e[k].name, name) > 0; k--) {
			fentry t = out->e[k]; out->e[k] = out->e[k - 1]; out->e[k - 1] = t;
		}
	return 0;
}

/* 1 when the file holds exactly these n bytes */
static int bk_same(const char *path, const u8 *data, u32 n)
{
	vfile vf;
	static u8 chunk[4096] ATTRIBUTE_ALIGN(32);
	if (x_filesize(path) != (s64)n || x_open(path, &vf, &bk_fi, 0, 0)) return 0;
	int same = 1;
	for (u32 off = 0; off < n && same; off += sizeof(chunk)) {
		u32 k = n - off > sizeof(chunk) ? sizeof(chunk) : n - off;
		same = !x_read(&vf, chunk, k, off) && !memcmp(chunk, data + off, k);
	}
	x_close(&vf);
	return same;
}

/* the time in the first 15 characters of a backup's name ("YYYYMMDD-HHMMSS"), as seconds like gmtime_r gives them */
static time_t bk_stamp_time(const char *e)
{
	int v[6], pos[6] = { 0, 4, 6, 9, 11, 13 }, len[6] = { 4, 2, 2, 2, 2, 2 };
	for (int i = 0; i < 6; i++) {
		v[i] = 0;
		for (int k = 0; k < len[i]; k++) v[i] = v[i] * 10 + (e[pos[i] + k] - '0');
	}
	int y = v[0] - (v[1] <= 2), era = (y >= 0 ? y : y - 399) / 400, yoe = y - era * 400;
	int doy = (153 * (v[1] + (v[1] > 2 ? -3 : 9)) + 2) / 5 + v[2] - 1, doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
	return (time_t)(era * 146097 + doe - 719468) * 86400 + v[3] * 3600 + v[4] * 60 + v[5];
}

static int backup_save(const char *sub, const char *name, const u8 *data, u32 n)
{
	int b = work_dev(n);
	bk_busy_why = dev_busy(b);
	if (b < 0) { log_warn(LS_BACKUP, "no writable device for the backup"); return -1; }
	char dir[96], path[PATH_MAX_LEN];
	snprintf(dir, sizeof(dir), "/%s/%s", devices[b].folder, conf_dir);
	int fresh = !x_isdir(dir);
	if (bk_mkdir(dir)) return -1;
	if (fresh) hide_dir(dir);
	snprintf(dir, sizeof(dir), "/%s/%s/backups", devices[b].folder, conf_dir);
	if (bk_mkdir(dir)) return -1;
	snprintf(dir, sizeof(dir), "/%s/%s/backups/%s", devices[b].folder, conf_dir, sub);
	if (bk_mkdir(dir)) return -1;
	dirlist old;
	bk_list(dir, name, &old);
	if (old.n) {                                  /* the same as the newest backup: no new copy */
		snprintf(path, sizeof(path), "%s/%s", dir, old.e[old.n - 1].name);
		if (bk_same(path, data, n)) { log_info(LS_BACKUP, "%s unchanged, no new copy (same as %s)", name, old.e[old.n - 1].name); free(old.e); return 0; }
	}
	time_t now = time(NULL);                     /* the console's clock runs on local time */
	if (old.n) {                                  /* a clock that went back (battery, a wrong time that was corrected) must not make a new backup look older than the ones before: the names sort the backups, and the oldest are deleted */
		time_t newest = bk_stamp_time(old.e[old.n - 1].name);
		if (now < newest) now = newest + 1;
	}
	struct tm tmv;
	gmtime_r(&now, &tmv);
	for (int k = 1; ; k++) {
		char extra[8] = "";
		if (k > 1) snprintf(extra, sizeof(extra), "-%d", k);
		if (snprintf(path, sizeof(path), "%s/%04d%02d%02d-%02d%02d%02d%s-%s", dir, tmv.tm_year + 1900, tmv.tm_mon + 1,
		             tmv.tm_mday, tmv.tm_hour, tmv.tm_min, tmv.tm_sec, extra, name) >= (int)sizeof(path)) return -1;
		if (!x_exists(path)) break;
		if (k == 50) { free(old.e); return -1; }
	}
	vfile vf;
	if (x_open(path, &vf, &bk_fi, 1, 0)) { free(old.e); return -1; }
	int r = 0;
	for (u32 off = 0; off < n && !r; off += 65536)
		r = x_write(&vf, data + off, n - off > 65536 ? 65536 : n - off, off);
	if (x_close(&vf)) r = -1;
	if (!r && x_filesize(path) != (s64)n) r = -1;
	if (r) { x_delete(path); free(old.e); log_err(LS_BACKUP, "could not write %s", path); return -1; }
	log_info(LS_BACKUP, "%s saved in %s", name, dir);
	int own = 0;                                  /* old-style names ("<title>.sav") only count for "unchanged since the newest": a hack and its original can share a title, so they are never deleted here */
	for (int i = 0; i < old.n; i++) own += bk_number_of(old.e[i].name + 16, name) > 0;
	for (int i = 0, excess = own + 1 - cfg.save_keep; cfg.save_keep > 0 && i < old.n && excess > 0; i++) {   /* only the newest ones are kept */
		if (!bk_number_of(old.e[i].name + 16, name)) continue;
		char p2[PATH_MAX_LEN];
		snprintf(p2, sizeof(p2), "%s/%s", dir, old.e[i].name);
		if (!x_delete(p2)) log_info(LS_BACKUP, "removed the old %s", old.e[i].name);
		excess--;
	}
	free(old.e);
	pcb_queue(path);
	return 0;
}

/* reads a whole save as a .gci into a new buffer */
static int mc_read_save(int chn, card_dir *dp, u8 **out, u32 *out_len)
{
	card_dir d = *dp;
	card_stat st;
	card_file f;
	u8 attr = 0;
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
	*out = mem;
	*out_len = total;
	return 0;
}

/* Dolphin / BIOS checksum: big-endian u16 sum and inverted sum, 0xFFFF stored as 0 */
static void mc_sum(const u8 *p, u32 len, u8 *out)
{
	u16 c = 0, i = 0;
	for (u32 k = 0; k < len; k += 2) { u16 v = get16(p + k); c += v; i += v ^ 0xFFFF; }
	put16(out, c == 0xFFFF ? 0 : c);
	put16(out + 2, i == 0xFFFF ? 0 : i);
}

static int mc_sum_ok(const u8 *p, u32 len, const u8 *stored)
{
	u8 t[4];
	mc_sum(p, len, t);
	return !memcmp(t, stored, 4);
}

static u32 mc_image_blocks(s64 size)
{
	if (size < 64 * MC_BLOCK || size > MC_RAW_MAX || size % MC_BLOCK) return 0;
	u32 blocks = size / MC_BLOCK;
	return blocks & (blocks - 1) ? 0 : blocks;
}

/* The five system blocks are enough to inspect the card and locate any save. */
static int mc_raw_tables(const u8 *img, u32 blocks, const u8 **dir_out, const u8 **bat_out)
{
	if (get16(img + 0x22) * 16 != blocks || !mc_sum_ok(img, 0x1FC, img + 0x1FC)) return -1;
	const u8 *dir = img + MC_BLOCK, *dir2 = img + 2 * MC_BLOCK;
	int d1 = mc_sum_ok(dir, 0x1FFC, dir + 0x1FFC), d2 = mc_sum_ok(dir2, 0x1FFC, dir2 + 0x1FFC);
	if (d2 && (!d1 || (s16)get16(dir2 + 0x1FFA) > (s16)get16(dir + 0x1FFA))) dir = dir2;
	const u8 *bat = img + 3 * MC_BLOCK, *bat2 = img + 4 * MC_BLOCK;
	int b1 = mc_sum_ok(bat + 4, MC_BLOCK - 4, bat), b2 = mc_sum_ok(bat2 + 4, MC_BLOCK - 4, bat2);
	if (b2 && (!b1 || (s16)get16(bat2 + 4) > (s16)get16(bat + 4))) bat = bat2;
	if ((!d1 && !d2) || (!b1 && !b2)) return -2;
	*dir_out = dir;
	*bat_out = bat;
	return 0;
}

static int mc_raw_chain(const u8 *e, const u8 *bat, u32 blocks, u16 *map)
{
	u32 nb = get16(e + 0x38), b = get16(e + 0x36);
	if (!nb || nb > blocks - 5) return -1;
	for (u32 k = 0; k < nb; k++) {
		if (b < 5 || b >= blocks) return -1;
		if (map) map[k] = b;
		b = get16(bat + 10 + 2 * (b - 5));
	}
	return b == 0xFFFF ? 0 : -1;
}

struct vmc_save {
	u8 header[64];
	u16 blocks[];
};

static flippyfileinfo vmc_probe;

/* Callers hold st_lock, so transfers can share an aligned scratch sector. */
static u8 vmc_sector[MC_BLOCK] ATTRIBUTE_ALIGN(32);

static int vmc_metadata(vfile *vf, const char *name, dirlist *dl, int prepare, s64 *size)
{
	u32 blocks = mc_image_blocks(vf->size);
	if (!blocks) return FLIPPY_RESULT_INVALID_PARAMETER;
	if (name && !strcasecmp(name, MC_RAW_NAME)) {
		*size = vf->size;
		return 0;
	}
	u8 *img = memalign(32, 5 * MC_BLOCK);
	if (!img) return FLIPPY_RESULT_NOT_ENOUGH_CORE;
	/* Read one block at a time; the bridge gets the same bounded reads as a save transfer. */
	int r = 0;
	for (u32 i = 0; i < 5 && !r; i++)
		if (x_read_file(vf, img + i * MC_BLOCK, MC_BLOCK, i * MC_BLOCK)) r = FLIPPY_RESULT_DISK_ERR;
	const u8 *dir, *bat;
	if (!r && mc_raw_tables(img, blocks, &dir, &bat)) r = FLIPPY_RESULT_INVALID_PARAMETER;
	if (!r && dl && dirlist_add(dl, MC_RAW_NAME, 0, vf->size, 1980, 1, 1) < 0) r = -1;
	int found = 0;
	for (int i = 0; !r && i < MC_DIRLEN; i++) {
		const u8 *e = dir + i * 64;
		if (get32(e) == 0xFFFFFFFF) continue;
		card_dir d = {0};
		memcpy(d.gamecode, e, 4);
		memcpy(d.company, e + 4, 2);
		memcpy(d.filename, e + 8, CARD_FILENAMELEN);
		char filename[80];
		mc_name(&d, filename, sizeof(filename));
		if (strpbrk(filename, "/\\") || (name && strcasecmp(name, filename))) continue;
		if (mc_raw_chain(e, bat, blocks, NULL)) { r = FLIPPY_RESULT_INVALID_PARAMETER; break; }
		u32 nb = get16(e + 0x38);
		s64 bytes = 64 + nb * MC_BLOCK;
		if (!name) {
			time_t t = (time_t)get32(e + 0x28) + DIFF_SEC_1970_2000_MC;
			struct tm tmv;
			if (gmtime_r(&t, &tmv)) r = dirlist_add(dl, filename, 0, bytes, tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday);
			else r = dirlist_add(dl, filename, 0, bytes, 2000, 1, 1);
		} else {
			if (found) { r = FLIPPY_RESULT_INVALID_NAME; break; }  /* ambiguous sanitized names */
			found = 1;
			*size = bytes;
			if (prepare) {
				struct vmc_save *save = malloc(sizeof(*save) + nb * sizeof(save->blocks[0]));
				if (!save) { r = FLIPPY_RESULT_NOT_ENOUGH_CORE; break; }
				memcpy(save->header, e, sizeof(save->header));
				put16(save->header + 0x36, 5);   /* as with a GCI from a physical card */
				mc_raw_chain(e, bat, blocks, save->blocks);
				vf->virtual_save = save;
			}
		}
	}
	free(img);
	return r ? r : name && !found ? FLIPPY_RESULT_NO_FILE : 0;
}

static int vmc_prepare(vfile *vf, const char *name)
{
	s64 size;
	int r = vmc_metadata(vf, name, NULL, 1, &size);
	if (!r) vf->size = size;
	return r;
}

static s64 vmc_filesize(int dev, const char *raw, const char *name)
{
	if (!strcasecmp(name, MC_RAW_NAME)) return x_storage_filesize(dev, raw);
	vfile vf;
	if (x_open_file(dev, raw, &vf, &vmc_probe, 0, 0)) return -1;
	s64 size;
	int r = vmc_metadata(&vf, name, NULL, 0, &size);
	if (x_close_file(&vf) || r) return -1;
	return size;
}

static int vmc_listdir(int dev, const char *raw, dirlist *dl)
{
	vfile vf;
	int r = x_open_file(dev, raw, &vf, &vmc_probe, 0, 0);
	if (r) return r;
	r = vmc_metadata(&vf, NULL, dl, 0, NULL);
	if (x_close_file(&vf) && !r) r = FLIPPY_RESULT_DISK_ERR;
	return r;
}

static int vmc_read(vfile *vf, void *buf, u32 len, u32 off)
{
	if ((u64)off + len > vf->size) return -1;
	u8 *p = buf;
	const struct vmc_save *save = vf->virtual_save;
	if (off < sizeof(save->header)) {
		u32 n = sizeof(save->header) - off;
		if (n > len) n = len;
		memcpy(p, save->header + off, n);
		p += n;
		off += n;
		len -= n;
	}
	if (!len) return 0;
	off -= sizeof(save->header);
	while (len) {
		u32 within = off % MC_BLOCK, n = MC_BLOCK - within;
		if (n > len) n = len;
		if (x_read_file(vf, vmc_sector, MC_BLOCK, (u32)save->blocks[off / MC_BLOCK] * MC_BLOCK)) return -1;
		memcpy(p, vmc_sector + within, n);
		p += n;
		off += n;
		len -= n;
	}
	return 0;
}

/* The whole card as a raw image: the card's own header (it holds the serial that some saves
 * are tied to) when it checks out, a directory and allocation table rebuilt from the saves. */
static int mc_raw_build(int dev, vfile *vf)
{
	int chn = mc_chan(dev);
	u32 blocks = mc_card_blocks(dev);
	if (!blocks) return FLIPPY_RESULT_DISK_ERR;
	u8 *img = memalign(32, blocks * MC_BLOCK);
	if (!img) return FLIPPY_RESULT_NOT_ENOUGH_CORE;
	memset(img, 0xFF, blocks * MC_BLOCK);
	u8 *hdr = img, *dir = img + MC_BLOCK, *bat = img + 3 * MC_BLOCK;
#ifndef GCREMOTE_HOST
	const u8 *w = mc_work[chn];                        /* CARD_Mount reads the system blocks into it */
	if (w && get16(w + 0x22) * 16 == blocks && mc_sum_ok(w, 0x1FC, w + 0x1FC)) memcpy(hdr, w, MC_BLOCK);
	else
#endif
	{
		memset(hdr, 0, 0x26);
		put16(hdr + 0x22, blocks / 16);
		mc_sum(hdr, 0x1FC, hdr + 0x1FC);
	}
	memset(bat + 4, 0, MC_BLOCK - 4);
	u32 next = 5;
	card_dir d;
	int r = CARD_FindFirst(chn, &d, true);
	while (r == CARD_ERROR_READY) {
		u8 *save;
		u32 len, nb = d.filelen / MC_BLOCK;
		int e = mc_read_save(chn, &d, &save, &len);
		if (!e && (d.fileno >= MC_DIRLEN || next + nb > blocks || get16(dir + d.fileno * 64) != 0xFFFF)) { free(save); e = FLIPPY_RESULT_DISK_ERR; }
		if (e) { free(img); return e; }
		u8 *ent = dir + d.fileno * 64;
		memcpy(ent, save, 64);
		put16(ent + 0x36, next);
		for (u32 k = 0; k < nb; k++) {
			memcpy(img + (next + k) * MC_BLOCK, save + 64 + k * MC_BLOCK, MC_BLOCK);
			put16(bat + 10 + 2 * (next + k - 5), k + 1 < nb ? next + k + 1 : 0xFFFF);
		}
		next += nb;
		free(save);
		r = CARD_FindNext(&d);
	}
	put16(dir + 0x1FFA, 0);
	mc_sum(dir, 0x1FFC, dir + 0x1FFC);
	put16(bat + 6, blocks - next);
	put16(bat + 8, next - 1);
	mc_sum(bat + 4, MC_BLOCK - 4, bat);
	memcpy(img + 2 * MC_BLOCK, dir, MC_BLOCK);
	memcpy(img + 4 * MC_BLOCK, bat, MC_BLOCK);
	vf->mem = img;
	vf->mcap = vf->size = blocks * MC_BLOCK;
	return 0;
}

static int mc_open_read(int dev, const char *name, vfile *vf)
{
	card_dir d;
	u8 *mem;
	u32 total;
	if (!strcasecmp(name, MC_RAW_NAME)) return mc_raw_build(dev, vf);
	if (mc_find(dev, name, &d)) return FLIPPY_RESULT_NO_FILE;
	int r = mc_read_save(mc_chan(dev), &d, &mem, &total);
	if (r) return r;
	vf->mem = mem;
	vf->mcap = total;
	vf->size = total;
	return 0;
}

/* an upload collects the .gci (or .raw) in memory; it reaches the card on close */
static int mc_open_write(int dev, const char *name, vfile *vf)
{
	vf->mem = NULL;                                  /* grows as the upload comes in */
	vf->mlen = 0;
	vf->mcap = strcasecmp(vf->mext, ".raw") ? MC_MAX_SIZE : MC_RAW_MAX;
	vf->size = 0;
	return mem_grow(vf, 65536) ? FLIPPY_RESULT_NOT_ENOUGH_CORE : 0;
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

static int vmc_open_write(int dev, const char *raw, const char *name, vfile *vf, u32 offset)
{
	const char *ext = strrchr(name, '.');
	if (offset || !ext || (strcasecmp(ext, ".gci") && strcasecmp(ext, ".gcs") &&
	                       strcasecmp(ext, ".sav") && strcasecmp(ext, ".raw"))) return FLIPPY_RESULT_DENIED;
	*vf = (vfile){ .dev = dev, .fd = -1, .mwrite = 1 };
	snprintf(vf->mext, sizeof(vf->mext), "%s", ext);
	vf->virtual_upload = strdup(raw);
	if (!vf->virtual_upload) return FLIPPY_RESULT_NOT_ENOUGH_CORE;
	int r = mc_open_write(dev, name, vf);
	if (r) free(vf->virtual_upload);
	return r;
}

static void vmc_name(const u8 *e, char out[80])
{
	card_dir d = {0};
	memcpy(d.gamecode, e, 4);
	memcpy(d.company, e + 4, 2);
	memcpy(d.filename, e + 8, CARD_FILENAMELEN);
	mc_name(&d, out, 80);
}

static int mc_check_dolphin_upload(const vfile *vf)
{
	if (vf->size < 64 + MC_BLOCK || (vf->size - 64) % MC_BLOCK ||
	    get32(vf->mem) == 0xFFFFFFFF || get16(vf->mem + 0x38) != (vf->size - 64) / MC_BLOCK)
		return FLIPPY_RESULT_INVALID_PARAMETER;
	if (vf->dolphin_replace) {
		char name[80];
		vmc_name(vf->mem, name);
		if (strcasecmp(name, vf->dolphin_replace)) return FLIPPY_RESULT_INVALID_NAME;
	}
	return 0;
}

static int vmc_validate(const u8 *dir, const u8 *bat, u32 blocks)
{
	u8 used[2048 / 8] = {0};
	for (int i = 0; i < MC_DIRLEN; i++) {
		const u8 *e = dir + i * 64;
		if (get32(e) == 0xFFFFFFFF) continue;
		for (int j = 0; j < i; j++) {
			const u8 *other = dir + j * 64;
			if (!memcmp(e, other, 6) && !strncmp((const char *)e + 8, (const char *)other + 8, 32))
				return FLIPPY_RESULT_INVALID_PARAMETER;
		}
		if (mc_raw_chain(e, bat, blocks, NULL)) return FLIPPY_RESULT_INVALID_PARAMETER;
		for (u32 b = get16(e + 0x36); b != 0xFFFF; b = get16(bat + 10 + 2 * (b - 5))) {
			if (used[b / 8] & (1u << (b % 8))) return FLIPPY_RESULT_INVALID_PARAMETER;
			used[b / 8] |= 1u << (b % 8);
		}
	}
	for (u32 b = 5; b < blocks; b++)
		if (!!get16(bat + 10 + 2 * (b - 5)) != !!(used[b / 8] & (1u << (b % 8))))
			return FLIPPY_RESULT_INVALID_PARAMETER;
	return 0;
}

static int vmc_backup_entry(vfile *src, const char *sub, const u8 *e, const u8 *bat)
{
	if (!cfg.save_backup) return 0;
	char name[80];
	vmc_name(e, name);
	if (strpbrk(name, "/\\")) return FLIPPY_RESULT_INVALID_NAME;
	u32 n = 64 + (u32)get16(e + 0x38) * MC_BLOCK;
	u8 *gci = big_alloc(n);
	if (!gci) return FLIPPY_RESULT_NOT_ENOUGH_CORE;
	memcpy(gci, e, 64);
	put16(gci + 0x36, 5);
	u32 off = 64;
	int r = 0;
	for (u32 b = get16(e + 0x36); !r && b != 0xFFFF; b = get16(bat + 10 + 2 * (b - 5)), off += MC_BLOCK) {
		if (x_read_file(src, vmc_sector, MC_BLOCK, b * MC_BLOCK)) r = FLIPPY_RESULT_DISK_ERR;
		else memcpy(gci + off, vmc_sector, MC_BLOCK);
	}
	if (!r && backup_save(sub, name, gci, n)) r = MC_RESULT_NO_BACKUP;
	free(gci);
	return r;
}

struct vmc_edit {
	vfile *src;
	u8 *dir, *bat;
	u32 blocks;
	const u8 **payload;
	const char *backup;
	int changed;
};

static int vmc_edit_entry(struct vmc_edit *ed, const u8 *incoming, const u8 *data, const u8 *in_bat, const char *remove)
{
	int found = -1, empty = -1;
	for (int i = 0; i < MC_DIRLEN; i++) {
		u8 *e = ed->dir + 64 * i;
		if (get32(e) == 0xFFFFFFFF) { if (empty < 0) empty = i; continue; }
		if (remove) {
			char name[80];
			vmc_name(e, name);
			if (strcasecmp(name, remove)) continue;
		} else if (memcmp(e, incoming, 6) || strncmp((const char *)e + 8, (const char *)incoming + 8, 32)) continue;
		if (found >= 0) return FLIPPY_RESULT_INVALID_NAME;
		found = i;
	}
	if (remove && found < 0) return FLIPPY_RESULT_NO_FILE;
	if (found < 0 && empty < 0) return FLIPPY_RESULT_DENIED;
	u8 *e = ed->dir + 64 * (found >= 0 ? found : empty);
	if (found >= 0) {
		u32 old_count = get16(e + 0x38), new_count = incoming ? get16(incoming + 0x38) : 0;
		u32 old_b = get16(e + 0x36), new_b = in_bat ? get16(incoming + 0x36) : 0;
		int same = old_count == new_count;
		for (u32 i = 0; same && i < old_count; i++) {
			const u8 *bytes = in_bat ? data + new_b * MC_BLOCK : data + i * MC_BLOCK;
			if (ed->payload[old_b]) same = !memcmp(ed->payload[old_b], bytes, MC_BLOCK);
			else {
				if (x_read_file(ed->src, vmc_sector, MC_BLOCK, old_b * MC_BLOCK)) return FLIPPY_RESULT_DISK_ERR;
				same = !memcmp(vmc_sector, bytes, MC_BLOCK);
			}
			old_b = get16(ed->bat + 10 + 2 * (old_b - 5));
			if (in_bat) new_b = get16(in_bat + 10 + 2 * (new_b - 5));
		}
		if (same) return 0;
		int r = vmc_backup_entry(ed->src, ed->backup, e, ed->bat);
		if (r) return r;
		for (u32 b = get16(e + 0x36); b != 0xFFFF;) {
			u8 *link = ed->bat + 10 + 2 * (b - 5);
			u32 next = get16(link);
			put16(link, 0);
			ed->payload[b] = NULL;
			b = next;
		}
	}
	ed->changed = 1;
	if (remove) { memset(e, 0xFF, 64); return 0; }
	memcpy(e, incoming, 64);
	u8 *link = e + 0x36;
	u32 b = 5, in_b = in_bat ? get16(incoming + 0x36) : 0;
	for (u32 i = 0; i < get16(incoming + 0x38); i++, b++) {
		while (b < ed->blocks && get16(ed->bat + 10 + 2 * (b - 5))) b++;
		if (b == ed->blocks) return FLIPPY_RESULT_DENIED;
		put16(link, b);
		link = ed->bat + 10 + 2 * (b - 5);
		ed->payload[b] = in_bat ? data + in_b * MC_BLOCK : data + i * MC_BLOCK;
		if (in_bat) in_b = get16(in_bat + 10 + 2 * (in_b - 5));
	}
	put16(link, 0xFFFF);
	return 0;
}

static int vmc_rename_image(int dev, const char *from, const char *to)
{
	if (devices[dev].kind == DEV_FLIPPY) return flippy_rename_cached(from, to);
	char a[PATH_MAX_LEN + 8], b[PATH_MAX_LEN + 8];
	fat_path(dev, from, a, sizeof(a));
	fat_path(dev, to, b, sizeof(b));
	return rename(a, b) ? 100 + errno : 0;
}

static void vmc_remove_work(int dev, const char *name)
{
	int r;
	if (devices[dev].kind == DEV_FLIPPY) r = flippy_unlink_cached(name);
	else {
		char path[PATH_MAX_LEN + 8];
		fat_path(dev, name, path, sizeof(path));
		r = unlink(path);
	}
	if (r) log_warn(devices[dev].folder, "could not remove virtual memory card work file %s", name);
}

static flippyfileinfo vmc_stage_fi;

/* Preserve the original until a complete replacement is on disk. A power cut during
 * the rename pair can leave .gcremote-old behind; never overwrite that recovery copy. */
static int vmc_commit(int dev, const char *raw, vfile *src, const u8 *meta, const struct vmc_edit *ed)
{
	char stage[PATH_MAX_LEN], old[PATH_MAX_LEN];
	int r = FLIPPY_RESULT_INVALID_NAME;
	if (snprintf(stage, sizeof(stage), "%s.gcremote-new", raw) >= (int)sizeof(stage) ||
	    snprintf(old, sizeof(old), "%s.gcremote-old", raw) >= (int)sizeof(old)) goto done;
	if (x_storage_isdir(dev, stage) || x_storage_filesize(dev, stage) >= 0 ||
	    x_storage_isdir(dev, old) || x_storage_filesize(dev, old) >= 0) {
		log_warn(devices[dev].folder, "virtual memory card work files already exist for %s", raw);
		r = FLIPPY_RESULT_EXIST;
		goto done;
	}
	vfile out;
	r = x_open_file(dev, stage, &out, &vmc_stage_fi, 1, 0);
	if (r) goto done;
	for (u32 off = 0; !r && off < ed->blocks; off++) {
		const u8 *p = off < 5 ? meta + off * MC_BLOCK : ed->payload[off];
		if (!p) {
			if (x_read_file(src, vmc_sector, MC_BLOCK, off * MC_BLOCK)) { r = FLIPPY_RESULT_DISK_ERR; break; }
		} else memcpy(vmc_sector, p, MC_BLOCK);
		if (x_write(&out, vmc_sector, MC_BLOCK, off * MC_BLOCK)) r = FLIPPY_RESULT_DISK_ERR;
	}
	if (devices[dev].kind == DEV_FAT && !r && fsync(out.fd)) r = FLIPPY_RESULT_DISK_ERR;
	if (x_close_file(&out) && !r) r = FLIPPY_RESULT_DISK_ERR;
	if (!r && x_storage_filesize(dev, stage) != (s64)ed->blocks * MC_BLOCK) r = FLIPPY_RESULT_DISK_ERR;
	if (!r) {
		r = x_open_file(dev, stage, &out, &vmc_stage_fi, 0, 0);
		if (!r) {
			for (u32 b = 0; b < ed->blocks && !r; b++) {
				const u8 *p = b < 5 ? meta + b * MC_BLOCK : ed->payload[b];
				if (p && (x_read_file(&out, vmc_sector, MC_BLOCK, b * MC_BLOCK) || memcmp(p, vmc_sector, MC_BLOCK)))
					r = FLIPPY_RESULT_DISK_ERR;
			}
			if (x_close_file(&out) && !r) r = FLIPPY_RESULT_DISK_ERR;
		}
	}
	if (x_close_file(src) && !r) r = FLIPPY_RESULT_DISK_ERR;
	if (!r) r = vmc_rename_image(dev, raw, old);
	if (!r) {
		r = vmc_rename_image(dev, stage, raw);
		if (!r) { vmc_remove_work(dev, old); return 0; }
		if (vmc_rename_image(dev, old, raw)) {
			log_err(devices[dev].folder, "could not restore %s; the original is at %s", raw, old);
			return r;
		}
	}
	vmc_remove_work(dev, stage);
	return r;
done:
	x_close_file(src);
	return r;
}

static int vmc_update_image(int dev, const char *raw, vfile *upload, const char *remove)
{
	vfile src;
	int r = x_open_file(dev, raw, &src, &vmc_probe, 0, 0);
	if (r) return r;
	u32 blocks = mc_image_blocks(src.size);
	u8 *meta = blocks ? memalign(32, 5 * MC_BLOCK) : NULL;
	const u8 **payload = blocks ? calloc(blocks, sizeof(*payload)) : NULL;
	if (!blocks) r = FLIPPY_RESULT_INVALID_PARAMETER;
	else if (!meta || !payload) r = FLIPPY_RESULT_NOT_ENOUGH_CORE;
	for (u32 i = 0; i < 5 && !r; i++)
		if (x_read_file(&src, meta + i * MC_BLOCK, MC_BLOCK, i * MC_BLOCK)) r = FLIPPY_RESULT_DISK_ERR;
	const u8 *dir, *bat;
	if (!r && mc_raw_tables(meta, blocks, &dir, &bat)) r = FLIPPY_RESULT_INVALID_PARAMETER;
	if (!r) r = vmc_validate(dir, bat, blocks);
	if (!r) {
		char sub[32];
		u32 id = 2166136261u;
		for (const char *p = raw; *p; p++) id = (id ^ tolower((u8)*p)) * 16777619u;
		snprintf(sub, sizeof(sub), "virtual-%d-%08x", dev, id);
		struct vmc_edit ed = { &src, meta + MC_BLOCK, meta + 3 * MC_BLOCK, blocks, payload, sub, 0 };
		if (ed.dir != dir) memcpy(ed.dir, dir, MC_BLOCK);
		if (ed.bat != bat) memcpy(ed.bat, bat, MC_BLOCK);
		if (remove) {
			r = !strcasecmp(remove, MC_RAW_NAME) ? FLIPPY_RESULT_WRITE_PROTECTED : vmc_edit_entry(&ed, NULL, NULL, NULL, remove);
		} else if (!strcasecmp(upload->mext, ".raw")) {
			u32 n = mc_image_blocks(upload->size);
			if (!n || mc_raw_tables(upload->mem, n, &dir, &bat)) r = FLIPPY_RESULT_INVALID_PARAMETER;
			else r = vmc_validate(dir, bat, n);
			for (int i = 0; !r && i < MC_DIRLEN; i++)
				if (get32(dir + i * 64) != 0xFFFFFFFF) r = vmc_edit_entry(&ed, dir + i * 64, upload->mem, bat, NULL);
		} else {
			mc_convert(upload);
			if (upload->size < 64 + MC_BLOCK || (upload->size - 64) % MC_BLOCK ||
			    get32(upload->mem) == 0xFFFFFFFF || get16(upload->mem + 0x38) != (upload->size - 64) / MC_BLOCK)
				r = FLIPPY_RESULT_INVALID_PARAMETER;
			else r = vmc_edit_entry(&ed, upload->mem, upload->mem + 64, NULL, NULL);
		}
		if (!r && ed.changed) {
			u32 free_blocks = 0, last = 4;
			for (u32 b = 5; b < blocks; b++)
				if (get16(ed.bat + 10 + 2 * (b - 5))) last = b; else free_blocks++;
			put16(ed.bat + 6, free_blocks);
			put16(ed.bat + 8, last);
			mc_sum(ed.dir, 0x1FFC, ed.dir + 0x1FFC);
			mc_sum(ed.bat + 4, MC_BLOCK - 4, ed.bat);
			memcpy(meta + 2 * MC_BLOCK, ed.dir, MC_BLOCK);
			memcpy(meta + 4 * MC_BLOCK, ed.bat, MC_BLOCK);
			r = vmc_commit(dev, raw, &src, meta, &ed);
		} else x_close_file(&src);
	} else x_close_file(&src);
	free(payload);
	free(meta);
	return r;
}

static int vmc_update(int dev, const char *raw, vfile *upload, const char *remove)
{
	if (dev_handles[dev] > !!upload) return FLIPPY_RESULT_LOCKED;
	int r = save_write_begin(TV_SAVE_VIRTUAL);
	if (!r) {
		r = vmc_update_image(dev, raw, upload, remove);
		save_write_end(TV_SAVE_VIRTUAL);
	}
	return r;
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
	/* libogc2 gives a new file the codes from CARD_SetGamecode / CARD_SetCompany, not the ones in the card_dir */
	char code[5] = { 0 }, maker[3] = { 0 };
	memcpy(code, h, 4);
	memcpy(maker, h + 4, 2);
	CARD_SetGamecode(code);
	CARD_SetCompany(maker);
	int r = CARD_CreateEntry(chn, &d, &f);
	CARD_SetGamecode("GCRM");
	CARD_SetCompany("00");
	if (r == CARD_ERROR_INSSPACE || r == CARD_ERROR_NOENT) { log_info(MC_FOLDER(chn), "not enough room for %s", nm); return FLIPPY_RESULT_DENIED; }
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

/* 1 when the save called nm on the card holds exactly the data of this .gci */
static int mc_verify(int dev, const char *nm, const u8 *h, u32 n)
{
	card_dir d;
	u8 *got;
	u32 len;
	if (mc_find(dev, nm, &d) || mc_read_save(mc_chan(dev), &d, &got, &len)) return 0;
	int ok = len == n && !memcmp(got + 64, h + 64, n - 64);
	free(got);
	return ok;
}

/* writes a .gci as a new save and reads it back; once more if it does not match. 0 or an error */
static int mc_write_checked(int dev, const u8 *h, u32 n, const char *nm)
{
	int chn = mc_chan(dev);
	for (int t = 0; t < 2; t++) {
		int r = mc_write_gci(chn, h, n, nm);
		if (r) return r;
		if (mc_verify(dev, nm, h, n)) return 0;
		(t ? log_err : log_warn)(MC_FOLDER(chn), "%s did not read back right%s", nm, t ? "" : ", writing it again");
		card_dir d;
		if (!mc_find(dev, nm, &d)) CARD_DeleteEntry(chn, &d);
	}
	return FLIPPY_RESULT_DISK_ERR;
}

/* a copy of the save in the backups folder; 0 when it is safely there */
static int mc_backup(int dev, const char *nm, const vfile *cur)
{
	if (!cfg.save_backup) return 0;                   /* switched off in config.ini */
	return backup_save(mc_chan(dev) ? DEVN_MEMCARD_B : DEVN_MEMCARD_A, nm, cur->mem, (u32)cur->size);
}

/* with backups off: a copy of the save that is replaced, on the settings card in its hidden folder, kept only until the new save
 * is written (the save was lost when neither the new nor the old one could be written). 0 and its path in out, or -1: then the
 * save is not replaced */
static int mc_temp_copy(const char *nm, const vfile *cur, char *out, int outsz)
{
	int b = work_dev(cur->size);
	bk_busy_why = dev_busy(b);
	if (b < 0) return -1;
	char dir[96];
	snprintf(dir, sizeof(dir), "/%s/%s", devices[b].folder, conf_dir);
	int fresh = !x_isdir(dir);
	if (bk_mkdir(dir)) return -1;
	if (fresh) hide_dir(dir);
	if (snprintf(out, outsz, "%s/replacing-%s", dir, nm) >= outsz) return -1;
	vfile vf;
	if (x_open(out, &vf, &bk_fi, 1, 0)) return -1;
	int r = 0;
	for (u32 off = 0; off < cur->size && !r; off += 65536)
		r = x_write(&vf, cur->mem + off, cur->size - off > 65536 ? 65536 : (u32)(cur->size - off), off);
	if (x_close(&vf)) r = -1;
	if (!r && x_filesize(out) != (s64)cur->size) r = -1;
	if (r) { x_delete(out); out[0] = 0; return -1; }
	return 0;
}

/* imports one .gci; a save with the same name is replaced after a backup (with backups off: after a temporary copy) */
static int mc_import_gci(int dev, const u8 *h, u32 n)
{
	int chn = mc_chan(dev);
	if (n < 64 + MC_BLOCK || (n - 64) % MC_BLOCK || get16(h + 0x38) != (n - 64) / MC_BLOCK) {
		{ char sz[24]; log_info(MC_FOLDER(chn), "not a .gci file (%s)", fmt_size(sz, n)); }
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
		int r = mc_write_checked(dev, h, n, nm);
		if (!r) log_info(MC_FOLDER(chn), "save %s written", nm);
		return r;
	}
	/* replacing a save: keep a copy first, and put the old one back if the new one fails */
	vfile old = { 0 };
	int r = mc_open_read(dev, nm, &old);
	if (r) return r;
	if (old.size == n && !memcmp(old.mem + 64, h + 64, n - 64)) {      /* the same save: nothing to do */
		log_info(MC_FOLDER(chn), "save %s unchanged, it is already on the memory card", nm);
		free(old.mem);
		return 0;
	}
	char tmp[PATH_MAX_LEN] = "";
	if (cfg.save_backup ? mc_backup(dev, nm, &old) : mc_temp_copy(nm, &old, tmp, sizeof(tmp))) { free(old.mem); return MC_RESULT_NO_BACKUP; }
	r = CARD_DeleteEntry(chn, &existing);
	if (r != CARD_ERROR_READY) {
		if (tmp[0]) x_delete(tmp);
		free(old.mem);
		return r == CARD_ERROR_NOPERM ? FLIPPY_RESULT_DENIED : FLIPPY_RESULT_DISK_ERR;
	}
	r = mc_write_checked(dev, h, n, nm);
	if (r) {
		int r2 = mc_write_checked(dev, old.mem, (u32)old.size, nm);
		if (!r2) log_warn(MC_FOLDER(chn), "save %s not written: replacing failed, the old save is back", nm);
		else if (cfg.save_backup) log_err(MC_FOLDER(chn), "save %s not written: replacing failed, the old save could not be put back, it is in the " LW_BACKUPS, nm);
		else log_err(MC_FOLDER(chn), "save %s not written: replacing failed, the old save could not be put back, a copy is in %s", nm, tmp);
		if (!r2 && tmp[0]) x_delete(tmp);
	} else {
		log_info(MC_FOLDER(chn), "save %s written%s", nm, cfg.save_backup ? ", old save in the " LW_BACKUPS : "");
		if (tmp[0]) x_delete(tmp);
	}
	free(old.mem);
	return r;
}

/* Imports every save of a raw card image. Everything is checked before the first save is
 * written; saves added before a failure are taken off again. */
static int mc_raw_import(int dev, const u8 *img, u32 size)
{
	int chn = mc_chan(dev);
	u32 blocks = mc_image_blocks(size);
	const u8 *dir, *bat;
	int tables = blocks ? mc_raw_tables(img, blocks, &dir, &bat) : -1;
	if (tables == -1) {
		{ char sz[24]; log_info(MC_FOLDER(chn), "not a memory card image (%s)", fmt_size(sz, size)); }
		return FLIPPY_RESULT_INVALID_PARAMETER;
	}
	if (tables) { log_info(MC_FOLDER(chn), "raw image has a broken directory or allocation table"); return FLIPPY_RESULT_INVALID_PARAMETER; }

	/* check every save's block chain, and that the card has room for what is new */
	u32 card_blocks = mc_card_blocks(dev), used = 0, count = 0, nnew = 0;
	s32 need = 0;
	card_dir cd, ex;
	for (int r = CARD_FindFirst(chn, &cd, true); r == CARD_ERROR_READY; r = CARD_FindNext(&cd)) { used += cd.filelen / MC_BLOCK; count++; }
	for (int i = 0; i < MC_DIRLEN; i++) {
		const u8 *e = dir + i * 64;
		if (get32(e) == 0xFFFFFFFF) continue;
		u32 nb = get16(e + 0x38);
		if (mc_raw_chain(e, bat, blocks, NULL)) {
			log_info(MC_FOLDER(chn), "raw image save %d has a broken block chain", i);
			return FLIPPY_RESULT_INVALID_PARAMETER;
		}
		char nm[80];
		memset(&cd, 0, sizeof(cd));
		memcpy(cd.gamecode, e, 4);
		memcpy(cd.company, e + 4, 2);
		memcpy(cd.filename, e + 8, CARD_FILENAMELEN);
		mc_name(&cd, nm, sizeof(nm));
		need += nb;
		if (!mc_find(dev, nm, &ex)) need -= ex.filelen / MC_BLOCK;
		else nnew++;
	}
	if (!card_blocks || (s32)used + need > (s32)card_blocks - 5 || count + nnew > MC_DIRLEN) {
		log_info(MC_FOLDER(chn), "not enough room for the saves in the raw image");
		return FLIPPY_RESULT_DENIED;
	}

	/* Saves this import replaces are read first (up to MC_KEEP_MAX bytes): if the import stops, they are put back as they were, not only the new ones taken off. */
	u8 *kept[MC_DIRLEN] = { 0 };
	u32 kept_len[MC_DIRLEN] = { 0 }, kept_total = 0;
	for (int i = 0; i < MC_DIRLEN; i++) {
		const u8 *e = dir + i * 64;
		if (get32(e) == 0xFFFFFFFF) continue;
		char nm[80];
		memset(&cd, 0, sizeof(cd));
		memcpy(cd.gamecode, e, 4);
		memcpy(cd.company, e + 4, 2);
		memcpy(cd.filename, e + 8, CARD_FILENAMELEN);
		mc_name(&cd, nm, sizeof(nm));
		if (mc_find(dev, nm, &ex) || kept_total + 64 + ex.filelen > MC_KEEP_MAX) continue;
		if (!mc_read_save(chn, &ex, &kept[i], &kept_len[i])) kept_total += kept_len[i];
		else kept[i] = NULL;
	}
	/* import; on a failure, take off the saves this import added */
	u8 added[MC_DIRLEN] = { 0 }, replaced[MC_DIRLEN] = { 0 };
	int r = 0, done = 0;
	for (int i = 0; i < MC_DIRLEN && !r; i++) {
		const u8 *e = dir + i * 64;
		if (get32(e) == 0xFFFFFFFF) continue;
		u32 nb = get16(e + 0x38), b = get16(e + 0x36);
		u8 *g = memalign(32, 64 + nb * MC_BLOCK);
		if (!g) { r = FLIPPY_RESULT_NOT_ENOUGH_CORE; break; }
		memcpy(g, e, 64);
		for (u32 k = 0; k < nb; k++, b = get16(bat + 10 + 2 * (b - 5)))
			memcpy(g + 64 + k * MC_BLOCK, img + b * MC_BLOCK, MC_BLOCK);
		char nm[80];
		memset(&cd, 0, sizeof(cd));
		memcpy(cd.gamecode, e, 4);
		memcpy(cd.company, e + 4, 2);
		memcpy(cd.filename, e + 8, CARD_FILENAMELEN);
		mc_name(&cd, nm, sizeof(nm));
		added[i] = mc_find(dev, nm, &ex) != 0;
		r = mc_import_gci(dev, g, 64 + nb * MC_BLOCK);
		if (r) added[i] = 0;
		else { done++; if (!added[i]) replaced[i] = 1; }
		free(g);
	}
	if (r) {
		int lost = 0, back = 0;
		for (int i = 0; i < MC_DIRLEN; i++) {
			if (!added[i] && !replaced[i]) continue;
			char nm[80];
			const u8 *e = dir + i * 64;
			memset(&cd, 0, sizeof(cd));
			memcpy(cd.gamecode, e, 4);
			memcpy(cd.company, e + 4, 2);
			memcpy(cd.filename, e + 8, CARD_FILENAMELEN);
			mc_name(&cd, nm, sizeof(nm));
			if (!mc_find(dev, nm, &ex)) CARD_DeleteEntry(chn, &ex);
			if (!replaced[i]) continue;
			if (kept[i] && !mc_write_checked(dev, kept[i], kept_len[i], nm)) back++;
			else lost++;
		}
		for (int i = 0; i < MC_DIRLEN; i++) free(kept[i]);
		log_warn(MC_FOLDER(chn), "raw import stopped, the saves it added were taken off again%s", back ? " and the saves it replaced were put back" : "");
		if (lost) log_err(MC_FOLDER(chn), "%d replaced save%s could not be put back%s", lost, lost == 1 ? "" : "s", cfg.save_backup ? ", the old one is in the " LW_BACKUPS : " and no backup was made (backups are off)");
		return r;
	}
	for (int i = 0; i < MC_DIRLEN; i++) free(kept[i]);
	log_info(MC_FOLDER(chn), "%d save%s written from a raw image", done, done == 1 ? "" : "s");
	return 0;
}

static int mc_close_write(int dev, vfile *vf)
{
	if (!strcasecmp(vf->mext, ".raw")) return mc_raw_import(dev, vf->mem, (u32)vf->size);
	mc_convert(vf);
	return mc_import_gci(dev, vf->mem, (u32)vf->size);
}

static int mc_delete(int dev, const char *name)
{
	card_dir d;
	char nm[80];
	if (!strcasecmp(name, MC_RAW_NAME)) return FLIPPY_RESULT_DENIED;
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
