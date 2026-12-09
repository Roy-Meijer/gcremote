/*
 * dvd_impl.h - the disc in the original drive as /disc/<title> [<ID>].iso, included into main.c
 * after memcard_impl.h. The drive is used like the console's own start-up uses it: read the disc
 * ID (the drive spins up for that by itself), then read. No reset, no unlock or motor commands.
 * Every command is polled here; libogc2's DVD code answers a drive error with resets and retries
 * of its own. With a FlippyDrive the bus is first handed to the real drive (its bypass command);
 * The drive keeps the idle bus so the lid can be monitored. An open file pins its device to the bus.
 */

#define DVD_GC_MAGIC  0xC2339F3D
#define FLIPPY_IDLE_MS 5000

static u8 dvd_hdr[0x440] ATTRIBUTE_ALIGN(32);
static char dvd_name[96];                    /* "" = no GameCube disc */
static char dvd_state[64] = "not looked at yet";   /* for the cards command */
enum { DVD_MEDIA_UNKNOWN, DVD_MEDIA_EMPTY, DVD_MEDIA_PRESENT, DVD_MEDIA_ERROR };
static atomic_int dvd_media;
enum { DVD_PROBE_IDLE, DVD_PROBE_QUEUED, DVD_PROBE_ACTIVE };
static atomic_int dvd_probe = DVD_PROBE_QUEUED;   /* one check at the start: the title shows at once */
static int dvd_lid_open = -1;
static u64 dvd_lid_closed_at;                      /* lid state and its timestamp are protected by st_lock */
static atomic_int di_drive;
static atomic_uint di_last_flippy;

static u32 di_stamp(void) { return diff_msec(0, gettime()); }
/* The drive's motor may be turning: it spins up for a read and by itself after the lid closes, and stops by itself
 * about 30 s after the last read. The bus is only handed over with the motor still, and a stop command for a motor
 * that is already still makes the drive move its parts for nothing (heard as clicks), so it is only sent when needed. */
static int di_motor = 1;
static u32 di_motor_at;
static void di_motor_turns(void) { di_motor = 1; di_motor_at = di_stamp(); }

static int disc_has_bus(void) { return di_drive; }

static int flippy_idle(void)
{
	u32 last = di_last_flippy;
	return !flippy_index_warming && !flippy_open_files && (!last || di_stamp() - last >= FLIPPY_IDLE_MS);
}

static int dvd_lid_settled(void)
{
	return !dvd_lid_closed_at || diff_msec(dvd_lid_closed_at, gettime()) >= 1000;
}

static void dvd_request_probe(void)
{
	int idle = DVD_PROBE_IDLE;
	if (devices[DVD_DEV].mounted && !dvd_dead) atomic_compare_exchange_strong(&dvd_probe, &idle, DVD_PROBE_QUEUED);
}

static void dvd_cancel_queued_probe(void)
{
	int queued = DVD_PROBE_QUEUED;
	atomic_compare_exchange_strong(&dvd_probe, &queued, DVD_PROBE_IDLE);
}

static u32 dvd_media_generation;             /* under st_lock: invalidates an SMB copy source after a disc swap */

static void dvd_note_empty(void)
{
	dvd_media_generation++;
	dvd_name[0] = 0;
	snprintf(dvd_state, sizeof(dvd_state), "no disc");
	atomic_store(&dvd_media, DVD_MEDIA_EMPTY);
	dvd_cancel_queued_probe();
}

static void dvd_observe_lid(int open, int physical)
{
	int previous = dvd_lid_open;
	dvd_lid_open = open;
	if (open == previous) return;
	if (open) {
		dvd_lid_closed_at = 0;
		if (previous == 0) log_info(DEVN_DISC, "lid opened");
		/* Don't skip the startup check based only on the bridge's initial cover bit. */
		if (previous >= 0 || physical) dvd_note_empty();
	} else if (previous == 1) {
		dvd_lid_closed_at = gettime();
		di_motor_turns();
		log_info(DEVN_DISC, "lid closed");
		atomic_store(&dvd_media, DVD_MEDIA_UNKNOWN);
		dvd_request_probe();
	}
}

