/*
 * stage_impl.h - disc to FlippyDrive copies through an SD card ([disc] copy_staging), included into main.c.
 *
 * The disc drive and the FlippyDrive share one bus. Copied block by block, every switch of the bus made the disc spin
 * up again, and the switch hung when the motor changed speed (commit 74acdbe). So such a copy reads the whole disc to a
 * file on an SD card first, in one go with the disc spinning, and then moves that file to the FlippyDrive, with the
 * drive's motor stopped before the bus goes back (di_flippy_ok, dvd_impl.h).
 *
 * While a copy runs, the target path on the FlippyDrive stands for the temp file: opens, sizes and listings of that
 * path use it (stage_find in x_open_file, x_filesize, x_listdir and x_delete), so a client sees the file being copied
 * where it asked for it, and writes to it land in the temp file. The temp file is deleted after a copy that failed or
 * was broken off, and at start.
 *
 * Two kinds of copies use it:
 * - A copy the server does itself (one at a time, one disc read). FTP SITE CPTO and the shell copy and move
 *   (copy_file_run) read the disc and move the file in the same call. An SMB copy is driven by the client's CopyChunk
 *   requests (smb_copy_chunks). When they come in order (Explorer, the Finder, smbclient) the move runs inside the
 *   last of them, so the client's progress bar covers both halves (smb_copy_split); else the file is moved when the
 *   client closes the target (stage_tick).
 * - A client that copies through the PC (the Mac Finder: it reads the disc file and writes it back) opens a file on
 *   the FlippyDrive for writing while the disc is read, when every FlippyDrive call answers "busy". Such a write
 *   (SMB, FTP STOR) goes to a temp file as well (stage_plain_begin) and is moved when its writers are done.
 * A move runs on a thread of its own, or in slices on the background thread when no thread is free (stage_tick).
 */

#define STAGE_DIR "/.gcremote"
#define STAGE_SLOTS 4                          /* temp files at once: a copy through the PC writes small files next to the big one (the Finder's ._ files) */
#define STAGE_SLACK (1u << 20)                 /* room left over on the SD card: the folder entries and the FAT */
#define STAGE_BUF (256 * 1024)
#define STAGE_SLICE_MS 400                     /* one slice of a move on the background thread */
#define STAGE_MOVER_STACK (64 * 1024)

enum { STAGE_NONE, STAGE_COPY, STAGE_MOVE, STAGE_MOVE_NOW, STAGE_MOVING };   /* MOVE: for the mover, MOVE_NOW: for the copy's own thread */
typedef struct stage_slot {
	int phase;                                 /* under st_lock */
	int plain;                                 /* a client's own write (not a copy by the server): size unknown, ends with its writers */
	int writers, failed;                       /* plain: the SMB handles and FTP uploads writing it; one of them broke off */
	int sd;                                    /* the SD card with the temp file */
	char temp[32];                             /* "/.gcremote/disc-copy-<n>.tmp" on that card */
	char target[PATH_MAX_LEN];                 /* the FlippyDrive path, as the client gave it ("/flippy/Games/x.iso") */
	char rest[PATH_MAX_LEN];                   /* the same on the FlippyDrive ("/Games/x.iso") */
	u64 size;                                  /* the disc's size; plain: what was written, known at the end */
	u32 started, read_ms;                      /* now_ms() at the start, and how long the disc was read, for the log */
	/* the move (stage_move_step), touched only by the one thread that moves this slot */
	vfile in, out;
	u8 *buf;
	flippyfileinfo *fi_in, *fi_out;
	char tmp[PATH_MAX_LEN];
	u64 off;
	u32 open_t0;
	int in_open, opened, xf, result;
} stage_slot;
static stage_slot stage[STAGE_SLOTS];
static int stage_bypass;                       /* under st_lock: the move itself opens the real target */
static char stage_why[128];                    /* the reason for STAGE_RESULT_ROOM */

/* Caller holds st_lock. The running copy whose target is rest on dev, served from its temp file, or NULL. */
static stage_slot *stage_find(int dev, const char *rest)
{
	if (stage_bypass || devices[dev].kind != DEV_FLIPPY) return NULL;
	for (int i = 0; i < STAGE_SLOTS; i++)
		if (stage[i].phase && !strcasecmp(rest, stage[i].rest)) return &stage[i];
	return NULL;
}

