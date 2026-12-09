/*
 * stage_impl.h - disc to FlippyDrive copies through an SD card ([disc] copy_staging), included into main.c.
 *
 * The disc drive and the FlippyDrive share one bus. Copied block by block, every switch of the bus made the disc spin
 * up again, and the switch hung when the motor changed speed (commit 74acdbe). So such a copy reads the whole disc to a
 * file on an SD card first, in one go with the disc spinning, and then moves that file to the FlippyDrive, with the
 * drive's motor stopped before the bus goes back (di_flippy_ok, dvd_impl.h).
 *
 * While a copy runs, the target path on the FlippyDrive stands for the temp file: opens, sizes and listings of that
 * path use it (stage_hit in x_open_file, x_filesize, x_listdir and x_delete), so a client sees the file being copied
 * where it asked for it, and writes to it land in the temp file. One copy at a time. The temp file is deleted after a
 * copy that failed or was broken off, and at start.
 *
 * FTP SITE CPTO and the shell copy and move (copy_file_run) read the disc and move the file in the same call. An SMB
 * copy is driven by the client's CopyChunk requests (smb_copy_chunks); when it closes the target, the file is moved
 * on a thread of its own, or in slices by the background thread when no thread is free (stage_tick).
 */

#define STAGE_DIR "/.gcremote"
#define STAGE_TEMP STAGE_DIR "/disc-copy.tmp"
#define STAGE_SLACK (1u << 20)                 /* room left over on the SD card: the folder entries and the FAT */
#define STAGE_BUF (256 * 1024)

enum { STAGE_NONE, STAGE_COPY, STAGE_MOVE, STAGE_MOVE_NOW, STAGE_MOVING };   /* MOVE: for the background thread, MOVE_NOW: for the copy's own thread */
static struct {
	int phase;                                 /* under st_lock */
	int sd;                                    /* the SD card with the temp file */
	char target[PATH_MAX_LEN];                 /* the FlippyDrive path, as the client gave it ("/flippy/Games/x.iso") */
	char rest[PATH_MAX_LEN];                   /* the same on the FlippyDrive ("/Games/x.iso") */
	u64 size;                                  /* the disc's size */
	u32 started, read_ms;                      /* now_ms() at the start, and how long the disc was read, for the log */
	int bypass;                                /* the move itself opens the real target */
} stage;
static char stage_why[128];                    /* the reason for STAGE_RESULT_ROOM */

/* Caller holds st_lock. 1: rest on dev is the target of a running copy, served from the temp file. */
static int stage_hit(int dev, const char *rest)
{
	return stage.phase && !stage.bypass && devices[dev].kind == DEV_FLIPPY && !strcasecmp(rest, stage.rest);
}

static int stage_owns(const char *path)
{
	ST_LOCK();
	int r = stage.phase == STAGE_COPY && !strcasecmp(path, stage.target);
	ST_UNLOCK();
	return r;
}

/* Caller holds st_lock: the size of the temp file so far */
static u64 stage_size(void)
{
	s64 n = x_storage_filesize(stage.sd, STAGE_TEMP);
	return n > 0 ? (u64)n : 0;
}

/* Caller holds st_lock: the temp file goes */
static void stage_drop(void)
{
	char fp[PATH_MAX_LEN + 8];
	fat_path(stage.sd, STAGE_TEMP, fp, sizeof(fp));
	unlink(fp);
	stage.phase = STAGE_NONE;
	stage.bypass = 0;
}

static s64 stage_filesize(void) { return (s64)stage_size(); }

/* Caller holds st_lock: an open of the target opens the temp file. Only the copy writes to it. */
static int stage_open(vfile *vf, flippyfileinfo *fi, int write, u32 offset)
{
	if (write && stage.phase != STAGE_COPY) return FLIPPY_RESULT_LOCKED;
	return x_open_file(stage.sd, STAGE_TEMP, vf, fi, write, offset);
}

/* Caller holds st_lock: the target is deleted (a client broke the copy off): the copy is dropped, and the empty file
 * the client made on the FlippyDrive goes too */
static int stage_delete(const char *rest)
{
	if (stage.phase != STAGE_COPY) return FLIPPY_RESULT_LOCKED;
	stage_drop();
	log_info(DEVN_DISC, "copy to %s broken off, nothing kept", stage.target);
	int r = flippy_unlink_cached(rest);
	return r == FLIPPY_RESULT_NO_FILE ? 0 : r;
}