#ifdef GCREMOTE_HOST
/* host build: "dvddrive" in the run dir = a drive, "disc.iso" = the disc in it */
static int dvd_hw_present(void) { return access("dvddrive", F_OK) == 0; }
static int fake_shared_bus(void) { return devices[0].mounted && getenv("GCREMOTE_TEST_DISC_BUS"); }
static int dvd_needs_bus(void) { return fake_shared_bus() && !disc_has_bus(); }
static int disc_free(void) { return fake_shared_bus() ? di_drive || flippy_idle() : !flippy_open_files; }

static void dvd_check_media(void)
{
	if (dvd_needs_bus()) return;
	static struct stat previous;
	static int had_disc;
	struct stat current;
	if (stat("disc.iso", &current)) {
		dvd_observe_lid(1, 1);
		had_disc = 0;
	} else {
		if (had_disc && (current.st_ino != previous.st_ino || current.st_size != previous.st_size ||
		    current.st_mtim.tv_sec != previous.st_mtim.tv_sec || current.st_mtim.tv_nsec != previous.st_mtim.tv_nsec)) dvd_observe_lid(1, 1);
		dvd_observe_lid(0, 1);
		previous = current;
		had_disc = 1;
	}
}
static int dvd_enter(void)
{
	if (fake_shared_bus()) di_drive = 1;
	return 0;
}

static int di_to_flippy(void)
{
	di_drive = 0;
	return 1;
}

static int di_flippy_ok(void)
{
	if (!fake_shared_bus()) return 1;
	if (di_drive && (dev_handles[DVD_DEV] || dvd_probe == DVD_PROBE_ACTIVE)) return 0;
	di_to_flippy();
	di_last_flippy = di_stamp();
	return 1;
}

static int dvd_hw_read(void *buf, u32 len, u64 off)
{
	static u32 last;                                         /* tests: a drive that spins up when it was idle for 2 s takes that long */
	if (getenv("GCREMOTE_TEST_DISC_MS") && (!last || (int)(now_ms() - last) > 2000))
		for (int ms = atoi(getenv("GCREMOTE_TEST_DISC_MS")); ms > 0; ms -= 10) { usleep(10000); smb_wait_tick(); }
	if (getenv("GCREMOTE_TEST_DISC_SLOW")) usleep(atoi(getenv("GCREMOTE_TEST_DISC_SLOW")) * 1000);   /* tests: each read takes this long */
	last = now_ms() | 1;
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
	if (dvd_enter()) return -1;
	if (stat("disc.iso", &st)) { dvd_note_empty(); return -1; }
	dvd_size = st.st_size;                   /* a small test disc */
	return 0;
}
#else
static vu32 *const di_reg = (vu32 *)0xCC006000;
enum { DI_SR, DI_CVR, DI_CMD0, DI_CMD1, DI_CMD2, DI_MAR, DI_LEN, DI_CR, DI_IMM };
#define DI_INTS       0x54            /* error, transfer done, break: writing 1 clears them */
#define DI_MASKS      0x2A            /* their interrupt enables, which libogc2 keeps on */
#define DVD_SPINUP_MS 30000
#define DVD_READ_MS   30000

static int dvd_ready;                 /* its disc ID was read, so sectors can be read */
#define DI_SETTLE_MS 2000
static u32 di_entered;                /* when the drive got the bus */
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
	for (int i = 0; i < 23; i++) { usleep(50000); smb_wait_tick(); }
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
		if (ms >= 2) { usleep(1000); smb_wait_tick(); }       /* a spin-up takes seconds: an SMB client is told it still runs */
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
	if (e >> 24 == 1 || e >> 24 == 3 || (e & 0xFFFFFF) == 0x023A00) {
		dvd_note_empty();
		return;
	}
	if (e != last) log_err(DEVN_DISC, "%s failed: %s", what, dvd_state);
	last = e;
	atomic_store(&dvd_media, DVD_MEDIA_ERROR);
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
		u64 start = gettime();
		while (DVD_GetDriveStatus() != DVD_STATE_PAUSING || (di_reg[DI_CR] & 1)) {
			if (diff_msec(start, gettime()) >= 2000) {
				DVD_Resume();
				di_last_flippy = di_stamp();
				log_warning(WARN_HISTORY, DEVN_DISC, "bus handoff deferred: the FlippyDrive queue did not become idle");
				return -1;
			}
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
		if (!drive_woken) dvd_lid_open = (di_reg[DI_CVR] & 1) != 0;
	}
	dvd_ready = 0;                                    /* revalidate the disc ID before serving sectors */
	di_entered = di_stamp();
	di_drive = 1;
	return 0;
}