/* Caller holds st_lock: the slot whose target is the client path to, or NULL */
static stage_slot *stage_by_target(const char *to)
{
	for (int i = 0; i < STAGE_SLOTS; i++)
		if (stage[i].phase && !strcasecmp(to, stage[i].target)) return &stage[i];
	return NULL;
}

static int stage_owns(const char *path)
{
	ST_LOCK();
	stage_slot *sl = stage_by_target(path);
	int r = sl && sl->phase == STAGE_COPY && !sl->plain;
	ST_UNLOCK();
	return r;
}

/* Caller holds st_lock: the size of the temp file so far */
static u64 stage_size(const stage_slot *sl)
{
	s64 n = x_storage_filesize(sl->sd, sl->temp);
	return n > 0 ? (u64)n : 0;
}

/* Caller holds st_lock: the temp file goes */
static void stage_drop(stage_slot *sl)
{
	char fp[PATH_MAX_LEN + 8];
	fat_path(sl->sd, sl->temp, fp, sizeof(fp));
	unlink(fp);
	sl->phase = STAGE_NONE;
}

static s64 stage_filesize(stage_slot *sl) { return (s64)stage_size(sl); }

/* Caller holds st_lock: an open of the target opens the temp file. Only the copy (or the plain writers) write to it. */
static int stage_open(stage_slot *sl, vfile *vf, flippyfileinfo *fi, int write, u32 offset)
{
	if (write && sl->phase != STAGE_COPY) return FLIPPY_RESULT_LOCKED;
	int r = x_open_file(sl->sd, sl->temp, vf, fi, write, offset);
	if (!r && write && sl->plain) vf->staged = 1;
	return r;
}

/* Caller holds st_lock: the target is deleted (a client broke the copy off): the copy is dropped, and the empty file
 * the client made on the FlippyDrive goes too (a write through the PC made none) */
static int stage_delete(stage_slot *sl, const char *rest)
{
	if (sl->phase != STAGE_COPY || (sl->plain && sl->writers)) return FLIPPY_RESULT_LOCKED;   /* not while a client still writes it */
	int plain = sl->plain;
	stage_drop(sl);
	log_info(DEVN_DISC, "copy to %s broken off, nothing kept", sl->target);
	if (plain) return 0;
	int r = flippy_unlink_cached(rest);
	return r == FLIPPY_RESULT_NO_FILE ? 0 : r;
}

/* Caller holds st_lock. A listing of a folder on the FlippyDrive shows each target in it as big as its temp file. */
static void stage_list(const char *rest, dirlist *dl)
{
	for (int k = 0; k < STAGE_SLOTS; k++) {
		stage_slot *sl = &stage[k];
		if (!sl->phase) continue;
		const char *slash = strrchr(sl->rest, '/');
		size_t n = slash - sl->rest;
		if (part_leaf(slash + 1)) continue;                /* an FTP upload's part file is not shown (x_parts_sweep) */
		if (strlen(rest) != (n ? n : 1) || strncasecmp(rest, sl->rest, n ? n : 1)) continue;
		u64 size = stage_size(sl);
		int i = 0;
		for (; i < dl->n; i++)
			if (!dl->e[i].isdir && !strcasecmp(dl->e[i].name, slash + 1)) { dl->e[i].size = size; break; }
		if (i < dl->n) continue;
		time_t t = time(NULL);
		struct tm tmv;
		if (!gmtime_r(&t, &tmv)) memset(&tmv, 0, sizeof(tmv));
		dirlist_add(dl, slash + 1, 0, size, tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday ? tmv.tm_mday : 1);
	}
}

/* At start: temp files left by a copy that did not finish (gcremote was stopped, the console turned off): every
 * /.gcremote/disc-copy*.tmp on every SD card */