/* Caller holds st_lock. A listing of the target's folder on the FlippyDrive shows the target as big as the temp file. */
static void stage_list(const char *rest, dirlist *dl)
{
	if (!stage.phase) return;
	const char *sl = strrchr(stage.rest, '/');
	size_t n = sl - stage.rest;
	if (strlen(rest) != (n ? n : 1) || strncasecmp(rest, stage.rest, n ? n : 1)) return;
	u64 size = stage_size();
	for (int i = 0; i < dl->n; i++)
		if (!dl->e[i].isdir && !strcasecmp(dl->e[i].name, sl + 1)) { dl->e[i].size = size; return; }
	time_t t = time(NULL);
	struct tm tmv;
	if (!gmtime_r(&t, &tmv)) memset(&tmv, 0, sizeof(tmv));
	dirlist_add(dl, sl + 1, 0, size, tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday ? tmv.tm_mday : 1);
}

/* At start: temp files left by a copy that did not finish (gcremote was stopped, the console turned off) */
static void stage_cleanup(void)
{
	ST_LOCK();
	for (int d = 1; d <= 3; d++) {
		char fp[PATH_MAX_LEN + 8];
		if (!devices[d].mounted || x_storage_filesize(d, STAGE_TEMP) < 0) continue;
		fat_path(d, STAGE_TEMP, fp, sizeof(fp));
		if (!unlink(fp)) log_info(devices[d].folder, "deleted %s, left by a disc copy that did not finish", STAGE_TEMP);
	}
	ST_UNLOCK();
}

/* A copy from the disc (size bytes) to `to` on the FlippyDrive starts: the SD card is chosen and checked for room.
 * 0, or a STAGE_RESULT_* refusal; from then on `to` stands for the temp file until stage_end. */
static int stage_begin(const char *from, const char *to, u64 size)
{
	char rest[PATH_MAX_LEN], need[24], fp[PATH_MAX_LEN + 8];
	fmt_size(need, size);
	ST_LOCK();
	int dev = split_path(to, rest), sd = -1, r = 0;
	if (dev < 0 || devices[dev].kind != DEV_FLIPPY) r = FLIPPY_RESULT_DENIED;
	else if (stage.phase) r = STAGE_RESULT_BUSY;
	else if (cfg.disc_staging == STAGE_OFF) r = STAGE_RESULT_OFF;
	else {
		int only = cfg.disc_staging;                         /* 0: the first SD card with room */
		for (int d = 1; d <= 3 && sd < 0; d++) {
			u64 total, free;
			if (only && d != only) continue;
			if (!devices[d].mounted) {
				if (only) snprintf(stage_why, sizeof(stage_why), "/%s is not there to read the disc to first", devices[d].folder);
				continue;
			}
			if (fat_space(d, &total, &free) || free < size + STAGE_SLACK) {
				if (only) snprintf(stage_why, sizeof(stage_why), "not enough room on /%s to read the disc to first (%s needed)", devices[d].folder, need);
				continue;
			}
			sd = d;
		}
		if (sd < 0) {
			if (!only) snprintf(stage_why, sizeof(stage_why), "no SD card has room to read the disc to first (%s needed)", need);
			r = STAGE_RESULT_ROOM;
		}
	}
	if (!r) {
		fat_path(sd, STAGE_DIR, fp, sizeof(fp));
		mkdir(fp, 0777);
		fat_path(sd, STAGE_TEMP, fp, sizeof(fp));
		unlink(fp);
		memset(&stage, 0, sizeof(stage));
		stage.phase = STAGE_COPY;
		stage.sd = sd;
		stage.size = size;
		stage.started = now_ms();
		snprintf(stage.target, sizeof(stage.target), "%s", to);
		snprintf(stage.rest, sizeof(stage.rest), "%s", rest);
	}
	ST_UNLOCK();
	if (!r) log_info(DEVN_DISC, "copying %s to %s through /%s (%s)", from, to, devices[sd].folder, need);
	return r;
}

/* The writer of the target is done. ok: everything was written (the temp file is as big as the disc): the move may
 * start (now: the caller moves it itself, else the background thread does); else the copy is dropped. 1: the move is wanted. */
static int stage_end(const char *to, int ok, int now)
{
	int move = 0;
	ST_LOCK();
	if (stage.phase == STAGE_COPY && !strcasecmp(to, stage.target)) {
		if (ok && stage_size() == stage.size) { stage.phase = now ? STAGE_MOVE_NOW : STAGE_MOVE; stage.read_ms = now_ms() - stage.started; move = 1; }
		else { stage_drop(); log_info(DEVN_DISC, "copy to %s broken off, nothing kept", stage.target); }
	}
	ST_UNLOCK();
	return move;
}