/* the bus goes back to the FlippyDrive */
static int di_to_flippy(void)
{
	if (!di_drive) return 1;
	if (devices[0].mounted) {
		/* On real hardware the switch back hung when the drive's motor was changing speed: just after a spin-up,
		 * just after the handover and around the drive's own spin-down; with the motor steady it worked. So the
		 * drive gets a moment after the handover, then its motor is stopped, and the FlippyDrive takes over a
		 * still drive. */
		u32 since = di_stamp() - di_entered;
		while (since < DI_SETTLE_MS) { usleep(50000); smb_wait_tick(); since = di_stamp() - di_entered; }
		if (!dvd_dead && di_motor && di_stamp() - di_motor_at < 90000 && !(di_reg[DI_CR] & 1)) {
			if (di_imm(0xE3000000, 0, 0, NULL, 15000) > 0) di_error();   /* no disc or lid open: the error is read and cleared */
			dvd_ready = 0;
			usleep(500000);
		}
		di_motor = 0;
		if ((di_reg[DI_CR] & 1) || di_imm(0xDC000000, 0xE3F72BAB, 0x72648977, NULL, 2000) < 0) return 0;
		/* The original drive may also hear the command and report it as unknown. */
		usleep(100000);
		di_release();
		di_last_flippy = di_stamp();
	}
	di_drive = 0;
	return 1;
}

/* FlippyDrive calls: refused while a disc is in use (switching the bus back and forth often makes
 * the FlippyDrive stop answering, seen on real hardware) */
static int dvd_needs_bus(void) { return devices[0].mounted && !disc_has_bus(); }

/* the disc only after the FlippyDrive was idle a while (and no FlippyDrive file is open) */
static int disc_free(void) { return di_drive || flippy_idle(); }

static void dvd_check_media(void)
{
	/* FlippyDrive does not reliably forward the lid state in its own mode. */
	if (dvd_needs_bus()) return;
	int lid_open = (di_reg[DI_CVR] & 1) != 0;
	if (lid_open && lid_open != dvd_lid_open) dvd_ready = head_ok = 0;
	dvd_observe_lid(lid_open, !devices[0].mounted || di_drive);
}

static int di_flippy_ok(void)
{
	if (di_drive && (dev_handles[DVD_DEV] || dvd_probe == DVD_PROBE_ACTIVE || !di_to_flippy())) return 0;
	di_last_flippy = di_stamp();
	return 1;
}

/* Leaving gcremote, with the bus back at the FlippyDrive. Without more, the console's restart after gcremote ended
 * on the disc error screen nearly every time (it read the original drive; once it started the game in it). Swiss
 * leaves a FlippyDrive the same way as this: its reset command restarts it (it reports back with a lid-closed
 * signal, within 10 s), then the console restarts. */
static void dvd_leave(void)
{
	if (!devices[0].mounted || di_drive) return;
	flippy_reset();
	drive_woken = 0;
	log_info(DEVN_FLIPPY, "restarted for the next program");
}