static void stage_cleanup(void)
{
	ST_LOCK();
	for (int d = 1; d <= 3; d++) {
		char fp[PATH_MAX_LEN + 8];
		if (!devices[d].mounted) continue;
		fat_path(d, STAGE_DIR, fp, sizeof(fp));
		DIR *dir = opendir(fp);
		if (!dir) continue;
		struct dirent *e;
		char names[8][64];
		int n = 0;
		while ((e = readdir(dir)) && n < 8) {
			size_t l = strlen(e->d_name);
			if (l < sizeof(names[0]) && !strncasecmp(e->d_name, "disc-copy", 9) && l >= 13 && !strcasecmp(e->d_name + l - 4, ".tmp"))
				snprintf(names[n++], sizeof(names[0]), "%s", e->d_name);
		}
		closedir(dir);
		for (int i = 0; i < n; i++) {
			char rest[96];
			snprintf(rest, sizeof(rest), "%s/%s", STAGE_DIR, names[i]);
			fat_path(d, rest, fp, sizeof(fp));
			if (!unlink(fp)) log_info(devices[d].folder, "deleted %s, left by a disc copy that did not finish", rest);
		}
	}
	ST_UNLOCK();
}

/* Caller holds st_lock: a free slot, or NULL */
static stage_slot *stage_free_slot(void)
{
	for (int i = 0; i < STAGE_SLOTS; i++) if (!stage[i].phase) return &stage[i];
	return NULL;
}

/* Caller holds st_lock: room on SD card d still free after the temp files that are being written there */
static int stage_room(int d, u64 need)
{
	u64 total, free, taken = 0;
	if (fat_space(d, &total, &free)) return 0;
	for (int i = 0; i < STAGE_SLOTS; i++)
		if (stage[i].phase == STAGE_COPY && stage[i].sd == d && stage[i].size > stage_size(&stage[i])) taken += stage[i].size - stage_size(&stage[i]);
	return free >= taken + need + STAGE_SLACK;
}

/* Caller holds st_lock: the SD card for a temp file of `size` bytes (-1: none, stage_why says why; r is set).
 * what: for the reason, "to read the disc to first" or "to keep the file on first" */
static int stage_pick(u64 size, const char *what, int *r)
{
	char need[24];
	int only = cfg.disc_staging, sd = -1;                    /* 0: the first SD card with room */
	fmt_size(need, size);
	if (only == STAGE_OFF) { *r = STAGE_RESULT_OFF; return -1; }
	for (int d = 1; d <= 3 && sd < 0; d++) {
		if (only && d != only) continue;
		if (!devices[d].mounted) {
			if (only) snprintf(stage_why, sizeof(stage_why), "/%s is not there %s", devices[d].folder, what);
			continue;
		}
		if (!stage_room(d, size)) {
			if (only) snprintf(stage_why, sizeof(stage_why), "not enough room on /%s %s (%s needed)", devices[d].folder, what, need);
			continue;
		}
		sd = d;
	}
	if (sd < 0) {
		if (!only) snprintf(stage_why, sizeof(stage_why), "no SD card has room %s (%s needed)", what, need);
		*r = STAGE_RESULT_ROOM;
	}
	return sd;
}

/* Caller holds st_lock: the slot starts writing to a fresh temp file on sd */
static void stage_start(stage_slot *sl, int sd, const char *to, const char *rest, u64 size, int plain)
{
	char fp[PATH_MAX_LEN + 8];
	int k = sl - stage;
	memset(sl, 0, sizeof(*sl));
	snprintf(sl->temp, sizeof(sl->temp), STAGE_DIR "/disc-copy-%d.tmp", k + 1);
	fat_path(sd, STAGE_DIR, fp, sizeof(fp));
	mkdir(fp, 0777);
	fat_path(sd, sl->temp, fp, sizeof(fp));
	unlink(fp);
	sl->phase = STAGE_COPY;
	sl->plain = plain;
	sl->sd = sd;
	sl->size = size;
	sl->started = now_ms();
	snprintf(sl->target, sizeof(sl->target), "%s", to);
	snprintf(sl->rest, sizeof(sl->rest), "%s", rest);
}

/* A copy from the disc (size bytes) to `to` on the FlippyDrive starts: the SD card is chosen and checked for room.
 * 0, or a STAGE_RESULT_* refusal; from then on `to` stands for the temp file until stage_end. */