/* The temp file goes to the FlippyDrive, one step at a time (stage_move_step), so the background thread can do it in
 * slices between its other work when no thread is free (stage_tick). The target is opened when the disc is let go:
 * the bus goes back with the drive's motor stopped (di_flippy_ok). Only the one mover touches mv. */
#define STAGE_SLICE_MS 400                     /* one slice of a move on the background thread */
#define STAGE_MOVER_STACK (64 * 1024)
static struct {
	vfile in, out;
	u8 *buf;
	flippyfileinfo *fi_in, *fi_out;
	char tmp[PATH_MAX_LEN], to[PATH_MAX_LEN];
	u64 size, off;
	u32 started, open_t0;
	int in_open, opened, xf, result;
} mv;

/* the move starts: 0, or a result code (stage_move_end then ends it) */
static int stage_move_begin(int xf)
{
	char tm[24];
	ST_LOCK();
	if (stage.phase != STAGE_MOVE && stage.phase != STAGE_MOVE_NOW) { ST_UNLOCK(); return FLIPPY_RESULT_NO_FILE; }
	stage.phase = STAGE_MOVING;
	memset(&mv, 0, sizeof(mv));
	snprintf(mv.tmp, sizeof(mv.tmp), "/%s%s", devices[stage.sd].folder, STAGE_TEMP);
	snprintf(mv.to, sizeof(mv.to), "%s", stage.target);
	mv.size = stage.size;
	mv.started = stage.started;
	mv.xf = xf;
	u32 read_ms = stage.read_ms;
	ST_UNLOCK();
	log_info(DEVN_DISC, "read to %s in %s, moving it to %s", mv.tmp, fmt_time(tm, read_ms), mv.to);
	mv.buf = memalign(32, STAGE_BUF);
	mv.fi_in = memalign(32, sizeof(flippyfileinfo));
	mv.fi_out = memalign(32, sizeof(flippyfileinfo));
	mv.result = mv.buf && mv.fi_in && mv.fi_out ? v_open(mv.tmp, &mv.in, mv.fi_in, 0, 0) : FLIPPY_RESULT_NOT_ENOUGH_CORE;
	mv.in_open = !mv.result;
	mv.open_t0 = now_ms();
	return mv.result;
}

/* One step: opens the target once the disc lets go of the bus, then copies for up to ms milliseconds (0: to the end).
 * 2: still waiting for the FlippyDrive, 1: more to do, 0: the move is over (stage_move_end next). */
static int stage_move_step(u32 ms)
{
	if (!mv.result && !mv.opened) {
		ST_LOCK();
		stage.bypass = 1;
		int r = x_open(mv.to, &mv.out, mv.fi_out, 1, 0);
		stage.bypass = 0;
		ST_UNLOCK();
		if (r == FLIPPY_RESULT_LOCKED && !quitting && now_ms() - mv.open_t0 <= 120000) return 2;   /* the disc may still be held a moment (a client's open file, the lid check) */
		mv.result = r;
		mv.opened = !r;
	}
	for (u32 t0 = now_ms(); !mv.result && mv.off < mv.size && (!ms || now_ms() - t0 < ms); ) {
		u32 n = mv.size - mv.off > STAGE_BUF ? STAGE_BUF : (u32)(mv.size - mv.off);
		if (v_read(&mv.in, mv.buf, n, (u32)mv.off)) mv.result = FLIPPY_RESULT_DISK_ERR;
		else {
			ST_LOCK();
			stage.bypass = 1;
			if (x_write(&mv.out, mv.buf, n, (u32)mv.off)) mv.result = FLIPPY_RESULT_DISK_ERR;
#ifdef GCREMOTE_HOST
			if (getenv("GCREMOTE_TEST_MOVE_SLOW")) usleep(atoi(getenv("GCREMOTE_TEST_MOVE_SLOW")) * 1000);   /* tests: a slow FlippyDrive */
#endif
			stage.bypass = 0;
			ST_UNLOCK();
		}
		mv.off += n;
		xfer_touch(mv.xf);
		if (mv.xf >= 0) atomic_store(&xfer_progress[mv.xf], 1 + (int)(mv.off * 100 / mv.size));
		if (quitting && !mv.result) mv.result = SAVE_RESULT_STOPPING;
	}
	return !mv.result && mv.off < mv.size;
}

