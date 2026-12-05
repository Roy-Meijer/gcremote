/*
 * dvd_impl.h - the disc in the original drive as /disc/<title> [<ID>].iso, included into main.c
 * after memcard_impl.h. The drive is used like the console's own start-up uses it: read the disc
 * ID (the drive spins up for that by itself), then read. No reset, no unlock or motor commands.
 * Every command is polled here; libogc2's DVD code answers a drive error with resets and retries
 * of its own. With a FlippyDrive the bus is first handed to the real drive (its bypass command);
 * FlippyDrive calls are refused until the disc has been idle DISC_IDLE_MS, then it gets the bus back.
 */

#define DVD_GC_MAGIC  0xC2339F3D

static u8 dvd_hdr[0x440] ATTRIBUTE_ALIGN(32);
static char dvd_name[96];                    /* "" = no GameCube disc */
static char dvd_state[64] = "not looked at yet";   /* for the cards command */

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
static int di_flippy_ok(void) { return 1; }
static int disc_has_bus(void) { return 0; }
static int disc_free(void) { return !flippy_open_files; }
static void di_to_flippy(void) {}
static void di_idle_tick(void) {}
#else
static vu32 *const di_reg = (vu32 *)0xCC006000;
enum { DI_SR, DI_CVR, DI_CMD0, DI_CMD1, DI_CMD2, DI_MAR, DI_LEN, DI_CR, DI_IMM };
#define DI_INTS       0x54            /* error, transfer done, break: writing 1 clears them */
#define DI_MASKS      0x2A            /* their interrupt enables, which libogc2 keeps on */
#define DVD_SPINUP_MS 30000
#define DVD_READ_MS   30000

static int di_drive;                  /* the real drive has the bus */
#define DISC_IDLE_MS  20000           /* either side gets the bus only after the other one was idle this long */
static u64 di_last_disc, di_last_flippy;
static int dvd_ready;                 /* its disc ID was read, so sectors can be read */
static int drive_woken;               /* the one reset pulse was given */
#define DVD_HEAD 0x10000
static u8 dvd_head[DVD_HEAD] ATTRIBUTE_ALIGN(32);   /* the disc start, read once just after waking the drive */
static int head_ok;
static u32 di_cover_mask;

/* one reset pulse, as at power-on: the drive restarts its firmware and forgets the disc ID */
static void drive_reset(void)
{
	vu32 *pi_reset = (vu32 *)0xCC003024;
	u32 v = *pi_reset;
	*pi_reset = (v & ~4) | 1;
	udelay(12);
	*pi_reset = v | 5;
	usleep(1150000);
	di_reg[DI_SR] = DI_INTS;
	dvd_ready = 0;
}

/* runs the command set up in the registers: 0 done, 1 the drive reports an error, -1 no answer */
static int di_run(u32 cr, u32 timeout_ms)
{
	if (di_reg[DI_CR] & 1) { dvd_dead = 1; return -1; }   /* an earlier command never ended */
	di_reg[DI_SR] = DI_INTS;                           /* nothing pending, no interrupts: polled */
	di_reg[DI_CR] = cr;
	u64 t0 = gettime();
	while (di_reg[DI_CR] & 1) {
		u32 ms = diff_msec(t0, gettime());
		if (ms > timeout_ms) {
			u32 left = di_reg[DI_LEN], cmd = di_reg[DI_CMD0];
			di_reg[DI_SR] = 1;                         /* break: the drive is to give the command up */
			for (int i = 0; i < 2000 && (di_reg[DI_CR] & 1); i++) usleep(1000);
			int stuck = di_reg[DI_CR] & 1;
			if (stuck) drive_reset();                  /* a reset ends any command */
			stuck = di_reg[DI_CR] & 1;
			{ char tm[24], sz[24], hx[12]; log_err(DEVN_DISC, "command %s gave no answer in %s (%s not sent)%s", fmt_hex(hx, (unsigned)cmd, 8), fmt_time(tm, timeout_ms), fmt_size(sz, left),
			    stuck ? ", still busy after a reset: the console needs a reset" : ", given up"); }
			if (stuck) {
				dvd_dead = 1;
				snprintf(dvd_state, sizeof(dvd_state), "no answer, console reset needed");
			}
			return -1;
		}
		if (ms >= 2) usleep(1000);
	}
	return di_reg[DI_SR] & 4 ? 1 : 0;
}

static int di_imm(u32 c0, u32 c1, u32 c2, u32 *answer, u32 ms)
{
	di_reg[DI_CMD0] = c0;
	di_reg[DI_CMD1] = c1;
	di_reg[DI_CMD2] = c2;
	di_reg[DI_IMM] = 0;
	int r = di_run(1, ms);
	if (answer) *answer = di_reg[DI_IMM];
	return r;
}