static int stage_begin(const char *from, const char *to, u64 size)
{
	char rest[PATH_MAX_LEN], need[24];
	fmt_size(need, size);
	ST_LOCK();
	int dev = split_path(to, rest), sd = -1, r = 0;
	stage_slot *sl = NULL;
	if (dev < 0 || devices[dev].kind != DEV_FLIPPY) r = FLIPPY_RESULT_DENIED;
	else {
		for (int i = 0; i < STAGE_SLOTS && !r; i++) if (stage[i].phase && !stage[i].plain) r = STAGE_RESULT_BUSY;   /* one disc read at a time */
		if (!r && !(sl = stage_free_slot())) r = STAGE_RESULT_BUSY;
		if (!r) sd = stage_pick(size, "to read the disc to first", &r);
	}
	if (!r) stage_start(sl, sd, to, rest, size, 0);
	ST_UNLOCK();
	if (!r) log_info(DEVN_DISC, "copying %s to %s through /%s (%s)", from, to, devices[sd].folder, need);
	return r;
}

/* Caller holds st_lock, inside x_open_file: rest on the FlippyDrive is opened for writing from the start while the
 * disc holds the bus. With stage_plain_ok (SMB and FTP writes) and the setting Where disc copies wait not Off, the write goes to a temp file
 * on an SD card instead of being refused: as much room as the disc is needed (the file's size is not known yet; the
 * client most likely copies the disc file). The slot to open, or NULL (refused as busy, as before). */
static stage_slot *stage_plain_begin(const char *rest)
{
	if (!stage_plain_ok) return NULL;
	stage_slot *sl = stage_free_slot();
	if (!sl) return NULL;
	u64 need = dvd_size ? dvd_size : DVD_GC_SIZE;
	for (int i = 0; i < STAGE_SLOTS; i++) if (stage[i].phase == STAGE_COPY && stage[i].plain) need = 0;   /* the files next to it are small */
	int r = 0, sd = stage_pick(need, "to keep the file on first", &r);
	if (sd < 0) {
		log_info(DEVN_FLIPPY, "/%s%s cannot be written while the disc is read: %s", DEVN_FLIPPY, rest,
		         r == STAGE_RESULT_OFF ? "the setting Where disc copies wait is Off" : stage_why);
		return NULL;
	}
	char to[PATH_MAX_LEN];
	if (snprintf(to, sizeof(to), "/%s%s", DEVN_FLIPPY, rest) >= (int)sizeof(to)) return NULL;
	stage_start(sl, sd, to, rest, 0, 1);
	log_info(DEVN_FLIPPY, "%s is written to /%s first while the disc is read, then moved", to, devices[sd].folder);
	return sl;
}

/* A plain write opened the temp file of `to` (vfile.staged): one more writer, which ends with stage_end */
static void stage_join(const char *to)
{
	ST_LOCK();
	stage_slot *sl = stage_by_target(to);
	if (sl && sl->plain && sl->phase == STAGE_COPY) sl->writers++;
	ST_UNLOCK();
}

/* The FTP upload of a plain write is done: its temp file (staged as <name>.gcremote-part) takes the name `to` */
static void stage_rename(const char *from, const char *to)
{
	char rest[PATH_MAX_LEN];
	ST_LOCK();
	stage_slot *sl = stage_by_target(from);
	if (sl && sl->plain && split_path(to, rest) >= 0) {
		snprintf(sl->target, sizeof(sl->target), "%s", to);
		snprintf(sl->rest, sizeof(sl->rest), "%s", rest);
	}
	ST_UNLOCK();
}

/* A writer of the target is done. ok: everything was written (a server copy: the temp file is as big as the disc;
 * a plain write: the client closed it normally). When the last writer is done the move may start (now: the caller
 * moves it itself, else the mover does); else the copy is dropped. The slot's number + 1 when the move is wanted, else 0. */