/* the move is over (done or failed): the temp file goes, and a half target too. 0 or a result code. */
static int stage_move_end(void)
{
	char sz[24], tm[24];
	int r = mv.result;
	if (mv.opened && v_close(&mv.out) && !r) r = FLIPPY_RESULT_DISK_ERR;
	if (mv.in_open) v_close(&mv.in);
	free(mv.buf);
	free(mv.fi_in);
	free(mv.fi_out);
	ST_LOCK();
	if (r && mv.opened) { stage.bypass = 1; x_delete(mv.to); }      /* no half file under the target's name */
	stage_drop();
	ST_UNLOCK();
	if (r) log_err(DEVN_DISC, "moving %s to %s failed: %s", mv.tmp, mv.to, reason_text(r));
	else log_info(DEVN_DISC, "%s copied (%s in %s)", mv.to, fmt_size(sz, mv.size), fmt_time(tm, now_ms() - mv.started));
	memset(&mv, 0, sizeof(mv));
	return r;
}

/* the whole move on the caller's thread (FTP SITE CPTO and the shell copy, and the mover thread). 0 or a result code. */
static int stage_move(int xf)
{
	if (!stage_move_begin(xf))
		for (int k; (k = stage_move_step(0)); ) if (k == 2) usleep(250000);
	return stage_move_end();
}

/* A move an SMB copy left behind when it closed the target is not done on the background thread itself, which also
 * looks for cards, answers names and keeps the clock (a full disc takes over 20 minutes): it gets its own thread, which
 * ends with the move. libogc2 has 16 threads and the default settings use 15, so when none is free (LWP_CreateThread
 * fails) the background thread moves it in slices of STAGE_SLICE_MS between its other work. */
static atomic_int stage_mover;                 /* 0 no mover thread, 1 it runs, 2 it is done (the background thread joins it) */
static lwp_t stage_mover_th;
static void *stage_mover_stack;
static int stage_slicing, stage_slice_xf;      /* the background thread moves in slices (only it touches these) */

static void *stage_mover_run(void *arg)
{
	int xf = xfer_begin();
	stage_move(xf);
	xfer_end(xf);
	atomic_store(&stage_mover, 2);
	return NULL;
}

/* the background thread, once per round: 1 while it moves in slices (its round then does not wait) */
static int stage_tick(void)
{
	if (atomic_load(&stage_mover) == 2) {
		LWP_JoinThread(stage_mover_th, NULL);
		free(stage_mover_stack);
		stage_mover_stack = NULL;
		atomic_store(&stage_mover, 0);
	}
	if (atomic_load(&stage_mover)) return 0;
	if (stage_slicing) {
		int k = stage_move_step(STAGE_SLICE_MS);
		if (k) return k == 1;
		stage_move_end();
		xfer_end(stage_slice_xf);
		stage_slicing = 0;
		return 0;
	}
	ST_LOCK();
	int want = stage.phase == STAGE_MOVE;
	ST_UNLOCK();
	if (!want) return 0;
#ifdef GCREMOTE_HOST
	if (getenv("GCREMOTE_TEST_STAGE_MOVE_MS")) usleep(atoi(getenv("GCREMOTE_TEST_STAGE_MOVE_MS")) * 1000);   /* tests: the target is seen while it waits */
	int no_thread = getenv("GCREMOTE_TEST_NO_THREAD") != NULL;                                                /* tests: as if all 16 threads were used */
#else
	int no_thread = 0;
#endif
	void *stk = no_thread ? NULL : memalign(32, STAGE_MOVER_STACK);
	atomic_store(&stage_mover, 1);
	if (stk && LWP_CreateThread(&stage_mover_th, stage_mover_run, NULL, stk, STAGE_MOVER_STACK, 50) == 0) {
		stage_mover_stack = stk;
		return 0;
	}
	atomic_store(&stage_mover, 0);
	free(stk);
	log_info(DEVN_DISC, "no thread free for the move, it runs in parts between the other background work");
	stage_slice_xf = xfer_begin();
	if (stage_move_begin(stage_slice_xf)) { stage_move_end(); xfer_end(stage_slice_xf); return 0; }
	stage_slicing = 1;
	return 1;
}

/* the move that is running when gcremote leaves: 1 while the mover thread still runs (it stops at its next block) */
static int stage_busy(void) { return atomic_load(&stage_mover) == 1; }

/* An SMB copy has just let go of the FlippyDrive (it opened the target there): the disc can only be read after the
 * FlippyDrive was idle a while (disc_free). Interim answers keep the client waiting. */
static void stage_wait_disc(void)
{
	for (u32 t0 = now_ms(); !disc_free() && now_ms() - t0 < FLIPPY_IDLE_MS + 2000; ) { usleep(50000); smb_wait_tick(); }
}