/* hands the bus to the drive and makes the disc readable; 0 when it is */
static int dvd_start(void)
{
	if (!disc_free()) return -1;
	static u8 id[32] ATTRIBUTE_ALIGN(32), skip[32] ATTRIBUTE_ALIGN(32);
	if (dvd_dead || dvd_enter()) return -1;
	if (!drive_woken) {
		drive_reset();                         /* behind a FlippyDrive the drive sleeps in reset */
		drive_woken = 1;
		head_ok = 0;
		log_info(DEVN_DISC, "woken up");
	}
	u64 settle_t0 = gettime();
	if (!dvd_ready) di_motor_turns();
	for (int tries = 0; !dvd_ready && tries < 3; tries++) {
		u64 t0 = gettime();
		int r = di_dma(0xA8000040, 0, 0x20, id, 0x20, DVD_SPINUP_MS);   /* the drive spins up for this by itself */
		if (r < 0) break;
		if (!r) {
			unsigned ms = diff_msec(t0, gettime());
			/* The FlippyDrive watches the drive's commands. After an ID read it waits for the boot read of the
			 * disc start, and while it waits it does not answer the command that takes the bus back (seen on
			 * real hardware: twice right after an ID read, never after a read). A small read elsewhere ends that. */
			if (di_dma(0xA8000000, 0x100000 >> 2, 32, skip, 32, DVD_READ_MS)) return -1;
			dvd_ready = 1;
			atomic_store(&dvd_media, DVD_MEDIA_PRESENT);
			if (ms > 1000) { char tm[24]; log_info(DEVN_DISC, "spun up in %s", fmt_time(tm, ms)); }
			snprintf(dvd_state, sizeof(dvd_state), "disc %.6s", (const char *)id);
			if (head_ok && memcmp(id, dvd_head, sizeof(id))) {   /* another disc: woken again for a clean start, nothing read under the old name */
				dvd_media_generation++;
				dvd_name[0] = 0;
				head_ok = 0;
				drive_woken = 0;
				dvd_ready = 0;
				atomic_store(&dvd_media, DVD_MEDIA_UNKNOWN);
				dvd_request_probe();
				return -1;
			}
			break;
		}
		u32 e = di_error(), code = e & 0xFFFFFF;
		/* after a disc swap the drive says "disc changed", then "becoming ready" while it spins up: wait for it */
		if ((code == 0x062800 || code == 0x020401) && diff_msec(settle_t0, gettime()) < 15000) { tries--; usleep(500000); smb_wait_tick(); continue; }
		if (tries == 2 || (e >> 24) == 1 || (e >> 24) == 3) { dvd_complain("reading the disc ID", e); break; }
		usleep(500000);
		smb_wait_tick();
	}
	/* Right after a handover the FlippyDrive may take a read of the disc start for a game booting and
	 * patch the boot code in it (seen on real hardware). After the small read elsewhere above it does
	 * not, so the start is read once, straight after waking the drive, and kept. */
	if (dvd_ready && !head_ok) {
		if (di_dma(0xA8000000, 0, DVD_HEAD, dvd_head, DVD_HEAD, DVD_READ_MS)) return -1;
		head_ok = 1;
	}
	return dvd_ready ? 0 : -1;
}

/* the release date the drive on the bus gives as its inquiry answer (0x20220426 FlippyDrive, 0x2001xxxx and 0x2002xxxx the
 * console's own drives, 0x20196c64 GC Loader), 0 when nothing answered. Polled with a limit, never libogc2's inquiry. */
static u32 di_inquiry_date(void)
{
	static u8 info[32] ATTRIBUTE_ALIGN(32);
	if (di_dma(0x12000000, 0, 0x20, info, 0x20, 1000)) return 0;
	return (u32)info[4] << 24 | (u32)info[5] << 16 | (u32)info[6] << 8 | info[7];
}

#define DI_DATE_FLIPPY  0x20220426u
#define DI_DATE_GCLOADER 0x20196c64u
static int di_date_is_drive(u32 date) { return (date >> 16) == 0x2001 || (date >> 16) == 0x2002; }

/* at start, before the FlippyDrive is looked for: one that an earlier program left handing the
 * bus to the real drive is taken back. Nothing is sent unless a Nintendo drive answers. Returns the date the
 * drive on the bus gives afterwards (di_inquiry_date), so the start knows what is there without libogc2's inquiry,
 * which waits 10 s for a bus without a FlippyDrive. */