static int stage_end(const char *to, int ok, int now)
{
	int move = 0;
	ST_LOCK();
	stage_slot *sl = stage_by_target(to);
	if (sl && sl->phase == STAGE_COPY) {
		if (sl->plain) {
			if (!ok) sl->failed = 1;
			if (sl->writers > 0) sl->writers--;
			if (!sl->writers) {
				if (!sl->failed) { sl->size = stage_size(sl); ok = 1; }
				else ok = 0;
			} else sl = NULL;                                 /* another writer still has it open */
		} else if (stage_size(sl) != sl->size) ok = 0;
		if (sl && ok) { sl->phase = now ? STAGE_MOVE_NOW : STAGE_MOVE; sl->read_ms = now_ms() - sl->started; move = (int)(sl - stage) + 1; }
		else if (sl) { stage_drop(sl); log_info(DEVN_DISC, "copy to %s broken off, nothing kept", sl->target); }
	}
	ST_UNLOCK();
	return move;
}

/* The temp file goes to the FlippyDrive, one step at a time (stage_move_step), so the background thread can do it in
 * slices between its other work when no thread is free (stage_tick). The target is opened when the disc is let go:
 * the bus goes back with the drive's motor stopped (di_flippy_ok). */

/* the move starts: 0, or a result code (stage_move_end then ends it) */
static int stage_move_begin(stage_slot *sl, int xf)
{
	char tm[24];
	ST_LOCK();
	if (sl->phase != STAGE_MOVE && sl->phase != STAGE_MOVE_NOW) { ST_UNLOCK(); return FLIPPY_RESULT_NO_FILE; }
	sl->phase = STAGE_MOVING;
	snprintf(sl->tmp, sizeof(sl->tmp), "/%s%s", devices[sl->sd].folder, sl->temp);
	sl->off = 0;
	sl->opened = sl->in_open = sl->result = 0;
	sl->xf = xf;
	u32 read_ms = sl->read_ms;
	ST_UNLOCK();
	log_info(DEVN_DISC, "read to %s in %s, moving it to %s", sl->tmp, fmt_time(tm, read_ms), sl->target);
	sl->buf = memalign(32, STAGE_BUF);
	sl->fi_in = memalign(32, sizeof(flippyfileinfo));
	sl->fi_out = memalign(32, sizeof(flippyfileinfo));
	sl->result = sl->buf && sl->fi_in && sl->fi_out ? v_open(sl->tmp, &sl->in, sl->fi_in, 0, 0) : FLIPPY_RESULT_NOT_ENOUGH_CORE;
	sl->in_open = !sl->result;
	sl->open_t0 = now_ms();
	return sl->result;
}

/* One step: opens the target once the disc lets go of the bus, then copies for up to ms milliseconds (0: to the end).
 * 2: still waiting for the FlippyDrive, 1: more to do, 0: the move is over (stage_move_end next). */
static int stage_move_step(stage_slot *sl, u32 ms)
{
	if (!sl->result && !sl->opened) {
		ST_LOCK();
		stage_bypass = 1;
		int r = x_open(sl->target, &sl->out, sl->fi_out, 1, 0);
		stage_bypass = 0;
		ST_UNLOCK();
		if (r == FLIPPY_RESULT_LOCKED && !quitting && now_ms() - sl->open_t0 <= 120000) return 2;   /* the disc may still be held a moment (a client's open file, the lid check) */
		sl->result = r;
		sl->opened = !r;
	}
	for (u32 t0 = now_ms(); !sl->result && sl->off < sl->size && (!ms || now_ms() - t0 < ms); ) {
		u32 n = sl->size - sl->off > STAGE_BUF ? STAGE_BUF : (u32)(sl->size - sl->off);
		if (v_read(&sl->in, sl->buf, n, (u32)sl->off)) sl->result = FLIPPY_RESULT_DISK_ERR;
		else {
			ST_LOCK();
			stage_bypass = 1;
			if (x_write(&sl->out, sl->buf, n, (u32)sl->off)) sl->result = FLIPPY_RESULT_DISK_ERR;
#ifdef GCREMOTE_HOST
			if (getenv("GCREMOTE_TEST_MOVE_SLOW")) usleep(atoi(getenv("GCREMOTE_TEST_MOVE_SLOW")) * 1000);   /* tests: a slow FlippyDrive */
#endif
			stage_bypass = 0;
			ST_UNLOCK();
		}
		sl->off += n;
		xfer_touch(sl->xf);
		if (sl->xf >= 0) atomic_store(&xfer_progress[sl->xf], 1 + (int)(sl->off * 100 / sl->size));
		if (quitting && !sl->result) sl->result = SAVE_RESULT_STOPPING;
	}
	return !sl->result && sl->off < sl->size;
}

