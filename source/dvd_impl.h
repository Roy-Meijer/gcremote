/*
 * dvd_impl.h - the disc in the original drive as /disc/<title> [<ID>].iso, included into main.c
 * after memcard_impl.h. With a FlippyDrive the real drive is reached through its bypass mode,
 * switched on only around each read (under st_lock) and never while a FlippyDrive file is open.
 */

#define DVD_GC_MAGIC  0xC2339F3D

static u8 dvd_hdr[0x440] ATTRIBUTE_ALIGN(32);
#define DVD_TIMEOUT_MS 15000
static char dvd_name[96];                    /* "" = no GameCube disc */

#ifdef GCREMOTE_HOST
/* host build: "dvddrive" in the run dir = a drive, "disc.iso" = the disc in it */
static int dvd_hw_present(void) { return access("dvddrive", F_OK) == 0; }
static int dvd_hw_read(void *buf, u32 len, u64 off)
{
	FILE *f = fopen("disc.iso", "rb");
	if (!f) return -1;
	memset(buf, 0, len);
	int ok = fseeko(f, off, SEEK_SET) == 0;
	if (ok) { size_t n = fread(buf, 1, len, f); (void)n; }
	fclose(f);
	return ok ? 0 : -1;
}
static int dvd_hw_mount(void)
{
	struct stat st;
	if (stat("disc.iso", &st)) return -1;
	dvd_size = st.st_size;                   /* a small test disc */
	return 0;
}
#else
static dvdcmdblk dvd_blk;
static int dvd_spun_up;
static volatile int dvd_done;
static s32 dvd_result;

static void dvd_cb(s32 result, dvdcmdblk *blk) { dvd_result = result; dvd_done = 1; }

/* waits for the command just started; a drive that never answers is given up on, so it
 * cannot keep all cards locked (dvd_dead until the next rescan command) */
static int dvd_wait(int started, const char *what)
{
	if (started < 0) return -1;
	for (int ms = 0; !dvd_done; ms++) {
		if (ms > DVD_TIMEOUT_MS) {
			DVD_CancelAllAsync(NULL);
			dvd_dead = 1;
			say("Disc drive: no answer to %s, disc turned off until rescan\n", what);
			return -1;
		}
		usleep(1000);
	}
	return dvd_result;
}

static int dvd_bypass(int on)
{
	return devices[0].mounted ? flippy_bypass(on) : FLIPPY_RESULT_OK;
}

static int dvd_hw_present(void)
{
	static dvddrvinfo info ATTRIBUTE_ALIGN(32);
	if (dvd_bypass(1) != FLIPPY_RESULT_OK) return 0;
	int ok = DVD_Inquiry(&dvd_blk, &info) >= 0;
	dvd_bypass(0);
	return ok;
}

static int dvd_hw_mount(void)
{
	if (dvd_bypass(1) != FLIPPY_RESULT_OK) return -1;
	dvd_done = 0;
	int r = dvd_wait(DVD_MountAsync(&dvd_blk, dvd_cb), "spin-up");
	dvd_bypass(0);
	dvd_spun_up = r >= 0;
	return dvd_spun_up ? 0 : -1;
}

/* buf 32-byte aligned, len a multiple of 32, off a multiple of 4 */
static int dvd_hw_read(void *buf, u32 len, u64 off)
{
	if (dvd_bypass(1) != FLIPPY_RESULT_OK) return -1;
	int r = -1;
	for (int tries = 0; tries < 3 && r < 0; tries++) {
		if (!dvd_spun_up) {                                           /* the motor stops when idle */
			dvd_done = 0;
			if (dvd_wait(DVD_MountAsync(&dvd_blk, dvd_cb), "spin-up") >= 0) dvd_spun_up = 1;
		}
		if (dvd_dead) break;
		DCInvalidateRange(buf, len);
		dvd_done = 0;
		r = dvd_wait(DVD_ReadAbsAsync(&dvd_blk, buf, len, off, dvd_cb), "a read");
		if (r < 0) dvd_spun_up = 0;
		if (dvd_dead) break;
	}
	dvd_bypass(0);
	return r < 0 ? -1 : 0;
}
#endif

/* reads the disc header and makes the file name; caller holds st_lock */
static void dvd_refresh(void)
{
	dvd_name[0] = 0;
	if (dvd_dead || flippy_open_files || dvd_hw_mount() || dvd_hw_read(dvd_hdr, sizeof(dvd_hdr), 0)) return;
	const u8 *h = dvd_hdr;
	if (((u32)h[0x1C] << 24 | h[0x1D] << 16 | h[0x1E] << 8 | h[0x1F]) != DVD_GC_MAGIC) return;
	char title[64];
	int k = 0;
	for (int i = 0x20; i < 0x400 && h[i] && k < 60; i++) {
		char c = h[i];
		title[k++] = (c < 32 || c > 126 || strchr("/\\:*?\"<>|", c)) ? '_' : c;
	}
	while (k && title[k - 1] == ' ') k--;
	title[k] = 0;
	char disc[16] = "";
	if (h[6]) snprintf(disc, sizeof(disc), " (Disc %d)", h[6] + 1);
	snprintf(dvd_name, sizeof(dvd_name), "%s%s [%.6s].iso", k ? title : "Disc", disc, (const char *)h);
}

static int dvd_listdir(dirlist *dl)
{
	dvd_refresh();
	if (!dvd_name[0]) return flippy_open_files ? FLIPPY_RESULT_LOCKED : 0;
	return dirlist_add(dl, dvd_name, 0, dvd_size, 2026, 1, 1) < 0 ? -1 : 0;
}

static int dvd_is_image(const char *name)
{
	if (!dvd_name[0]) dvd_refresh();
	return dvd_name[0] && !strcasecmp(name, dvd_name);
}

/* any offset and length: read through an aligned bounce buffer */
static int dvd_read(void *buf, u32 len, u64 off)
{
	static u8 bounce[IO_SIZE + 64] ATTRIBUTE_ALIGN(32);
	if (flippy_open_files) return FLIPPY_RESULT_LOCKED;
	if (dvd_dead) return FLIPPY_RESULT_DISK_ERR;
	u8 *out = buf;
	while (len) {
		u64 start = off & ~31ULL;
		u32 lead = off - start;
		u32 n = len > IO_SIZE - lead ? IO_SIZE - lead : len;
		u32 span = (lead + n + 31) & ~31;
		if (start + span > dvd_size) span = (u32)(dvd_size - start);
		if (dvd_hw_read(bounce, span, start)) return FLIPPY_RESULT_DISK_ERR;
		memcpy(out, bounce + lead, n);
		out += n;
		off += n;
		len -= n;
	}
	return 0;
}