static u32 di_take_back(void)
{
	u32 date = di_inquiry_date();
	if (di_date_is_drive(date)) {
		int failed = di_imm(0xDC000000, 0xE3F72BAB, 0x72648977, NULL, 1000) > 0;
		/* a FlippyDrive that was taken back switches over within about 20 ms and answers as itself: nothing is sent
		 * to the bus before that */
		usleep(20000);
		for (int k = 0; k < 3; k++) {
			date = di_inquiry_date();
			if (date && !di_date_is_drive(date)) break;
			usleep(100000);
		}
		/* a plain drive calls the command an error and keeps it until it is asked: read, so cleared (an error left
		 * standing sends libogc2's next command into its fatal error handling, which stops the motor). Only asked
		 * when no FlippyDrive answers by now. */
		if (failed && (!date || di_date_is_drive(date))) {
			di_error();
			if (!date) date = di_inquiry_date();
		}
	}
	di_reg[DI_SR] = DI_INTS;
	dvd_dead = 0;
	return date;
}

/* Leaving while a start check still runs on the bus: its command is given up, so no transfer is under way when the
 * next program starts. */
static void di_abort(void)
{
	if (!(di_reg[DI_CR] & 1)) return;
	di_reg[DI_SR] = 1;
	for (int i = 0; i < 1000 && (di_reg[DI_CR] & 1); i++) usleep(1000);
	di_reg[DI_SR] = DI_INTS;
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
		di_motor_turns();
		int r = di_dma(0xA8000000, (u32)(off >> 2), len, buf, len, DVD_READ_MS);
		if (!r) return 0;
		if (r < 0) return -1;
		u32 e = di_error(), code = e & 0xFFFFFF;
		if ((e >> 24) == 2 || (e >> 24) == 5 || code == 0x062800 || code == 0x020401) { dvd_ready = 0; continue; }   /* the ID is asked for again */
		if (code != 0x031100 || tries == 2) { dvd_complain("a read", e); break; }
		{ char sz[24], hx[12]; log_warning(WARN_HISTORY, DEVN_DISC, "read at %s: %s (%s), trying again", fmt_size(sz, off), dvd_error_text(e), fmt_hex(hx, (unsigned)e, 8)); }
	}
	return -1;
}
#endif

/* reads the disc header and makes the file name; caller holds st_lock */
static void dvd_refresh(int fresh)
{
	dvd_cancel_queued_probe();
	dvd_name[0] = 0;
	if (fresh) atomic_store(&dvd_media, DVD_MEDIA_UNKNOWN);
#ifndef GCREMOTE_HOST
	if (fresh) dvd_ready = head_ok = 0;
#endif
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
	atomic_store(&dvd_media, DVD_MEDIA_PRESENT);
	static char shown[sizeof(dvd_name)];
	if (strcmp(shown, dvd_name)) log_info(DEVN_DISC, "disc %s", dvd_name);
	snprintf(shown, sizeof(shown), "%s", dvd_name);
}

/* Before /disc is listed or opened: the ID is read again if the FlippyDrive had the bus since (the lid was
 * not watched then), and another disc is checked right away instead of showing up later. */
static void dvd_verify(void)
{
	dvd_refresh(0);
	if (!dvd_name[0] && dvd_probe == DVD_PROBE_QUEUED) {
		atomic_store(&dvd_probe, DVD_PROBE_ACTIVE);
		log_info(DEVN_DISC, "checking the disc");
		dvd_refresh(1);
		atomic_store(&dvd_probe, DVD_PROBE_IDLE);
	}
}

static int dvd_listdir(dirlist *dl)
{
	if (!disc_free()) return FLIPPY_RESULT_LOCKED;
	dvd_verify();
	if (!dvd_name[0]) return 0;
	return dirlist_add(dl, dvd_name, 0, dvd_size, 2026, 1, 1) < 0 ? -1 : 0;
}

static int dvd_is_image(const char *name)
{
	if (!dvd_name[0]) dvd_refresh(0);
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