/* buf 32-byte aligned, len a multiple of 32 */
static int di_dma(u32 c0, u32 c1, u32 c2, void *buf, u32 len, u32 ms)
{
	DCInvalidateRange(buf, len);
	di_reg[DI_CMD0] = c0;
	di_reg[DI_CMD1] = c1;
	di_reg[DI_CMD2] = c2;
	di_reg[DI_MAR] = MEM_VIRTUAL_TO_PHYSICAL(buf);
	di_reg[DI_LEN] = len;
	return di_run(3, ms);
}

/* what the drive says went wrong: status in the top byte, error code below */
static u32 di_error(void)
{
	u32 e = 0xFFFFFFFF;
	di_imm(0xE0000000, 0, 0, &e, 1000);
	return e;
}

static const char *dvd_error_text(u32 e)
{
	switch (e >> 24) {
	case 1: return "the lid is open";
	case 3: return "no disc";
	case 4: return "the motor is stopped";
	}
	switch (e & 0xFFFFFF) {
	case 0x020400: return "the motor is stopped";
	case 0x020401: return "disc ID not read";
	case 0x023A00: return "no disc";
	case 0x031100: return "unreadable sector";
	case 0x052000: return "command not known";
	case 0x052100: return "past the end of the disc";
	case 0x062800: return "disc changed";
	}
	return "drive error";
}

static void dvd_complain(const char *what, u32 e)
{
	static u32 last;
	snprintf(dvd_state, sizeof(dvd_state), "%s (%08X)", dvd_error_text(e), (unsigned)e);
	if (e != last) log_err(DEVN_DISC, "%s failed: %s", what, dvd_state);
	last = e;
}

/* libogc2 gets the bus registers back the way it left them */
static void di_release(void)
{
	di_reg[DI_SR] = DI_INTS | DI_MASKS;                /* nothing pending, its interrupts back on */
	di_reg[DI_CVR] = 4 | di_cover_mask;                /* the switch is not a lid event for it */
	DVD_Resume();
}

/* the bus goes to the real drive. Caller holds st_lock, so no FlippyDrive call is running. */
static int dvd_enter(void)
{
	if (di_drive) return 0;
	if (devices[0].mounted) {
		DVD_Pause();                                   /* libogc2's queue (the FlippyDrive calls) stays out */
		for (int i = 0; i < 2000; i++) {
			s32 st = DVD_GetDriveStatus();
			if (st != DVD_STATE_BUSY && st != DVD_STATE_WAITING) break;
			usleep(1000);
		}
		di_cover_mask = di_reg[DI_CVR] & 2;
		di_reg[DI_CVR] = 0;
		if (di_imm(0xDC000000, 0, 0, NULL, 2000)) {    /* FlippyDrive: let the real drive answer from now on */
			snprintf(dvd_state, sizeof(dvd_state), "the FlippyDrive did not switch to the drive");
			log_err(DEVN_DISC, "%s", dvd_state);
			di_release();
			dvd_dead = 1;
			return -1;
		}
		usleep(20000);                                 /* it needs a moment to switch */
	}
	di_drive = 1;
	return 0;
}

/* the bus goes back to the FlippyDrive */
static void di_to_flippy(void)
{
	if (!di_drive) return;
	di_drive = 0;
	if (!devices[0].mounted) return;
	if (!(di_reg[DI_CR] & 1)) {
		di_imm(0xDC000000, 0xE3F72BAB, 0x72648977, NULL, 2000);   /* the drive hears it too and calls it an error: expected */
		usleep(100000);
	}
	di_release();
}

/* FlippyDrive calls: refused while a disc is in use (switching the bus back and forth often makes
 * the FlippyDrive stop answering, seen on real hardware) */
static int disc_has_bus(void) { return di_drive; }

/* the disc only after the FlippyDrive was idle a while (and no FlippyDrive file is open) */
static int disc_free(void)
{
	return di_drive || (!flippy_open_files && (!di_last_flippy || diff_msec(di_last_flippy, gettime()) >= DISC_IDLE_MS));
}

static int di_flippy_ok(void)
{
	if (di_drive) return 0;
	di_last_flippy = gettime();
	return 1;
}

/* main loop: the bus goes back to the FlippyDrive once the disc has been idle a while */
static void di_idle_tick(void)
{
	if (!di_drive || diff_msec(di_last_disc, gettime()) < DISC_IDLE_MS || LWP_MutexTryLock(st_lock)) return;
	if (diff_msec(di_last_disc, gettime()) >= DISC_IDLE_MS) di_to_flippy();
	ST_UNLOCK();
}