/* the move is over (done or failed): the temp file goes, and a half target too. 0 or a result code. */
static int stage_move_end(stage_slot *sl)
{
	char sz[24], tm[24];
	int r = sl->result;
	if (sl->opened && v_close(&sl->out) && !r) r = FLIPPY_RESULT_DISK_ERR;
	if (sl->in_open) v_close(&sl->in);
	free(sl->buf);
	free(sl->fi_in);
	free(sl->fi_out);
	sl->buf = NULL;
	sl->fi_in = sl->fi_out = NULL;
	ST_LOCK();
	if (r && sl->opened) { stage_bypass = 1; x_delete(sl->target); stage_bypass = 0; }   /* no half file under the target's name */
	stage_drop(sl);
	ST_UNLOCK();
	if (r) log_err(DEVN_DISC, "moving %s to %s failed: %s", sl->tmp, sl->target, reason_text(r));
	else log_info(DEVN_DISC, "%s copied (%s in %s)", sl->target, fmt_size(sz, sl->size), fmt_time(tm, now_ms() - sl->started));
	return r;
}

/* the whole move of slot k on the caller's thread (FTP SITE CPTO and the shell copy, and the mover thread). gone: asked
 * between steps whether the client went away (then the move stops and nothing is kept), NULL for none. 0 or a result code. */
static int stage_move(int k, int xf, int (*gone)(void *), void *arg)
{
	stage_slot *sl = &stage[k];
	if (!stage_move_begin(sl, xf))
		for (int s; (s = stage_move_step(sl, gone ? 500 : 0)); ) {
			if (gone && gone(arg)) { sl->result = COPY_RESULT_GONE; break; }
			if (s == 2) usleep(250000);
		}
	return stage_move_end(sl);
}

/* Caller holds st_lock: the next slot waiting for the mover, or -1 */
static int stage_next_move(void)
{
	for (int i = 0; i < STAGE_SLOTS; i++) if (stage[i].phase == STAGE_MOVE) return i;
	return -1;
}

/* A move an SMB copy (or a write through the PC) left behind is not done on the background thread itself, which also
 * looks for cards, answers names and keeps the clock (a full disc takes over 20 minutes): it gets its own thread, which
 * ends when nothing is left to move. libogc2 has 16 threads and the default settings use 15, so when none is free
 * (LWP_CreateThread fails) the background thread moves in slices of STAGE_SLICE_MS between its other work. */
static atomic_int stage_mover;                 /* 0 no mover thread, 1 it runs, 2 it is done (the background thread joins it) */
static lwp_t stage_mover_th;
static void *stage_mover_stack;
static int stage_slicing = -1, stage_slice_xf;  /* the slot the background thread moves in slices, -1 none (only it touches these) */

static void *stage_mover_run(void *arg)
{
	int xf = xfer_begin();
	for (;;) {
		ST_LOCK();
		int k = stage_next_move();
		ST_UNLOCK();
		if (k < 0 || quitting) break;
		stage_move(k, xf, NULL, NULL);
	}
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
	if (stage_slicing >= 0) {
		int s = stage_move_step(&stage[stage_slicing], STAGE_SLICE_MS);
		if (s) return s == 1;
		stage_move_end(&stage[stage_slicing]);
		xfer_end(stage_slice_xf);
		stage_slicing = -1;
		return 0;
	}
	ST_LOCK();
	int k = stage_next_move();
	ST_UNLOCK();
	if (k < 0) return 0;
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
	if (stage_move_begin(&stage[k], stage_slice_xf)) { stage_move_end(&stage[k]); xfer_end(stage_slice_xf); return 0; }
	stage_slicing = k;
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
