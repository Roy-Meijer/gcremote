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

#define MC_RESULT_NO_BACKUP 90           /* refused: the backup copy could not be made */

static u8 *mc_work[2];                         /* CARD_Mount work areas, 32-byte aligned */
static int mc_inited;

/* the subject of every line about a memory card: its device label from devnames.h */
#define MC_FOLDER(chn) ((chn) ? DEVN_MEMCARD_B : DEVN_MEMCARD_A)
static int mc_chan(int dev) { return devices[dev].name[2] == 'a' ? 0 : 1; }

static int mc_try_mount(int dev)
{
	int chn = mc_chan(dev);
	if (probe_block(dev)) return 0;                     /* an SD Gecko or MMCE is in that slot */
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

/* card size in blocks, system blocks included; 0 if it is not a size Dolphin's raw format has */
static u32 mc_card_blocks(int dev)
{
	s32 mem = 0, sect = 0;
	if (CARD_ProbeEx(mc_chan(dev), &mem, &sect) < 0 || sect != MC_BLOCK) return 0;
	for (u32 mb = 4; mb <= 128; mb *= 2) if ((u32)mem == mb) return mb * 16;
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

/* the card for settings and backups: the one gcremote was started from, else the first card */
static int home_dev(void)
{
	if (launch_dev >= 0 && launch_dev < NDEV && devices[launch_dev].mounted && devices[launch_dev].kind <= DEV_FAT) return launch_dev;
	for (int i = 0; i < NDEV; i++) if (devices[i].mounted && devices[i].kind <= DEV_FAT) return i;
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

static int backup_save(const char *sub, const char *name, const u8 *data, u32 n)
{
	int b = home_dev();
	if (b < 0) { log_warn(LS_BACKUP, "no SD card to keep it on"); return -1; }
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

/* imports one .gci; a save with the same name is replaced after a backup */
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
	if (!cfg.mc_replace) return FLIPPY_RESULT_EXIST;
	/* replacing a save: keep a copy first, and put the old one back if the new one fails */
	vfile old = { 0 };
	int r = mc_open_read(dev, nm, &old);
	if (r) return r;
	if (old.size == n && !memcmp(old.mem + 64, h + 64, n - 64)) {      /* the same save: nothing to do */
		log_info(MC_FOLDER(chn), "save %s unchanged, it is already on the card", nm);
		free(old.mem);
		return 0;
	}
	if (mc_backup(dev, nm, &old)) { free(old.mem); return MC_RESULT_NO_BACKUP; }
	r = CARD_DeleteEntry(chn, &existing);
	if (r != CARD_ERROR_READY) { free(old.mem); return r == CARD_ERROR_NOPERM ? FLIPPY_RESULT_DENIED : FLIPPY_RESULT_DISK_ERR; }
	r = mc_write_checked(dev, h, n, nm);
	if (r) {
		int r2 = mc_write_checked(dev, old.mem, (u32)old.size, nm);
		(r2 ? log_err : log_warn)(MC_FOLDER(chn), "save %s not written: replacing failed, %s", nm, r2 ? "the old save could not be put back, it is in the " LW_BACKUPS : "the old save is back");
	} else log_info(MC_FOLDER(chn), "save %s written%s", nm, cfg.save_backup ? ", old save in the " LW_BACKUPS : "");
	free(old.mem);
	return r;
}

/* Imports every save of a raw card image. Everything is checked before the first save is
 * written; saves added before a failure are taken off again. */
static int mc_raw_import(int dev, const u8 *img, u32 size)
{
	int chn = mc_chan(dev);
	u32 blocks = size / MC_BLOCK;
	if (size % MC_BLOCK || blocks < 64 || blocks > 2048 || (blocks & (blocks - 1)) ||
	    get16(img + 0x22) * 16 != blocks || !mc_sum_ok(img, 0x1FC, img + 0x1FC)) {
		{ char sz[24]; log_info(MC_FOLDER(chn), "not a raw card image (%s)", fmt_size(sz, size)); }
		return FLIPPY_RESULT_INVALID_PARAMETER;
	}
	/* directory: checksum over 0..0x1FFC, counter at 0x1FFA; BAT: checksum over 4..end, counter at 4 */
	const u8 *dir = img + MC_BLOCK, *dir2 = img + 2 * MC_BLOCK;
	int d1 = mc_sum_ok(dir, 0x1FFC, dir + 0x1FFC), d2 = mc_sum_ok(dir2, 0x1FFC, dir2 + 0x1FFC);
	if (d1 && d2) dir = (s16)get16(dir + 0x1FFA) >= (s16)get16(dir2 + 0x1FFA) ? dir : dir2;
	else if (!d1) dir = d2 ? dir2 : NULL;
	const u8 *bat = img + 3 * MC_BLOCK, *bat2 = img + 4 * MC_BLOCK;
	int b1 = mc_sum_ok(bat + 4, MC_BLOCK - 4, bat), b2 = mc_sum_ok(bat2 + 4, MC_BLOCK - 4, bat2);
	if (b1 && b2) bat = (s16)get16(bat + 4) >= (s16)get16(bat2 + 4) ? bat : bat2;
	else if (!b1) bat = b2 ? bat2 : NULL;
	if (!dir || !bat) { log_info(MC_FOLDER(chn), "raw image has a broken directory or allocation table"); return FLIPPY_RESULT_INVALID_PARAMETER; }

	/* check every save's block chain, and that the card has room for what is new */
	u32 card_blocks = mc_card_blocks(dev), used = 0, count = 0, nnew = 0;
	s32 need = 0;
	card_dir cd, ex;
	for (int r = CARD_FindFirst(chn, &cd, true); r == CARD_ERROR_READY; r = CARD_FindNext(&cd)) { used += cd.filelen / MC_BLOCK; count++; }
	for (int i = 0; i < MC_DIRLEN; i++) {
		const u8 *e = dir + i * 64;
		if (get32(e) == 0xFFFFFFFF) continue;
		u32 nb = get16(e + 0x38), b = get16(e + 0x36);
		if (!nb || nb > blocks - 5) return FLIPPY_RESULT_INVALID_PARAMETER;
		for (u32 k = 0; k < nb; k++) {
			u32 nx = b >= 5 && b < blocks ? get16(bat + 10 + 2 * (b - 5)) : 0;
			if (!nx || (k + 1 < nb) != (nx != 0xFFFF)) { log_info(MC_FOLDER(chn), "raw image save %d has a broken block chain", i); return FLIPPY_RESULT_INVALID_PARAMETER; }
			b = nx;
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

	/* import; on a failure, take off the saves this import added */
	u8 added[MC_DIRLEN] = { 0 };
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
		else done++;
		free(g);
	}
	if (r) {
		for (int i = 0; i < MC_DIRLEN; i++) {
			if (!added[i]) continue;
			char nm[80];
			const u8 *e = dir + i * 64;
			memset(&cd, 0, sizeof(cd));
			memcpy(cd.gamecode, e, 4);
			memcpy(cd.company, e + 4, 2);
			memcpy(cd.filename, e + 8, CARD_FILENAMELEN);
			mc_name(&cd, nm, sizeof(nm));
			if (!mc_find(dev, nm, &ex)) CARD_DeleteEntry(chn, &ex);
		}
		log_warn(MC_FOLDER(chn), "raw import stopped, the saves it added were taken off again");
		return r;
	}
	log_info(MC_FOLDER(chn), "%d saves written from a raw image", done);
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