/* hands the bus to the drive and makes the disc readable; 0 when it is */
static int dvd_start(void)
{
	if (!disc_free()) return -1;
	di_last_disc = gettime();
	static u8 id[32] ATTRIBUTE_ALIGN(32), skip[32] ATTRIBUTE_ALIGN(32);
	int fresh = !di_drive;
	if (dvd_dead || dvd_enter()) return -1;
	if (fresh) dvd_ready = 0;              /* the disc ID after every handover, see below */
	if (!drive_woken) {
		drive_reset();                         /* behind a FlippyDrive the drive sleeps in reset */
		drive_woken = 1;
		head_ok = 0;
		log_info(DEVN_DISC, "woken up");
	}
	for (int tries = 0; !dvd_ready && tries < 3; tries++) {
		u64 t0 = gettime();
		int r = di_dma(0xA8000040, 0, 0x20, id, 0x20, DVD_SPINUP_MS);   /* the drive spins up for this by itself */
		if (r < 0) break;
		if (!r) {
			dvd_ready = 1;
			unsigned ms = diff_msec(t0, gettime());
			if (ms > 1000) { char tm[24]; log_info(DEVN_DISC, "spun up in %s", fmt_time(tm, ms)); }
			snprintf(dvd_state, sizeof(dvd_state), "disc %.6s", (const char *)id);
			if (head_ok && memcmp(id, dvd_head, sizeof(id))) {   /* another disc: woken again for a clean start, nothing read under the old name */
				dvd_name[0] = 0;
				head_ok = 0;
				drive_woken = 0;
				dvd_ready = 0;
				return -1;
			}
			break;
		}
		u32 e = di_error();
		if (tries == 2 || (e >> 24) == 1 || (e >> 24) == 3) { dvd_complain("reading the disc ID", e); break; }
		usleep(500000);
	}
	/* Right after a handover the FlippyDrive may take a read of the disc start for a game booting and
	 * patch the boot code in it (seen on real hardware). Straight after waking the drive, with a small
	 * read elsewhere first, it does not, so the start is read once then and kept. */
	if (dvd_ready && !head_ok) {
		if (di_dma(0xA8000000, 0x100000 >> 2, 32, skip, 32, DVD_READ_MS) || di_dma(0xA8000000, 0, DVD_HEAD, dvd_head, DVD_HEAD, DVD_READ_MS)) return -1;
		head_ok = 1;
	}
	return dvd_ready ? 0 : -1;
}

/* at start, before the FlippyDrive is looked for: one that an earlier program left handing the
 * bus to the real drive is taken back. Nothing is sent unless a Nintendo drive answers. */
static void di_take_back(void)
{
	static u8 info[32] ATTRIBUTE_ALIGN(32);
	int r = di_dma(0x12000000, 0, 0x20, info, 0x20, 1000);
	u32 year = info[4] << 8 | info[5];
	if (!r && (year == 0x2001 || year == 0x2002)) {
		di_imm(0xDC000000, 0xE3F72BAB, 0x72648977, NULL, 1000);   /* a plain drive calls this an error and carries on */
		usleep(20000);
	}
	di_reg[DI_SR] = DI_INTS;
	dvd_dead = 0;
}

static int dvd_hw_present(void)
{
	static u8 info[32] ATTRIBUTE_ALIGN(32);
	if (devices[0].mounted) return 1;                  /* behind a FlippyDrive: left alone until /disc is opened */
	return di_dma(0x12000000, 0, 0x20, info, 0x20, 1000) == 0;
}

static int dvd_hw_mount(void)
{
	return dvd_start();
}

/* buf 32-byte aligned, len a multiple of 32, off a multiple of 4 */
static int dvd_hw_read(void *buf, u32 len, u64 off)
{
	for (int tries = 0; tries < 3; tries++) {
		if (dvd_start()) return -1;
		if (off < DVD_HEAD) {                                         /* the disc start comes from the copy */
			u32 n = off + len <= DVD_HEAD ? len : (u32)(DVD_HEAD - off);
			memcpy(buf, dvd_head + off, n);
			if (n == len) return 0;
			buf = (u8 *)buf + n;
			off += n;
			len -= n;
		}
		int r = di_dma(0xA8000000, (u32)(off >> 2), len, buf, len, DVD_READ_MS);
		if (!r) return 0;
		if (r < 0) return -1;
		u32 e = di_error(), code = e & 0xFFFFFF;
		if ((e >> 24) == 2 || (e >> 24) == 5 || code == 0x062800 || code == 0x020401) { dvd_ready = 0; continue; }   /* the ID is asked for again */
		if (code != 0x031100 || tries == 2) { dvd_complain("a read", e); break; }
		{ char sz[24], hx[12]; log_warn(DEVN_DISC, "read at %s: %s (%s), trying again", fmt_size(sz, off), dvd_error_text(e), fmt_hex(hx, (unsigned)e, 8)); }
	}
	return -1;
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
	static char shown[sizeof(dvd_name)];
	if (strcmp(shown, dvd_name)) log_info(DEVN_DISC, "disc %s", dvd_name);
	snprintf(shown, sizeof(shown), "%s", dvd_name);
}

static int dvd_listdir(dirlist *dl)
{
	if (!disc_free()) return FLIPPY_RESULT_LOCKED;
	dvd_refresh();
	if (!dvd_name[0]) return 0;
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
	if (!disc_free()) return FLIPPY_RESULT_LOCKED;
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
