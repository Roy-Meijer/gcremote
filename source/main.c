#define _GNU_SOURCE   /* strcasestr */
/*
 * gcremote: FTP server and main loop, runs on the GameCube to give network access to its cards.
 * Folders: see devnames.h (the one place with the names; there are no aliases, only those names work in paths).
 * Card access is serialised by st_lock; per-transfer state lives in the session.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdarg.h>
#include <ctype.h>
#include <errno.h>
#include <stdatomic.h>
#include <malloc.h>
#include <time.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <gccore.h>
#include <ogc/card.h>
#include <ogc/timesupp.h>
#include <network.h>
#include <fat.h>
#include <sdcard/gcsd.h>
#include <ogc/dvd.h>
#include <ogc/mmce.h>
#include "flippy.h"
#ifndef GCREMOTE_HOST
#include "exiguard.h"
#endif

/* FlippyDrive takes the bus only for actual I/O, and cannot preempt an open disc file. */
static int di_flippy_ok(void);
static int disc_has_bus(void);
static int disc_free(void);
#ifndef GCREMOTE_HOST
static u32 di_take_back(void);
#endif
#define flippy_open(...)      (di_flippy_ok() ? flippy_open(__VA_ARGS__) : FLIPPY_RESULT_LOCKED)
#define flippy_close(...)     (di_flippy_ok() ? flippy_close(__VA_ARGS__) : FLIPPY_RESULT_LOCKED)
#define flippy_pread(...)     (di_flippy_ok() ? flippy_pread(__VA_ARGS__) : FLIPPY_RESULT_LOCKED)
#define flippy_pwrite(...)    (di_flippy_ok() ? flippy_pwrite(__VA_ARGS__) : FLIPPY_RESULT_LOCKED)
#define flippy_opendir(...)   (di_flippy_ok() ? flippy_opendir(__VA_ARGS__) : FLIPPY_RESULT_LOCKED)
#define flippy_readdir(...)   (di_flippy_ok() ? flippy_readdir(__VA_ARGS__) : FLIPPY_RESULT_LOCKED)
#define flippy_closedir(...)  (di_flippy_ok() ? flippy_closedir(__VA_ARGS__) : FLIPPY_RESULT_LOCKED)
#define flippy_closefrom(...) (di_flippy_ok() ? flippy_closefrom(__VA_ARGS__) : FLIPPY_RESULT_LOCKED)
#include "dolrun.h"
#include "format.h"
#include "tvscreen.h"
#include "tvdraw.h"
#include "devnames.h"
#include "logfmt.h"

#define BUILD         "2026-12-12h"
#if defined(__has_include)
#if __has_include("buildinfo.h")
#include "buildinfo.h"                   /* VERSION, GIT_HASH and BUILD_MARK, written by the Makefile (tools/version.sh decides them) */
#endif
#endif
#ifndef VERSION
#define VERSION       "0.0.0-unknown"    /* no version given to the build: not a release, and older than any release for update */
#endif
#ifndef GIT_HASH
#define GIT_HASH      "0000000"          /* host tests and other builds without the Makefile */
#endif
#ifndef BUILD_MARK
#define BUILD_MARK    "+"                /* "" = a release build; anything else is newer than the release or modified */
#endif
#define CTRL_PORT     21
#define PASV_BASE     50000
#define PASV_RANGE    100
#define IO_SIZE       (64 * 1024)
#define PATH_MAX_LEN  FLIPPY_MAX_PATH
/* lwIP in libogc2 has only 16 sockets: 2 listeners + NetBIOS + 3 FTP x 2 + 2 SSH = 11,
 * leaving a few spare for overlap, clock/DNS queries and refusing a connection. */
#define MAX_SESSIONS  3
#define MAX_DOL_SIZE  (12 * 1024 * 1024)
#define LOG_SIZE      16384
#define RESCAN_MS     1000      /* look for inserted/removed devices at most this often */
#define SD_CACHE_PAGES 16
static int sd_page_sectors = 8;  /* sectors per card read; [sdcard] sectors in config.ini (some adapters fail at 64) */
#ifndef IDLE_KICK_MS
#define IDLE_KICK_MS  30000      /* an idle session this old may be closed to make room */
#endif

static GXRModeObj *rmode;
static void *xfb;
static char localip[16];
static u64 boot_time;
static atomic_uint free_gen;               /* counts the writes, deletes and formats that finished: the free space of the cards is read again (status_refresh, item 12) */
static void free_dirty(void) { atomic_fetch_add(&free_gen, 1); }
static int launch_dev = -1;               /* card gcremote was started from, if known */
static int data_dev = -1;                 /* writable data card selected at start */
static char ssh_password[64];             /* one password for every service; "" = none (config.ini) */

enum { UPD_OFF, UPD_PROMPT, UPD_AUTO };
enum { STAGE_AUTO = 0, STAGE_OFF = 9 };

typedef struct {                          /* config.ini, see config_impl.h */
	int dhcp;
	char address[16], netmask[16], gateway[16], dns[16];
	int ftp, ssh, smb, smb_guest, netbios, clock_sync;
	int save_backup;
	int dolphin_gci;
	int sd_sectors;
	int disc;
	int disc_staging;                     /* [disc] copy_staging: STAGE_AUTO, the SD card's device index (1-3) or STAGE_OFF (stage_impl.h) */
	int rom_cache;
	int save_keep;                        /* [backup] save_backups_kept: per save, 0 = all ("all" in config.ini) */
	int update_mode;                      /* [update] mode: UPD_OFF / UPD_PROMPT / UPD_AUTO */
	int remote_pad;                       /* [security] remote_pad: SITE PAD and the pad command press controller keys; off by default */
	int analog_mode, digital_mode;        /* [screen] analog, digital: VID_* for each AV port */
	int analog_margin, digital_margin;    /* [screen] analog_margin, digital_margin: percent of the picture left empty on EACH side, 0..15 */
} settings;
enum { VID_AUTO, VID_240P, VID_480I, VID_480P, VID_288P, VID_576I, VID_576P };
static const char *video_name(void);
static void video_apply(int now);
static void draw_screen(void);

static settings cfg = {
	.dhcp = 1, .address = "192.168.1.250", .netmask = "255.255.255.0", .gateway = "192.168.1.1",
	.ftp = 1, .ssh = 1, .smb = 1, .smb_guest = 1, .netbios = 1, .clock_sync = 1, .save_backup = 1, .disc = 1,
	.save_keep = 20, .rom_cache = 1, .update_mode = UPD_PROMPT,
	.analog_mode = VID_AUTO, .digital_mode = VID_480P, .analog_margin = 5, .digital_margin = 1,
};

#define SOCKET_LIMIT 15            /* lwIP has 16 sockets; one stays free for clock and name queries */
static atomic_int bg_sockets;     /* sockets of the background work (clock, names, downloads, PC backup) while they are open */
static atomic_int smb_conns;
static atomic_uint smb_last_op;           /* when an SMB client last started or finished an open, close, read or write (ms since start; 0 = never) */
static atomic_int smb_ops;                /* SMB opens, closes, reads and writes running right now */
static atomic_int smb_write_open;         /* SMB files open for writing (a card or save is held in RAM until the close) */
static int sockets_in_use(void);
static char ssh_fingerprint[64] = "(no key yet)";
static int ssh_ready;                     /* 0 not (yet) started, 1 running, -1 failed */
static char update_offer[48];             /* tag of a newer release waiting for an answer (prompt mode), "" = none */
static char update_latest[48];            /* the newest release the last check saw (the status page), "" = none yet */
static int update_checked;                /* 0 not checked yet, 1 the last check worked, -1 it failed, 2 GitHub answered but has no release */
static atomic_int update_go;              /* the TV said yes to the offer */
#ifndef GCREMOTE_HOST
static int update_tv_later;               /* B on the home page hid the update notice until the next start */
static int tv_update_ask;                 /* the first A on the settings Install row was pressed: the install waits for a second A */
static char tv_save_note[80];             /* "<save> on <folder>" while a save write is unfinished (hot-swap work fills it), "" = none */
#endif
static char launch_path[PATH_MAX_LEN + 8] = "unknown";
static char launch_text[PATH_MAX_LEN + 32] = "unknown";   /* normalized folder path for the log and SITE INFO */
static atomic_int nbns_state;                     /* the NetBIOS name service: 0 not tried yet, 1 running, -1 port 137 could not be opened (the SMB row then shows the address) */
static char net_adapter[24] = "Network adapter";   /* which adapter came up (tv_adapter_name), set once after network_up() */
static char net_gateway[16];                      /* the gateway network_up() found, "" = unknown */

static const char *months[] = {"Jan","Feb","Mar","Apr","May","Jun",
                               "Jul","Aug","Sep","Oct","Nov","Dec"};

/* ======================================================================
 * Log: everything shown on the TV is also kept for SITE LOG
 * ==================================================================== */

static mutex_t log_lock;
static char logbuf[LOG_SIZE];
static u32 log_pos, log_fill;
static int log_dirty = 1;
static u32 log_lines;                 /* every line ever said: once the ring is full the lines in it stay flat, the scrolled-back view follows this */

/* Network totals for the speeds in the title bar (PLAN-crt-video.md 5.3): bytes the services sent (tx) and received (rx). 32 bit, wrap safe because only
 * differences are used (libogc2 on PowerPC has no lock free 64 bit atomics). FTP counts in send_all() and at its two receive sites, SSH in ssh_io_send/recv, SMB by payload. */
static atomic_uint net_tx_bytes, net_rx_bytes;
static inline void net_count_tx(unsigned n) { atomic_fetch_add_explicit(&net_tx_bytes, n, memory_order_relaxed); }
static inline void net_count_rx(unsigned n) { atomic_fetch_add_explicit(&net_rx_bytes, n, memory_order_relaxed); }

static atomic_uint log_err_count, log_warn_count;     /* errors and warnings said since start (the status page and the blinking box, PLAN-crt-video.md 5.7 and 5.8) */
enum {
	WARN_HISTORY = 0, WARN_GENERAL = 1u << 0, WARN_PLAYER_READ = 1u << 1,
	WARN_PLAYER_SETUP = 1u << 2, WARN_NETWORK = 1u << 3, WARN_CLOCK = 1u << 4, WARN_TIMEZONE = 1u << 5,
	WARN_CART_SAVE = 1u << 6
};
static unsigned log_pending_warn;                  /* unseen issues only, under log_lock */
static char log_last_err[96], log_last_warn[96];      /* the text of the last error and warning, and the uptime (seconds) when it was said; under log_lock; Z on the status page clears all four */
static unsigned log_last_err_s, log_last_warn_s;
static unsigned log_last_warn_kind;                 /* the WARN_ bit of the last warning: once that is solved, the status page no longer shows it */

/* Ring entry: level, client, timestamp marker and time, then the sanitised text and newline. The Home page omits the time. */
static void say_level_alert(int level, int client, unsigned warning, const char *subject, const char *fmt, va_list ap)
{
	char line[320];
	int n = snprintf(line, sizeof(line), "%s: ", subject);          /* every line is "<subject>: <text>" (logfmt.h) */
	if (n <= 0 || n >= (int)sizeof(line) - 2) return;
	int m = vsnprintf(line + n, sizeof(line) - n, fmt, ap);
	if (m <= 0) return;
	n += m;
	if (n >= (int)sizeof(line)) n = sizeof(line) - 1;
	if (line[n - 1] != '\n') {                           /* a truncated entry must still end before the next entry's metadata */
		if (n < (int)sizeof(line) - 1) line[n++] = '\n';
		else line[n - 1] = '\n';
	}
	for (int i = 0; i < n; i++) {                       /* text from the network (an SMB user name) must not carry escape sequences or extra lines to the TV */
		u8 ch = (u8)line[i];
		if (ch == '\t') line[i] = ' ';
		else if ((ch < 0x20 && !(ch == '\n' && i == n - 1)) || ch == 0x7f) line[i] = '?';
	}
	line[n] = 0;
	if (!level) level = TV_LV_INFO;                       /* the level is chosen at the call (log_info, log_warn, log_err), never from the words of the text */
	char prefix[3 + LOG_STAMP_LEN + 1] = { (char)level, (char)client, TV_LOG_STAMP };
	fmt_log_stamp(prefix + 3, time(NULL));
	LWP_MutexLock(log_lock);
	if (level == TV_LV_ERR) atomic_fetch_add(&log_err_count, 1);
	else if (level == TV_LV_WARN) {
		atomic_fetch_add(&log_warn_count, 1);
		log_pending_warn |= warning;
	}
	if (level == TV_LV_ERR || level == TV_LV_WARN) {
		char *dst = level == TV_LV_ERR ? log_last_err : log_last_warn;
		snprintf(dst, sizeof(log_last_err), "%.*s", n > 0 && line[n - 1] == '\n' ? n - 1 : n, line);
		*(level == TV_LV_ERR ? &log_last_err_s : &log_last_warn_s) = (unsigned)(diff_msec(boot_time, gettime()) / 1000);
		if (level == TV_LV_WARN) log_last_warn_kind = warning;
	}
#ifdef GCREMOTE_HOST
	static int show_levels = -1;                          /* tests: GCREMOTE_TEST_LOG_LEVELS=1 puts the level in front of every line ("E ", "W " or two spaces) */
	if (show_levels < 0) show_levels = getenv("GCREMOTE_TEST_LOG_LEVELS") != NULL;
	if (show_levels) fputs(level == TV_LV_ERR ? "E " : level == TV_LV_WARN ? "W " : "  ", stdout);
	fputs(line, stdout);
#endif
	log_dirty = 1;
	for (unsigned i = 0; i < sizeof(prefix) - 1; i++) {
		logbuf[log_pos] = prefix[i];
		log_pos = (log_pos + 1) % LOG_SIZE;
	}
	for (int i = 0; i < n; i++) {
		logbuf[log_pos] = line[i];
		log_pos = (log_pos + 1) % LOG_SIZE;
	}
	log_fill += n + sizeof(prefix) - 1;
	if (log_fill > LOG_SIZE) log_fill = LOG_SIZE;
	log_lines++;
	LWP_MutexUnlock(log_lock);
}

static void say_level(int level, int client, const char *subject, const char *fmt, va_list ap)
{
	say_level_alert(level, client, WARN_GENERAL, subject, fmt, ap);
}

static void log_warning(unsigned warning, const char *subject, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void log_warning(unsigned warning, const char *subject, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	say_level_alert(TV_LV_WARN, TV_CL_NONE, warning, subject, fmt, ap);
	va_end(ap);
}

static void log_warning_resolved(unsigned warning)
{
	LWP_MutexLock(log_lock);
	if (log_pending_warn & warning) {
		log_pending_warn &= ~warning;
		log_dirty = 1;
	}
	if (log_last_warn_kind & warning) {                 /* solved: the Warning row says none again (the count since start stays) */
		log_last_warn[0] = 0;
		log_last_warn_s = log_last_warn_kind = 0;
		log_dirty = 1;
	}
	LWP_MutexUnlock(log_lock);
}

/* Strip control bytes and any cut-off first entry from SITE LOG and the shell log, leaving the timestamps. */
static u32 log_plain(char *copy, u32 n)
{
	u32 k = 0;
	for (u32 i = tv_log_start(copy, n); i < n; i++) if ((u8)copy[i] >= 0x20 || copy[i] == '\n') copy[k++] = copy[i];
	return k;
}

/* the three levels (logfmt.h): plain for everything that is normal or a refusal of a client, warning when something went wrong and gcremote recovered or fell back, error when
 * what the user wanted did not happen or data is at risk. The words of a line never decide: a file name or a cartridge title may hold "error". */
void log_info(const char *subject, const char *fmt, ...) { va_list ap; va_start(ap, fmt); say_level(TV_LV_INFO, TV_CL_NONE, subject, fmt, ap); va_end(ap); }
void log_warn(const char *subject, const char *fmt, ...) { va_list ap; va_start(ap, fmt); say_level(TV_LV_WARN, TV_CL_NONE, subject, fmt, ap); va_end(ap); }
void log_err(const char *subject, const char *fmt, ...) { va_list ap; va_start(ap, fmt); say_level(TV_LV_ERR, TV_CL_NONE, subject, fmt, ap); va_end(ap); }
static const char *reason_text(int r);          /* the one table of reasons, further down */

/* ======================================================================
 * Storage devices
 * ==================================================================== */

enum { DEV_FLIPPY, DEV_FAT, DEV_MEMCARD, DEV_DVD, DEV_GBA };

typedef struct {
	const char *name;      /* internal: the mount name for the SD library, never accepted in paths */
	const char *folder;    /* the folder everyone sees (devnames.h) */
	const char *label;     /* shown on screen */
	int kind;
	DISC_INTERFACE *(*iface)(void);
	atomic_int mounted;    /* changed under st_lock, read anywhere */
} device;

static DISC_INTERFACE *get_io_gcl(void) { return &__io_gcode; }
static DISC_INTERFACE *mmce_wrapped(int s, DISC_INTERFACE *o);
static DISC_INTERFACE *get_io_mmca(void) { return mmce_wrapped(0, &__io_mmcea); }
static DISC_INTERFACE *get_io_mmcb(void) { return mmce_wrapped(1, &__io_mmceb); }
static DISC_INTERFACE *get_io_mmc2(void) { return mmce_wrapped(2, &__io_mmce2); }

/* The SD adapters in the memory card slots and SP2, with failed sector reads and writes tried again.
 * Slot A shares EXI channel 0 with the Broadband Adapter: during network traffic a few transfers fail
 * (uploads to slot A broke off). Sectors can be read and written again safely; after two failures the
 * card is started again first. The library drivers find their slot from the interface they are given,
 * so they always get their own. */
static atomic_int sd_retried[3];
#ifndef GCREMOTE_HOST
typedef struct {
	uint32_t ioType, features;
	FN_MEDIUM_STARTUP startup;
	FN_MEDIUM_ISINSERTED isInserted;
	FN_MEDIUM_READSECTORS readSectors;
	FN_MEDIUM_WRITESECTORS writeSectors;
	FN_MEDIUM_ERASESECTORS eraseSectors;
	FN_MEDIUM_FLUSH flush;
	FN_MEDIUM_SHUTDOWN shutdown;
	sec_t numberOfSectors;
	uint32_t sectorsPerBlock, bytesPerSector;
} disc_rw;
_Static_assert(sizeof(disc_rw) == sizeof(DISC_INTERFACE), "DISC_INTERFACE layout");
static disc_rw sd_wrap[3];
static DISC_INTERFACE *sd_orig[3];

static int sd_slot(DISC_INTERFACE *d) { return (disc_rw *)d - sd_wrap; }
static void sd_sync(int s) { sd_wrap[s].numberOfSectors = sd_orig[s]->numberOfSectors; sd_wrap[s].sectorsPerBlock = sd_orig[s]->sectorsPerBlock; sd_wrap[s].bytesPerSector = sd_orig[s]->bytesPerSector; }
/* startup and isInserted go through exiguard.c: slot A never uses device 2 (the Broadband Adapter) and nothing waits without end */
static bool sd_w_startup(DISC_INTERFACE *d) { int s = sd_slot(d); bool r = exig_sd_startup(sd_orig[s]); sd_sync(s); return r; }
static bool sd_w_inserted(DISC_INTERFACE *d) { int s = sd_slot(d); return exig_sd_inserted(sd_orig[s]); }
static bool sd_w_flush(DISC_INTERFACE *d) { int s = sd_slot(d); return !sd_orig[s]->flush || sd_orig[s]->flush(sd_orig[s]); }
static bool sd_w_shutdown(DISC_INTERFACE *d) { int s = sd_slot(d); return sd_orig[s]->shutdown(sd_orig[s]); }
static bool sd_w_erase(DISC_INTERFACE *d, sec_t sec, sec_t n) { int s = sd_slot(d); return sd_orig[s]->eraseSectors && sd_orig[s]->eraseSectors(sd_orig[s], sec, n); }

static bool sd_retry(int s, int write, sec_t sec, sec_t n, void *buf)
{
	DISC_INTERFACE *o = sd_orig[s];
	for (int i = 0; i < 4; i++) {
		if (i == 2) { o->shutdown(o); if (!exig_sd_startup(o)) return false; sd_sync(s); }   /* never the library startup: slot A would try device 2 */
		else if (i) usleep(2000);
		if (write ? o->writeSectors(o, sec, n, buf) : o->readSectors(o, sec, n, buf)) {
			if (i) atomic_fetch_add(&sd_retried[s], 1);
			return true;
		}
	}
	return false;
}
static bool sd_w_read(DISC_INTERFACE *d, sec_t sec, sec_t n, void *buf) { return sd_retry(sd_slot(d), 0, sec, n, buf); }
static bool sd_w_write(DISC_INTERFACE *d, sec_t sec, sec_t n, const void *buf) { return sd_retry(sd_slot(d), 1, sec, n, (void *)buf); }

static DISC_INTERFACE *sd_wrapped(int s, DISC_INTERFACE *o)
{
	if (!sd_orig[s]) {
		memcpy(&sd_wrap[s], o, sizeof(sd_wrap[s]));
		sd_wrap[s].startup = sd_w_startup;
		sd_wrap[s].isInserted = sd_w_inserted;
		sd_wrap[s].readSectors = sd_w_read;
		sd_wrap[s].writeSectors = sd_w_write;
		sd_wrap[s].eraseSectors = sd_w_erase;
		sd_wrap[s].flush = sd_w_flush;
		sd_wrap[s].shutdown = sd_w_shutdown;
		sd_orig[s] = o;
	}
	return (DISC_INTERFACE *)&sd_wrap[s];
}

/* MMCE adapters: the same interface with a startup that first looks, with a limit, whether the device settles (the library waits for ever) */
static disc_rw mm_wrap[3];
static DISC_INTERFACE *mm_orig[3];
static bool mm_w_startup(DISC_INTERFACE *d)
{
	int s = (disc_rw *)d - mm_wrap;
	bool r = exig_mmce_startup(mm_orig[s]);
	memcpy(&mm_wrap[s].features, &mm_orig[s]->features, sizeof(mm_wrap[s].features));   /* write access is decided by the startup */
	return r;
}
static DISC_INTERFACE *mmce_wrapped(int s, DISC_INTERFACE *o)
{
	if (!mm_orig[s]) {
		memcpy(&mm_wrap[s], o, sizeof(mm_wrap[s]));
		mm_wrap[s].startup = mm_w_startup;
		mm_orig[s] = o;
	}
	return (DISC_INTERFACE *)&mm_wrap[s];
}
#else
static DISC_INTERFACE *sd_wrapped(int s, DISC_INTERFACE *o) { (void)s; return o; }
static DISC_INTERFACE *mmce_wrapped(int s, DISC_INTERFACE *o) { (void)s; return o; }
#endif
static DISC_INTERFACE *get_io_sda(void) { return sd_wrapped(0, get_io_gcsda()); }
static DISC_INTERFACE *get_io_sdb(void) { return sd_wrapped(1, get_io_gcsdb()); }
static DISC_INTERFACE *get_io_sd2(void) { return sd_wrapped(2, get_io_gcsd2()); }

/* Indexes 0-5 are used by number in places (probe_block, the FlippyDrive is 0, the GC Loader is 6, and main());
 * new devices go at the end. The order the devices are SHOWN in is a separate table: dev_order[] below,
 * built from DEVN_ORDER in devnames.h. Use it for every list shown to a person. */
static device devices[] = {
	{ "flippy", DEVN_FLIPPY,   DEVL_FLIPPY,   DEV_FLIPPY, NULL,         0 },
	{ "sda",    DEVN_SDCARD_A, DEVL_SDCARD_A, DEV_FAT,    get_io_sda,   0 },
	{ "sdb",    DEVN_SDCARD_B, DEVL_SDCARD_B, DEV_FAT,    get_io_sdb,   0 },
	{ "sd2",    DEVN_SDCARD_SP2, DEVL_SDCARD_SP2, DEV_FAT, get_io_sd2,  0 },
	{ "mca",    DEVN_MEMCARD_A, DEVL_MEMCARD_A, DEV_MEMCARD, NULL,      0 },
	{ "mcb",    DEVN_MEMCARD_B, DEVL_MEMCARD_B, DEV_MEMCARD, NULL,      0 },
	{ "gcl",    DEVN_GCLOADER, DEVL_GCLOADER, DEV_FAT,    get_io_gcl,   0 },
	{ "mmca",   DEVN_MMCE_A,   DEVL_MMCE_A,   DEV_FAT,    get_io_mmca,  0 },
	{ "mmcb",   DEVN_MMCE_B,   DEVL_MMCE_B,   DEV_FAT,    get_io_mmcb,  0 },
	{ "mmc2",   DEVN_MMCE_SP2, DEVL_MMCE_SP2, DEV_FAT,    get_io_mmc2,  0 },
	{ "dvd",    DEVN_DISC,     DEVL_DISC,     DEV_DVD,    NULL,         0 },
	{ "gba",    DEVN_GBPLAYER, DEVL_GBPLAYER, DEV_GBA,    NULL,         0 },
};
#define NDEV ((int)(sizeof(devices) / sizeof(devices[0])))
#define GBA_DEV (NDEV - 1)
#define DVD_DEV (NDEV - 2)

/* Display order: device indexes in the order of DEVN_ORDER (devnames.h). The GBA device is found by its kind,
 * because its folder changes (gbplayer, gbalink-2..4). Built once at the start of main(). */
static int dev_order[NDEV];
static void dev_order_build(void)
{
	static const char *const names[] = { DEVN_ORDER };
	_Static_assert(sizeof(names) / sizeof(names[0]) == sizeof(devices) / sizeof(devices[0]), "DEVN_ORDER must name every device once");
	for (int k = 0; k < NDEV; k++) {
		dev_order[k] = -1;
		for (int i = 0; i < NDEV; i++)
			if (devices[i].kind == DEV_GBA ? !strcmp(names[k], DEVN_GBPLAYER) : !strcmp(names[k], devices[i].folder)) dev_order[k] = i;
		if (dev_order[k] < 0) dev_order[k] = k;                    /* cannot happen with a consistent devnames.h */
	}
}

/* gcremote's own folder on a card (settings, SSH key, backups). The dot hides it from
 * listings; SD cards also get the hidden attribute for Windows. */
static const char *const conf_dir = ".gcremote";

/* Why device i must not be probed now, or NULL. The GC Loader shares the DVD interface with
 * the FlippyDrive; each slot holds one of SD Gecko, MMCE or memory card, probed in that order. */
static const char *probe_block(int i)
{
	static const int sd[3] = { 1, 2, 3 }, mmce[3] = { 7, 8, 9 }, mc[3] = { 4, 5, -1 };
	if (i == 6) return devices[0].mounted ? "the FlippyDrive uses the DVD interface" : NULL;
	for (int s = 0; s < 3; s++) {
		int has_sd = devices[sd[s]].mounted, has_mmce = devices[mmce[s]].mounted, has_mc = mc[s] >= 0 && devices[mc[s]].mounted;
		if (i == sd[s]) return has_mmce ? "slot holds an MMCE" : has_mc ? "slot holds a memory card" : NULL;
		/* an MMCE is a memory card too: its SD card and its current virtual card both show */
		if (i == mmce[s]) return has_sd ? "slot holds an SD card" : NULL;
		if (i == mc[s]) return has_sd ? "slot holds an SD card" : NULL;
	}
	return NULL;
}

/* memory cards (memcard_impl.h, included after the listing code) */
#define DIFF_SEC_1970_2000_MC 946684800u
static int mc_try_mount(int dev);
static int mc_chan(int dev);
static atomic_int mc_detached[2];           /* set when a memory card was taken out (memcard_impl.h) */
static int dvd_hw_present(void);
static void dvd_check_media(void);
static void dvd_request_probe(void);
static int xfers_active(void);
static atomic_int dev_handles[NDEV];
static void mc_unmount(int dev);

/* A device that did not answer while gcremote started (its probe still hangs on a helper thread): nothing touches it
 * again until the next start, not even the rescan. Index 0 = the FlippyDrive, also blocks the GC Loader and the disc. */
static const char *status_text = "Starting";
static int dev_dead[NDEV];
/* Start checks (probe_devices_guarded, console only): a bus where a check was given up and may still hold it is "hung" (nothing is sent over the
 * DVD interface or the EXI channel then, and every device on it is dead), late_on_bus counts such checks that still run by bus,
 * probe_incomplete says what the first look found may be less than what is there (no settings are made then, see conf_init). */
static int bus_hung[5];                    /* by probe_bus: 0 slot A, 1 slot B, 2 serial port 2, 3 the DVD interface */
static atomic_int late_on_bus[5];
static int probe_incomplete;

/* One lock for all card access. The x_ functions expect it to be held;
 * the v_ functions take it. It is recursive so a slip cannot deadlock.
 * A copy takes and releases it once per block, so a plain try from another thread almost never finds it free (cards
 * put in during a long copy were only found when it ended, 9 Dec 2026). A thread that must not block for ever on it
 * waits with st_lock_wait: it is counted in st_waiting, and the holder's outermost release then pauses a moment so the
 * waiting thread gets it between two blocks. */
static mutex_t st_lock;
static int st_depth;                       /* the holder's nesting; only the thread that holds st_lock changes it */
static atomic_int st_waiting;              /* threads in st_lock_wait */
#define ST_YIELD_US 2000
static void st_take(void)
{
	if (LWP_MutexTryLock(st_lock) != 0) {      /* held by another thread: wait counted, so its holder lets go between two blocks */
		atomic_fetch_add(&st_waiting, 1);
		LWP_MutexLock(st_lock);
		atomic_fetch_sub(&st_waiting, 1);
	}
	st_depth++;
}
static int st_try(void) { if (LWP_MutexTryLock(st_lock) != 0) return -1; st_depth++; return 0; }
static void st_give(void)
{
	int last = !--st_depth;
	LWP_MutexUnlock(st_lock);
	if (last && atomic_load(&st_waiting)) usleep(ST_YIELD_US);
}
/* 0 with st_lock held, -1 when it was not free within ms */
static int st_lock_wait(u32 ms)
{
	if (!st_try()) return 0;
	atomic_fetch_add(&st_waiting, 1);
	u64 t0 = gettime();
	int r;
	while ((r = st_try()) && diff_msec(t0, gettime()) < ms) usleep(1000);
	atomic_fetch_sub(&st_waiting, 1);
	return r;
}
#define ST_LOCK()    st_take()
#define ST_TRYLOCK() st_try()
#define ST_UNLOCK()  st_give()

/* Scratch structures for short FlippyDrive operations, only used under st_lock. */
static flippydirinfo  g_dir   ATTRIBUTE_ALIGN(32);
static flippyfilestat g_ent   ATTRIBUTE_ALIGN(32);
static flippyfileinfo g_probe ATTRIBUTE_ALIGN(32);
static u64 last_rescan;
static u8 fat_sick[NDEV];                  /* an SD card gave an I/O error: started again at the next look */
static int fat_read_sectors[NDEV];          /* cache size last used for each mounted card */
static u8 fat_unformatted[NDEV];           /* the card answers, but no FAT or exFAT volume can be mounted on it (shown on the status page only) */
static const char *fat_found_fs[NDEV];     /* such a card: what is on it ("NTFS"), "" nothing at all, NULL not known */
static u8 fat_only8[NDEV];                 /* sd_sectors auto: this card failed with more, so 8 until it is taken out */

static void fat_unmount_all(int dev)
{
	char name[16];
	fat_unformatted[dev] = 0;
	fatUnmount(devices[dev].name);
	for (int p = 2; p <= 4; p++) {          /* further partitions the prober may have mounted */
		snprintf(name, sizeof(name), "%s%d", devices[dev].name, p);
		fatUnmount(name);
	}
}

static int root_opens(int dev)
{
	char root[16];
	/* FatFs cannot stat a volume root, so check that the root folder opens */
	snprintf(root, sizeof(root), "%s:/", devices[dev].name);
	DIR *d = opendir(root);
	if (d) { closedir(d); return 1; }
	return 0;
}

#ifndef GCREMOTE_HOST
static u32 le32at(const u8 *p) { return p[0] | p[1] << 8 | p[2] << 16 | (u32)p[3] << 24; }

/* Fallback when the library's own detection gives up (it rejects partition tables
 * with leftover bytes in unused entries, which Windows and Swiss accept):
 * read the table ourselves and mount the first FAT or exFAT volume. */
static int fat_mount_manual_buf(int dev, DISC_INTERFACE *io, int sectors, u8 *sec)
{
	sec_t cand[5];
	int n = 0;

	DCInvalidateRange(sec, 512);
	if (!io->readSectors(io, 0, 1, sec)) { log_info(devices[dev].folder, "manual: read sector 0 failed"); return 0; }
	if (sec[510] != 0x55 || sec[511] != 0xAA) { fat_found_fs[dev] = ""; log_info(devices[dev].folder, "manual: no boot signature"); return 0; }
	if (sec[0] == 0xEB || sec[0] == 0xE9) cand[n++] = 0;           /* no partition table, volume starts at 0 */
	for (int p = 0; p < 4; p++) {
		const u8 *e = sec + 446 + 16 * p;
		u8 type = e[4];
		u32 start = le32at(e + 8), size = le32at(e + 12);
		if ((type == 0x01 || type == 0x04 || type == 0x06 || type == 0x07 || type == 0x0B ||
		     type == 0x0C || type == 0x0E) && start && size && start < io->numberOfSectors)
			cand[n++] = start;
	}
	for (int c = 0; c < n; c++) {
		DCInvalidateRange(sec, 512);
		if (!io->readSectors(io, cand[c], 1, sec) || sec[510] != 0x55 || sec[511] != 0xAA) {
			log_info(devices[dev].folder, "manual: sector %u unreadable or unsigned", (u32)cand[c]);
			continue;
		}
		const char *fstype = !memcmp(sec + 3, "EXFAT   ", 8) ? "exfat" : "vfat";
		const char *other = !memcmp(sec + 3, "NTFS    ", 8) ? "NTFS" : !memcmp(sec + 3, "HFS", 3) ? "HFS" : NULL;
		if (other) {                                                  /* no driver to try: say what it is */
			fat_found_fs[dev] = other;
			log_warning(WARN_HISTORY, devices[dev].folder, "has an %s volume, use FAT32 or exFAT (format makes FAT32)", other);
			continue;
		}
		DvmDisc *disc = dvmDiscCreate(io);
		if (!disc) { log_info(devices[dev].folder, "manual: could not open the SD card"); return 0; }
		DvmDisc *cached = dvmDiscCacheCreate(disc, SD_CACHE_PAGES, sectors);
		if (!cached) { log_info(devices[dev].folder, "manual: could not make the sector cache"); disc->vt->destroy(disc); return 0; }
		if (dvmMountVolume(devices[dev].name, cached, cand[c], fstype)) {
			if (root_opens(dev)) {
				log_info(devices[dev].folder, "mounted %s volume at sector %u", fstype, (u32)cand[c]);
				return 1;
			}
			log_info(devices[dev].folder, "manual: mounted but root does not open (errno %d)", errno);
			fat_unmount_all(dev);
		} else {
			log_info(devices[dev].folder, "manual: mounting the %s volume at sector %u failed", fstype, (u32)cand[c]);
			cached->vt->destroy(cached);
		}
	}
	return 0;
}

/* its own sector buffer each time: a start check that was given up may still run while the rescan mounts another card */
static int fat_mount_manual(int dev, DISC_INTERFACE *io, int sectors)
{
	u8 *sec = memalign(32, 512);
	if (!sec) return 0;
	int r = fat_mount_manual_buf(dev, io, sectors, sec);
	free(sec);
	return r;
}
#endif

/* Mount an SD card slot if a usable card is in it. Caller holds st_lock. */
static int fat_mount_at(int dev, int sectors)
{
	fat_unformatted[dev] = 0;
	fat_found_fs[dev] = NULL;
	DISC_INTERFACE *io = devices[dev].iface();
	if (!io) return 0;
	if (dvmProbeMountDiscIface(devices[dev].name, io, SD_CACHE_PAGES, sectors)) {
		if (root_opens(dev)) { fat_read_sectors[dev] = sectors; return 1; }
		fat_unmount_all(dev);               /* only an odd partition got mounted: not usable */
	}
#ifndef GCREMOTE_HOST
	if (io->startup(io) && io->isInserted(io)) {
		int r = fat_mount_manual(dev, io, sectors);
		fat_unformatted[dev] = !r;
		if (r) fat_read_sectors[dev] = sectors;
		return r;
	}
#endif
	return 0;
}

static int fat_try_mount(int dev)
{
	if (fat_mount_at(dev, fat_only8[dev] ? 8 : sd_page_sectors)) return 1;
	if (sd_page_sectors > 8 && !fat_only8[dev] && fat_unformatted[dev] && fat_mount_at(dev, 8)) {
		fat_only8[dev] = 1;
		log_warning(WARN_HISTORY, devices[dev].folder, "does not work with %d sectors, using 8", sd_page_sectors);
		return 1;
	}
	return 0;
}

#ifdef GCREMOTE_HOST                          /* the console uses probe_devices_guarded() (before main) */
static void probe_devices(void)
{
	/* this libdvm starts with no filesystem drivers at all: register both */
	dvmRegisterFsDriver(&g_vfatFsDriver);
	dvmRegisterFsDriver(&g_exfatFsDriver);

#ifndef GCREMOTE_HOST
	di_take_back();
#endif
	int r = flippy_init();
	devices[0].mounted = (r == FLIPPY_RESULT_OK);


	for (int i = 1; i < NDEV; i++) if (devices[i].kind == DEV_FAT) devices[i].mounted = !probe_block(i) && fat_try_mount(i);
	for (int i = 1; i < NDEV; i++) if (devices[i].kind == DEV_MEMCARD) devices[i].mounted = mc_try_mount(i);
	last_rescan = gettime();
}
#endif

/* Notice SD cards that were inserted or pulled out since the last look. Caller holds st_lock. */
#define CARD_CHECK_MS 3000
#ifndef GCREMOTE_HOST
static u64 card_checked[NDEV];
#endif
static u32 now_ms(void);
static atomic_uint gb_reader_until;          /* now_ms() before which the Game Boy reader may hold interrupts off (gba_impl.h) */

/* An SD Gecko or SD2SP2 says a card is in as long as the adapter is: every few seconds one sector is read
 * past the cache. Two failures in a row mean the card is gone (one can be a hiccup on a shared bus). */
static int fat_card_answers(int dev, DISC_INTERFACE *io)
{
#ifdef GCREMOTE_HOST
	return 1;
#else
	const char *f = devices[dev].folder;
	if (!io || (strcmp(f, DEVN_SDCARD_A) && strcmp(f, DEVN_SDCARD_B) && strcmp(f, DEVN_SDCARD_SP2))) return 1;
	if ((s32)(atomic_load(&gb_reader_until) - now_ms()) > 0) return 1;   /* its interrupt pauses fail card reads: not a removed card */
	u64 now = gettime();
	if (card_checked[dev] && diff_msec(card_checked[dev], now) < CARD_CHECK_MS) return 1;
	card_checked[dev] = now;
	static u8 sec[512] ATTRIBUTE_ALIGN(32);
	for (int tries = 0; tries < 2; tries++) {
		DCInvalidateRange(sec, 512);
		if (io->readSectors(io, 0, 1, sec)) return 1;
		usleep(50000);
	}
	card_checked[dev] = 0;
	return 0;
#endif
}

#ifndef GCREMOTE_HOST
static void serial1_check(void);
#endif
/* removed_only: the quick half for the main thread (x_check_removed), which runs while the background thread is busy for minutes
 * (a PC backup, the disc checks, an update): cards that were taken out or swapped are let go, so nothing is written through the old
 * card's state onto a new one. Finding and mounting cards, the disc and starting a sick card again stay with the full look. */
static void x_rescan_mode(int force, int removed_only)
{
	u64 now = gettime();
	if (!removed_only) {
		if (!force && diff_msec(last_rescan, now) < RESCAN_MS) return;
		last_rescan = now;
	}
	/* a check of the start that still runs holds only its own bus: every device on that bus is dev_dead (probe_mark_bus_dead) and skipped below */
#ifndef GCREMOTE_HOST
	serial1_check();
#endif
	static int retried_shown[3];
	static u64 retried_at;
	for (int s = 0; s < 3 && !removed_only; s++) {
		int n = atomic_load(&sd_retried[s]);
		if (n != retried_shown[s] && (!retried_at || diff_msec(retried_at, now) >= 30000)) {
			log_info(s == 0 ? DEVN_SDCARD_A : s == 1 ? DEVN_SDCARD_B : DEVN_SDCARD_SP2, n == 1 ? "%d read or write worked on a second try" : "%d reads or writes worked on a second try", n);
			retried_shown[s] = n;
			retried_at = now;
		}
	}
	/* Slot A shares EXI channel 0 with the Broadband Adapter: while a transfer runs, a card there is only let go when it
	 * looked gone twice in a row (a failed answer on the busy channel is not a removal). It is still looked for, so a
	 * card put in during a long copy shows up (9 Dec 2026: a memory card in slot A only appeared when a 35 minute copy ended). */
	int network_busy = xfers_active() > 0;
	static u8 gone_once[NDEV];                 /* under st_lock */
	for (int i = 1; i < NDEV; i++) {
		if (dev_handles[i]) continue;           /* a copy's own devices: a pulled one fails that copy */
		int shared = network_busy && (i == 1 || i == 4 || !strcmp(devices[i].folder, DEVN_MMCE_A));
		if (devices[i].kind == DEV_GBA || probe_block(i) || dev_dead[i]) continue;
		if (devices[i].kind == DEV_DVD) {
			if (removed_only) continue;
#ifdef GCREMOTE_HOST
			devices[i].mounted = cfg.disc && !devices[6].mounted && dvd_hw_present();
#endif
			if (devices[i].mounted) dvd_check_media();
			continue;
		}
		if (devices[i].kind == DEV_MEMCARD) {
			int present = CARD_Probe(i == 4 ? 0 : 1) > 0;
			int swapped = devices[i].mounted && atomic_exchange(&mc_detached[mc_chan(i)], 0);     /* taken out and put back before this look */
			if (devices[i].mounted && !present && !swapped && shared && !gone_once[i]) { gone_once[i] = 1; continue; }
			gone_once[i] = 0;
			if (devices[i].mounted && (!present || swapped)) { mc_unmount(i); devices[i].mounted = 0; log_info(devices[i].folder, "removed"); }
			if (!removed_only && !devices[i].mounted && present && mc_try_mount(i)) { devices[i].mounted = 1; log_info(devices[i].folder, "found"); }
			continue;
		}
		DISC_INTERFACE *io = devices[i].iface();
		if (devices[i].mounted) {
			int gone = io && !io->isInserted(io) ? 1 : !force && !fat_card_answers(i, io) ? 2 : 0;
			if (gone && shared && !gone_once[i]) { gone_once[i] = 1; continue; }
			gone_once[i] = 0;
			if (gone == 1) {
				fat_unmount_all(i);
				devices[i].mounted = 0;
				fat_only8[i] = 0;
				log_info(devices[i].folder, "removed");
			} else if (gone == 2) {                 /* pulled out of an adapter that stays in: the adapter cannot tell */
				fat_unmount_all(i);
#ifndef GCREMOTE_HOST
				io->shutdown(io);
#endif
				devices[i].mounted = 0;
				fat_only8[i] = 0;
				log_info(devices[i].folder, "removed");
			} else if (removed_only) continue;
			else if (fat_sick[i] || (force && !root_opens(i))) {   /* stuck after an error: start the card again */
				fat_unmount_all(i);
#ifndef GCREMOTE_HOST
				if (io) io->shutdown(io);
#endif
				if (fat_sick[i] && !cfg.sd_sectors && fat_read_sectors[i] > 8) {
					int sectors = fat_read_sectors[i];
					fat_only8[i] = 1;
					devices[i].mounted = fat_mount_at(i, 8);
					if (devices[i].mounted) log_warning(WARN_HISTORY, devices[i].folder, "does not work with %d sectors, using 8", sectors);
				} else devices[i].mounted = fat_try_mount(i);
				if (devices[i].mounted) log_warning(WARN_HISTORY, devices[i].folder, "error, started again, it works");
				else log_err(devices[i].folder, "error, started again, still not readable");
			}
			fat_sick[i] = 0;
		} else if (!removed_only) {
			u8 was = fat_unformatted[i];
			if (!force && was && io && io->isInserted(io)) continue;
			if (fat_try_mount(i)) {
				devices[i].mounted = 1;
				log_info(devices[i].folder, "found");
			} else if (!was && fat_unformatted[i]) log_info(devices[i].folder, "found, not formatted");
		}
	}
}
static void x_rescan(int force) { x_rescan_mode(force, 0); }
static void x_check_removed(void) { x_rescan_mode(0, 1); }

/* Split a normalized FTP path ("/sdcard-a/Games/x") into device + device path ("/Games/x").
 * Returns device index, -1 for the root "/", -2 for an unknown/unmounted device. */
static int split_path(const char *path, char *rest)
{
	if (!strcmp(path, "/")) { strcpy(rest, "/"); return -1; }
	const char *p = path + 1;
	const char *slash = strchr(p, '/');
	int len = slash ? slash - p : (int)strlen(p);
	for (int i = 0; i < NDEV; i++) {
		if ((int)strlen(devices[i].folder) == len && !strncasecmp(p, devices[i].folder, len)) {
			if (!devices[i].mounted) return -2;
			strcpy(rest, slash ? slash : "/");
			return i;
		}
	}
	return -2;
}

/* Path for the SD library: "sda:/Games/x" */
static void fat_path(int dev, const char *rest, char *out, int outlen)
{
	snprintf(out, outlen, "%s:%s", devices[dev].name, rest);
}

/* ---------- internal operations: caller holds st_lock ---------- */

struct vmc_save;
typedef struct {
	int dev;
	int fd;                  /* SD library only */
	flippyfileinfo *fi;      /* FlippyDrive only: the session's own handle structure */
	u64 size;
	u8 *mem;                 /* memory card only: the whole .gci */
	u32 mcap;                /* the most it may hold */
	u32 mlen;                /* allocated so far (uploads grow) */
	int mwrite;
	char mext[8];            /* memory card upload: the file's extension (.gci .gcs .sav) */
	struct vmc_save *virtual_save;
	char *virtual_upload;
	int dolphin_upload;
	char *dolphin_replace;
	int virtual_failed;
	u32 cart_generation;
	int stage_cart_save;
	int staged;              /* a write to the FlippyDrive that goes to a temp file on an SD card while the disc is read (stage_plain_begin) */
} vfile;

static int buffered_card_upload(const vfile *vf)
{
	return vf->virtual_upload || vf->dolphin_upload;
}

/* an upload that is only kept when all of it arrived: a save into a memory card image or a Dolphin folder, a memory card save,
 * a cartridge save. Every failure path marks these virtual_failed, so the close does not write part of the data. */
static int whole_save_upload(const vfile *vf)
{
	if (!vf->mwrite) return 0;
	if (buffered_card_upload(vf)) return 1;
	return vf->dev >= 0 && vf->dev < NDEV && (devices[vf->dev].kind == DEV_MEMCARD || devices[vf->dev].kind == DEV_GBA);
}

static void ram_release(void);           /* gba_impl.h: drops ROM copies kept in RAM */

/* memalign that first gives up RAM caches when memory is short: a save always wins over a cache */
static void *big_alloc(u32 n)
{
	void *p = memalign(32, n);
	if (!p) { ram_release(); p = memalign(32, n); }
	return p;
}

/* makes room for [0, need) in an upload buffer, doubling, at most vf->mcap */
static int mem_grow(vfile *vf, u64 need)
{
	if (need <= vf->mlen) return 0;
	if (need > vf->mcap) return -1;
	u32 n = vf->mlen ? vf->mlen : 65536;
	while (n < need) n = n > vf->mcap / 2 ? vf->mcap : n * 2;
	u8 *p = big_alloc(n);
	if (!p) return -1;
	u32 keep = vf->mem && vf->size < n ? (u32)vf->size : 0;
	if (keep) memcpy(p, vf->mem, keep);
	memset(p + keep, 0, n - keep);                       /* never what the memory held before */
	free(vf->mem);
	vf->mem = p;
	vf->mlen = n;
	return 0;
}

static s64 mc_filesize(int dev, const char *name);
static s64 gba_filesize(const char *name);
static int gba_open(const char *name, vfile *vf, int write, u32 offset);
static int gba_read(vfile *vf, void *buf, u32 len, u32 off);
static int gba_close(vfile *vf);
static int gba_delete(const char *name);
static int mc_open_read(int dev, const char *name, vfile *vf);
static int mc_open_write(int dev, const char *name, vfile *vf);
static int mc_close_write(int dev, vfile *vf);
static int mc_check_dolphin_upload(const vfile *vf);
static int mc_delete(int dev, const char *name);
static int vmc_prepare(vfile *vf, const char *name);
static s64 vmc_filesize(int dev, const char *raw, const char *name);
static int vmc_read(vfile *vf, void *buf, u32 len, u32 off);
static int vmc_open_write(int dev, const char *raw, const char *name, vfile *vf, u32 offset);
static int vmc_update(int dev, const char *raw, vfile *upload, const char *remove);
#define MC_RESULT_NO_BACKUP 90         /* refused: the backup copy could not be made */
#define COPY_RESULT_GONE 82            /* a copy broken off: the client that asked for it went away */
#define STAGE_RESULT_OFF 83            /* refused: a disc to FlippyDrive copy with [disc] copy_staging off */
#define STAGE_RESULT_ROOM 84           /* refused: no SD card (or not the chosen one) with room for the disc (stage_why says which) */
#define STAGE_RESULT_BUSY 85           /* refused: another disc to FlippyDrive copy runs */
typedef struct stage_slot stage_slot;                  /* stage_impl.h: the target of a disc to FlippyDrive copy stands for its temp file */
static stage_slot *stage_find(int dev, const char *rest);
static int stage_open(stage_slot *sl, vfile *vf, flippyfileinfo *fi, int write, u32 offset);
static s64 stage_filesize(stage_slot *sl);
static int stage_delete(stage_slot *sl, const char *rest);
static stage_slot *stage_plain_begin(const char *rest);
static void stage_drop(stage_slot *sl);
static int stage_plain_ok;                             /* under st_lock: the open being made may go to a temp file (v_open_staging) */
#define BIG_RESULT_4GIB 86             /* refused: the file is over 4 GiB, the offsets of the device calls are 32 bit */
#define BIG_LIMIT 0xFFFFFFFFULL
#define UPLOAD_IDLE_S 120               /* an FTP upload that sends nothing for this long is dropped */

/* TCP keepalive for the connections that come in on this listening socket (they inherit it): a client that vanished (cable pulled, device
 * off) is dropped after a while and its session, open files and disc lock are given back. Not set on the accepted socket: libogc2's
 * setsockopt dereferences a connection that may be gone by then (see the SMB accept in smb_impl.h). */
static void listener_keepalive(s32 lsock)
{
	u32 on = 1;
	if (lsock >= 0) net_setsockopt(lsock, SOL_SOCKET, SO_KEEPALIVE, &on, sizeof(on));
}

/* save writes in progress (memory cards, GBA and Game Boy cartridges): a stop, restart or update waits for them to end */
#define SAVE_RESULT_STOPPING 99          /* refused: gcremote is stopping or restarting */
static int save_write_begin(int kind);
static void save_write_end(int kind);

/* the disc drive (dvd_impl.h, included after the listing code) */
#define DVD_GC_SIZE   1459978240ULL          /* a full GameCube disc image */
static u64 dvd_size = DVD_GC_SIZE;
static atomic_int flippy_open_files;
static int flippy_writers;
static atomic_int flippy_index_warming;
static int flippy_index_stat(const char *path, s64 *size, int *isdir);
static void flippy_index_invalidate(const char *path);
static int flippy_mkdir_cached(const char *path);
static int flippy_unlink_cached(const char *path);
static int dvd_is_image(const char *name);
static int dvd_read(void *buf, u32 len, u64 off);
static void dvd_verify(void);

static int flippy_isdir_live(const char *rest)
{
	if (flippy_opendir(&g_dir, rest) != FLIPPY_RESULT_OK) return 0;
	flippy_closedir(&g_dir);
	return 1;
}

#define VMC_SUFFIX ".contents"
static u32 mc_image_blocks(s64 size);

static int x_storage_isdir(int dev, const char *rest)
{
	if (!strcmp(rest, "/")) return 1;
	if (devices[dev].kind == DEV_FLIPPY) {
		int isdir = 0;
		s64 size;
		int cached = flippy_index_stat(rest, &size, &isdir);
		return cached >= 0 ? isdir : flippy_isdir_live(rest);
	}
	if (devices[dev].kind == DEV_MEMCARD || devices[dev].kind == DEV_DVD || devices[dev].kind == DEV_GBA) return 0;   /* no folders inside */
	char fp[PATH_MAX_LEN + 8];
	fat_path(dev, rest, fp, sizeof(fp));
	struct stat st;
	return stat(fp, &st) == 0 && S_ISDIR(st.st_mode);
}

static s64 x_storage_filesize(int dev, const char *rest)
{
	if (devices[dev].kind == DEV_FLIPPY) {
		int isdir = 0;
		s64 size = -1;
		int cached = flippy_index_stat(rest, &size, &isdir);
		if (cached >= 0) return cached && !isdir ? size : -1;
		if (flippy_open(&g_probe, rest, FLIPPY_FLAG_DEFAULT) != FLIPPY_RESULT_OK) return -1;
		size = g_probe.file.size;
		flippy_close(&g_probe);
		return size;
	}
	char fp[PATH_MAX_LEN + 8];
	fat_path(dev, rest, fp, sizeof(fp));
	struct stat st;
	return stat(fp, &st) == 0 && S_ISREG(st.st_mode) ? (s64)st.st_size : -1;
}

/* Find a synthetic folder component without opening the image. Real names take precedence. */
static const char *vmc_resolve(int dev, const char *rest, char *raw)
{
	if (devices[dev].kind != DEV_FLIPPY && devices[dev].kind != DEV_FAT) return NULL;
	static const char ending[] = ".raw" VMC_SUFFIX;
	for (const char *name = rest + 1; *name;) {
		const char *end = strchr(name, '/');
		if (!end) end = name + strlen(name);
		if (end - name > (int)sizeof(ending) - 1 &&
		    !strncasecmp(end - (sizeof(ending) - 1), ending, sizeof(ending) - 1)) {
			size_t len = end - rest;
			memcpy(raw, rest, len);
			size_t base = len - (sizeof(VMC_SUFFIX) - 1);
			raw[base] = 0;
			if (mc_image_blocks(x_storage_filesize(dev, raw))) {
				raw[base] = rest[base];
				raw[len] = 0;
				if (!x_storage_isdir(dev, raw) && x_storage_filesize(dev, raw) < 0) {
					raw[base] = 0;
					return *end ? end + 1 : end;
				}
			}
		}
		name = *end ? end + 1 : end;
	}
	return NULL;
}

static const char *const dolphin_regions[] = { "USA", "EUR", "JAP", "DEV" };

/* A region is an entry point to the same card, not a separate memory card. */
static const char *dolphin_leaf(int dev, const char *rest, const char *image_leaf)
{
	const char *leaf = devices[dev].kind == DEV_MEMCARD ? rest + 1 : image_leaf;
	if (!cfg.dolphin_gci || !leaf) return NULL;
	for (unsigned i = 0; i < sizeof(dolphin_regions) / sizeof(*dolphin_regions); i++)
		if (!strncasecmp(leaf, dolphin_regions[i], 3) && (!leaf[3] || leaf[3] == '/'))
			return leaf + (leaf[3] ? 4 : 3);
	return NULL;
}

static int dolphin_gci_leaf(const char *leaf)
{
	size_t len = strlen(leaf);
	return len > 4 && !strchr(leaf, '/') && !strcasecmp(leaf + len - 4, ".gci");
}

static int v_is_virtual(const char *path)
{
	char rest[PATH_MAX_LEN], raw[PATH_MAX_LEN];
	ST_LOCK();
	int dev = split_path(path, rest);
	int virtual = dev >= 0 && (devices[dev].kind == DEV_MEMCARD
		? dolphin_leaf(dev, rest, NULL) != NULL : vmc_resolve(dev, rest, raw) != NULL);
	ST_UNLOCK();
	return virtual;
}

static int x_isdir(const char *path)
{
	char rest[PATH_MAX_LEN], raw[PATH_MAX_LEN];
	int dev = split_path(path, rest);
	if (dev < 0) return dev == -1;
	const char *leaf = vmc_resolve(dev, rest, raw);
	if (leaf && !*leaf) return 1;
	const char *region = dolphin_leaf(dev, rest, leaf);
	return region ? !*region : (!leaf && x_storage_isdir(dev, rest));
}

/* Size of a regular file, or -1 if there is none at that path. */
static s64 x_filesize(const char *path)
{
	char rest[PATH_MAX_LEN], raw[PATH_MAX_LEN];
	int dev = split_path(path, rest);
	if (dev < 0 || !strcmp(rest, "/")) return -1;
	if (devices[dev].kind == DEV_MEMCARD) {
		const char *gci = dolphin_leaf(dev, rest, NULL);
		return gci ? (dolphin_gci_leaf(gci) ? mc_filesize(dev, gci) : -1)
		           : (strchr(rest + 1, '/') ? -1 : mc_filesize(dev, rest + 1));
	}
	if (devices[dev].kind == DEV_DVD) return !strchr(rest + 1, '/') && dvd_is_image(rest + 1) ? (s64)dvd_size : -1;
	if (devices[dev].kind == DEV_GBA) return strchr(rest + 1, '/') ? -1 : gba_filesize(rest + 1);
	stage_slot *sl = stage_find(dev, rest);
	if (sl) return stage_filesize(sl);
	const char *leaf = vmc_resolve(dev, rest, raw);
	if (!leaf) return x_storage_filesize(dev, rest);
	const char *gci = dolphin_leaf(dev, rest, leaf);
	if (gci) return dolphin_gci_leaf(gci) ? vmc_filesize(dev, raw, gci) : -1;
	return *leaf && !strchr(leaf, '/') ? vmc_filesize(dev, raw, leaf) : -1;
}

static int x_exists(const char *path)
{
	return x_isdir(path) || x_filesize(path) >= 0;
}

/* Error codes reported to the client: flippy result codes, or 100+errno for the SD library. */
static int x_open_file(int dev, const char *rest, vfile *vf, flippyfileinfo *fi, int write, u32 offset)
{
	char fp[PATH_MAX_LEN + 8];
	stage_slot *sl = stage_find(dev, rest);
	if (sl) return stage_open(sl, vf, fi, write, offset);
	/* A folder is never read, replaced or truncated through a file command.
	 * (Without this, an upload named like an empty folder would delete it.) */
	if (!(write && devices[dev].kind == DEV_FLIPPY) && x_storage_isdir(dev, rest)) return FLIPPY_RESULT_DENIED;
	vf->dev = dev;
	vf->fd = -1;
	vf->fi = fi;
	vf->mem = NULL;
	vf->mwrite = write;
	vf->virtual_save = NULL;
	vf->virtual_upload = NULL;
	vf->dolphin_upload = 0;
	vf->dolphin_replace = NULL;
	vf->staged = 0;
	if (devices[dev].kind == DEV_GBA) return strchr(rest + 1, '/') ? FLIPPY_RESULT_NO_PATH : gba_open(rest + 1, vf, write, offset);
	if (devices[dev].kind == DEV_MEMCARD) {
		if (strchr(rest + 1, '/')) return FLIPPY_RESULT_NO_PATH;
		if (write && offset) return FLIPPY_RESULT_DENIED;     /* a save is imported in one go */
		if (write) {
			const char *dot = strrchr(rest, '.');
			snprintf(vf->mext, sizeof(vf->mext), "%s", dot ? dot : "");
		}
		return write ? mc_open_write(dev, rest + 1, vf) : mc_open_read(dev, rest + 1, vf);
	}
	if (devices[dev].kind == DEV_DVD) {
		if (write) return FLIPPY_RESULT_WRITE_PROTECTED;
		if (!disc_free()) return FLIPPY_RESULT_LOCKED;
		dvd_verify();                                                 /* not a copy under the name of a disc that was swapped */
		if (strchr(rest + 1, '/') || !dvd_is_image(rest + 1)) return FLIPPY_RESULT_NO_FILE;
		vf->size = dvd_size;
		return 0;
	}
	if (devices[dev].kind == DEV_FLIPPY) {
		if (write) {
			if (!di_flippy_ok()) {                               /* the disc holds the bus: a whole new file may wait on an SD card */
				stage_slot *wait = offset ? NULL : stage_plain_begin(rest);
				if (!wait) return FLIPPY_RESULT_LOCKED;
				int r = stage_open(wait, vf, fi, write, 0);
				if (r) stage_drop(wait);
				return r;
			}
			if (flippy_isdir_live(rest)) return FLIPPY_RESULT_DENIED;   /* never truncate using cached type information */
			if (offset == 0) flippy_unlink_cached(rest);                /* no truncate in the API */
		}
		int r = flippy_open(fi, rest, write ? (FLIPPY_FLAG_DEFAULT | FLIPPY_FLAG_WRITE) : FLIPPY_FLAG_DEFAULT);
		if (r != FLIPPY_RESULT_OK) return r;
		vf->size = fi->file.size;
		flippy_open_files++;
		if (write) {
			flippy_writers++;
			flippy_index_invalidate(rest);
		}
		return 0;
	}
	if (fat_sick[dev]) { x_rescan(1); if (!devices[dev].mounted) return FLIPPY_RESULT_NO_FILE; }
	fat_path(dev, rest, fp, sizeof(fp));
	int flags = write ? (O_WRONLY | O_CREAT | (offset ? 0 : O_TRUNC)) : O_RDONLY;
	vf->fd = open(fp, flags, 0666);
	if (vf->fd < 0) { if (errno == EIO) fat_sick[dev] = 1; return 100 + errno; }
	struct stat st;
	vf->size = fstat(vf->fd, &st) == 0 ? (u64)st.st_size : 0;
	return 0;
}

static int x_close_file(vfile *vf);

static int x_open(const char *path, vfile *vf, flippyfileinfo *fi, int write, u32 offset)
{
	char rest[PATH_MAX_LEN], raw[PATH_MAX_LEN];
	int dev = split_path(path, rest);
	if (dev < 0 || !strcmp(rest, "/")) return FLIPPY_RESULT_NO_FILE;
	const char *leaf = vmc_resolve(dev, rest, raw);
	const char *gci = dolphin_leaf(dev, rest, leaf);
	char *replace = NULL;
	if (gci) {
		if (!dolphin_gci_leaf(gci)) return write ? FLIPPY_RESULT_DENIED : FLIPPY_RESULT_NO_FILE;
		if (write && (leaf ? vmc_filesize(dev, raw, gci) : mc_filesize(dev, gci)) >= 0) {
			replace = strdup(gci);
			if (!replace) return FLIPPY_RESULT_NOT_ENOUGH_CORE;
		}
		if (leaf) leaf = gci;
		else memmove(rest + 1, gci, strlen(gci) + 1);
	}
	if (leaf && (!*leaf || strchr(leaf, '/'))) return FLIPPY_RESULT_NO_FILE;
	vf->staged = 0;                          /* set again by stage_open */
	int result;
	if (leaf && write) result = vmc_open_write(dev, raw, leaf, vf, offset);
	else {
		result = x_open_file(dev, leaf ? raw : rest, vf, fi, write, offset);
		if (!result && leaf && (result = vmc_prepare(vf, leaf))) x_close_file(vf);
	}
	if (!result) {
		vf->dolphin_upload = gci && write;
		vf->dolphin_replace = replace;
		vf->virtual_failed = 0;
		vf->stage_cart_save = 0;
		atomic_fetch_add(&dev_handles[vf->dev], 1);
	} else free(replace);
	return result;
}

static int x_last;                         /* the last FlippyDrive result or errno behind a failed read/write */

/* The FlippyDrive now and then hands back a 0 instead of the real first byte of a 16 KiB piece of a read (seen about
 * once per 3 GiB, always one byte, always 0, at 0, 16 or 32 KiB into a 64 KiB read; the data on it is right and
 * a second read gives it). So every byte that starts such a piece and reads as 0 is read once more on its own. */
static u32 flippy_zero_fixes;                /* shown in SITE INFO */
static void flippy_zero_check(flippyfileinfo *fi, u8 *buf, u32 p, u32 off)
{
	u8 again;
	if (buf[p]) return;
	if (flippy_pread(fi, &again, 1, off + p) != FLIPPY_RESULT_OK || !again) return;
	buf[p] = again;
	flippy_zero_fixes++;
	log_info(DEVN_FLIPPY, "a read gave 0 instead of %02X at byte %u, read it again", again, (unsigned)(off + p));
}

static flippyresult flippy_pread_checked(flippyfileinfo *fi, u8 *buf, u32 len, u32 off)
{
	flippyresult r = flippy_pread(fi, buf, len, off);
	if (r != FLIPPY_RESULT_OK || !len) return r;
	u32 body = len > 32 ? -(u32)(uintptr_t)buf & 31 : 0;          /* where flippy_pread's main transfer starts */
	flippy_zero_check(fi, buf, 0, off);
	for (u32 p = (16384 - off % 16384) % 16384; p < len; p += 16384)              /* pieces of the file */
		if (p) flippy_zero_check(fi, buf, p, off);
	for (u32 p = body; p < len; p += 16384)                                      /* pieces of the transfer */
		if (p && (off + p) % 16384) flippy_zero_check(fi, buf, p, off);
	u32 tail = body + ((len - body) & ~31);                                      /* the short last transfer */
	if (len > 32 && tail < len && tail && (off + tail) % 16384 && (tail - body) % 16384) flippy_zero_check(fi, buf, tail, off);
	return FLIPPY_RESULT_OK;
}

static int x_read_file(vfile *vf, void *buf, u32 len, u32 off)
{
	if (devices[vf->dev].kind == DEV_GBA) return gba_read(vf, buf, len, off);
	if (devices[vf->dev].kind == DEV_MEMCARD) {
		if (!vf->mem || (u64)off + len > vf->size) return -1;
		memcpy(buf, vf->mem + off, len);
		return 0;
	}
	if (devices[vf->dev].kind == DEV_DVD) return dvd_read(buf, len, off) ? -1 : 0;
	if (devices[vf->dev].kind == DEV_FLIPPY)
		return (x_last = flippy_pread_checked(vf->fi, buf, len, off)) == FLIPPY_RESULT_OK ? 0 : -1;
	if (lseek(vf->fd, off, SEEK_SET) != (off_t)off) { x_last = 100 + errno; return -1; }
	u8 *p = buf;
	while (len) {
		int n = read(vf->fd, p, len);
		if (n <= 0) { x_last = n ? 100 + errno : 0; if (errno == EIO) fat_sick[vf->dev] = 1; return -1; }
		p += n;
		len -= n;
	}
	return 0;
}

static int x_read(vfile *vf, void *buf, u32 len, u32 off)
{
	return vf->virtual_save ? vmc_read(vf, buf, len, off) : x_read_file(vf, buf, len, off);
}

static int x_write(vfile *vf, const void *buf, u32 len, u32 off)
{
	if (!vf->mwrite) return -1;
	int whole_save = buffered_card_upload(vf) || devices[vf->dev].kind == DEV_MEMCARD || devices[vf->dev].kind == DEV_GBA;
	if (whole_save && (off > vf->size || (u64)off + len > vf->mcap)) {     /* a save is one piece: no gap that would hold what was left in memory */
		vf->virtual_failed = 1;
		return -1;
	}
	if (vf->virtual_upload || devices[vf->dev].kind == DEV_MEMCARD || devices[vf->dev].kind == DEV_GBA) {
		if (mem_grow(vf, (u64)off + len)) {
			if (whole_save_upload(vf)) vf->virtual_failed = 1;
			return -1;
		}
		memcpy(vf->mem + off, buf, len);
		if (off + len > vf->size) vf->size = off + len;
		return 0;
	}
	if (devices[vf->dev].kind == DEV_DVD) return -1;
	if (devices[vf->dev].kind == DEV_FLIPPY)
		return (x_last = flippy_pwrite(vf->fi, buf, len, off)) == FLIPPY_RESULT_OK ? 0 : -1;
	if (lseek(vf->fd, off, SEEK_SET) != (off_t)off) { x_last = 100 + errno; return -1; }
	const u8 *p = buf;
	while (len) {
		int n = write(vf->fd, p, len);
		if (n <= 0) { x_last = n ? 100 + errno : 0; if (errno == EIO) fat_sick[vf->dev] = 1; return -1; }
		p += n;
		len -= n;
	}
	return 0;
}

static int x_close_file(vfile *vf)
{
	int checked = 0;
	if (vf->dolphin_upload) {
		checked = vf->virtual_failed ? FLIPPY_RESULT_DISK_ERR : mc_check_dolphin_upload(vf);
		free(vf->dolphin_replace);
		vf->dolphin_replace = NULL;
	}
	if (vf->virtual_upload) {
		int r = checked ? checked : vf->virtual_failed ? FLIPPY_RESULT_DISK_ERR : vmc_update(vf->dev, vf->virtual_upload, vf, NULL);
		free(vf->virtual_upload);
		free(vf->mem);
		vf->virtual_upload = NULL;
		vf->mem = NULL;
		return r;
	}
	free(vf->virtual_save);
	vf->virtual_save = NULL;
	if (devices[vf->dev].kind == DEV_GBA) return gba_close(vf);
	if (devices[vf->dev].kind == DEV_MEMCARD) {
		int r = vf->virtual_failed ? FLIPPY_RESULT_DISK_ERR : checked;
		if (!r && vf->mwrite && vf->mem) {
			int kind = vf->dev == 4 ? TV_SAVE_MCA : TV_SAVE_MCB;
			if (!(r = save_write_begin(kind))) { r = mc_close_write(vf->dev, vf); save_write_end(kind); }
		}
		free(vf->mem);
		vf->mem = NULL;
		return r;                                /* >0: the save was refused, with a reason code */
	}
	if (devices[vf->dev].kind == DEV_DVD) return 0;
	if (devices[vf->dev].kind == DEV_FLIPPY) {
		int r = flippy_close(vf->fi);
		flippy_open_files--;
		if (vf->mwrite) flippy_writers--;
		return r == FLIPPY_RESULT_OK ? 0 : -1;
	}
	return close(vf->fd);
}

static int x_close(vfile *vf)
{
	int dev = vf->dev, result = x_close_file(vf);
	atomic_fetch_sub(&dev_handles[dev], 1);
	return result;
}

static int x_mkdir(const char *path)
{
	char rest[PATH_MAX_LEN], fp[PATH_MAX_LEN + 8];
	int dev = split_path(path, rest);
	if (dev < 0 || !strcmp(rest, "/")) return FLIPPY_RESULT_DENIED;
	char raw[PATH_MAX_LEN];
	if (vmc_resolve(dev, rest, raw)) return FLIPPY_RESULT_WRITE_PROTECTED;
	if (devices[dev].kind == DEV_MEMCARD || devices[dev].kind == DEV_DVD || devices[dev].kind == DEV_GBA) return FLIPPY_RESULT_DENIED;
	if (devices[dev].kind == DEV_FLIPPY) return flippy_mkdir_cached(rest);
	if (fat_sick[dev]) { x_rescan(1); if (!devices[dev].mounted) return FLIPPY_RESULT_NO_PATH; }
	fat_path(dev, rest, fp, sizeof(fp));
	if (mkdir(fp, 0777) == 0) return 0;
	if (errno == EIO) fat_sick[dev] = 1;
	return 100 + errno;
}

static int x_delete(const char *path)
{
	char rest[PATH_MAX_LEN], fp[PATH_MAX_LEN + 8];
	int dev = split_path(path, rest);
	if (dev < 0 || !strcmp(rest, "/")) return FLIPPY_RESULT_DENIED;
	char raw[PATH_MAX_LEN];
	const char *leaf = vmc_resolve(dev, rest, raw);
	const char *gci = dolphin_leaf(dev, rest, leaf);
	if (gci) {
		if (!dolphin_gci_leaf(gci)) return FLIPPY_RESULT_WRITE_PROTECTED;
		if (!cfg.save_backup) return MC_RESULT_NO_BACKUP;
		if (leaf) leaf = gci;
		else memmove(rest + 1, gci, strlen(gci) + 1);
	}
	if (leaf) return !*leaf || strchr(leaf, '/') ? FLIPPY_RESULT_WRITE_PROTECTED : vmc_update(dev, raw, NULL, leaf);
	if (devices[dev].kind == DEV_MEMCARD) {
		if (strchr(rest + 1, '/')) return FLIPPY_RESULT_NO_PATH;
		int kind = dev == 4 ? TV_SAVE_MCA : TV_SAVE_MCB;
		int r = save_write_begin(kind);
		if (r) return r;
		r = mc_delete(dev, rest + 1);
		save_write_end(kind);
		return r;
	}
	if (devices[dev].kind == DEV_DVD) return FLIPPY_RESULT_WRITE_PROTECTED;
	if (devices[dev].kind == DEV_GBA) return gba_delete(rest + 1);
	stage_slot *sl = stage_find(dev, rest);
	if (sl) return stage_delete(sl, rest);
	if (devices[dev].kind == DEV_FLIPPY) return flippy_unlink_cached(rest);
	fat_path(dev, rest, fp, sizeof(fp));
	if (unlink(fp) == 0) return 0;
	if (rmdir(fp) == 0) return 0;
	return 100 + errno;
}

/* ---------- directory listing: collected under the lock, sent without it ---------- */

typedef struct {
	char name[256];
	u8 isdir;
	u8 synthetic;
	u8 mon, day;
	u16 year;
	u64 size;
} fentry;

typedef struct {
	fentry *e;
	int n, cap;
} dirlist;

static int dirlist_add(dirlist *dl, const char *name, int isdir, u64 size, int y, int m, int d)
{
	if (dl->n == dl->cap) {
		int cap = dl->cap ? dl->cap * 2 : 64;
		fentry *e = realloc(dl->e, cap * sizeof(fentry));
		if (!e) return -1;
		dl->e = e;
		dl->cap = cap;
	}
	fentry *e = &dl->e[dl->n++];
	snprintf(e->name, sizeof(e->name), "%s", name);
	e->isdir = isdir;
	e->synthetic = 0;
	e->size = size;
	e->year = y;
	e->mon = (m < 1 || m > 12) ? 1 : m;
	e->day = d < 1 ? 1 : d;
	return 0;
}

/* drops names starting with a dot, as ls does without -a */
static void dirlist_drop_hidden(dirlist *dl)
{
	int k = 0;
	for (int i = 0; i < dl->n; i++) if (dl->e[i].name[0] != '.') dl->e[k++] = dl->e[i];
	dl->n = k;
}

/* 0 = ok, <0 = out of memory, >0 = card error code */
static int mc_listdir(int dev, dirlist *dl);
static int dvd_listdir(dirlist *dl);
static int gba_listdir(dirlist *dl);
static int vmc_listdir(int dev, const char *raw, dirlist *dl);
/* a slow wait (the disc spinning up, a cartridge being read, a long copy) on the thread that serves a request: the SMB
 * server tells its client the request is still being worked on (smb_impl.h); a no-op on every other thread */
static void smb_wait_tick(void);

#include "flippy_index_impl.h"

static int dev_shown(int i)
{
	return devices[i].mounted;
}

static int vmc_add_folders(const char *path, dirlist *dl)
{
	size_t prefix = strlen(path) + 1;
	int n = dl->n;
	for (int i = 0; i < n; i++) {
		const fentry *e = &dl->e[i];
		size_t len = strlen(e->name);
		if (e->isdir || len <= 4 || strcasecmp(e->name + len - 4, ".raw") ||
		    !mc_image_blocks(e->size)) continue;
		char folder[sizeof(e->name)];
		if (len + sizeof(VMC_SUFFIX) > sizeof(folder) ||
		    prefix + len + sizeof(VMC_SUFFIX) >= PATH_MAX_LEN) continue;
		snprintf(folder, sizeof(folder), "%s" VMC_SUFFIX, e->name);
		int j = 0;
		while (j < n && strcasecmp(dl->e[j].name, folder)) j++;
		if (j < n) continue;
		if (dirlist_add(dl, folder, 1, 0, e->year, e->mon, e->day) < 0) return -1;
		dl->e[dl->n - 1].synthetic = 1;
	}
	return 0;
}

/* FTP uploads of a whole file on an SD card or the FlippyDrive go to <name>.gcremote-part next to the target and are only
 * renamed over it when everything arrived (cmd_stor). The ones being written are kept here (under st_lock); listings never
 * show such a file, and one that is not being written is left over from an upload that did not finish and is deleted. */
#define PART_SUFFIX ".gcremote-part"
#define PART_SLOTS (MAX_SESSIONS + 1)
static char part_busy[PART_SLOTS][PATH_MAX_LEN];

static int part_is_busy(const char *part)
{
	for (int i = 0; i < PART_SLOTS; i++) if (part_busy[i][0] && !strcasecmp(part_busy[i], part)) return 1;
	return 0;
}

static int part_leaf(const char *name)
{
	size_t n = strlen(name), k = sizeof(PART_SUFFIX) - 1;
	return n > k && !strcasecmp(name + n - k, PART_SUFFIX);
}

/* after a listing of path on an SD card or the FlippyDrive: the part files leave the list, the ones nobody writes are deleted */
static void x_parts_sweep(int dev, const char *path, dirlist *dl)
{
	int j = 0;
	for (int i = 0; i < dl->n; i++) {
		if (dl->e[i].isdir || dl->e[i].synthetic || !part_leaf(dl->e[i].name)) { dl->e[j++] = dl->e[i]; continue; }
		char full[PATH_MAX_LEN];
		if (snprintf(full, sizeof(full), "%s%s%s", path, path[strlen(path) - 1] == '/' ? "" : "/", dl->e[i].name) < (int)sizeof(full) && !part_is_busy(full)
		    && !x_delete(full))
			log_info(devices[dev].folder, "deleted %s, left by an upload that did not finish", full);
	}
	dl->n = j;
}

static void stage_list(const char *rest, dirlist *dl);
static int x_listdir(const char *path, dirlist *dl)
{
	char rest[PATH_MAX_LEN], fp[PATH_MAX_LEN + 8];
	if (!strcmp(path, "/")) x_rescan(0);    /* refreshing the top folder looks for new cards */
	int dev = split_path(path, rest);

	if (dev == -1) {
		for (int k = 0; k < NDEV; k++)
			if (dev_shown(dev_order[k]) && dirlist_add(dl, devices[dev_order[k]].folder, 1, 0, 2026, 1, 1) < 0) return -1;
		return 0;
	}
	if (dev < 0) return FLIPPY_RESULT_NO_PATH;
	char raw[PATH_MAX_LEN];
	const char *leaf = vmc_resolve(dev, rest, raw);
	const char *card = devices[dev].kind == DEV_MEMCARD ? rest + 1 : leaf;
	if (card) {
		const char *region = dolphin_leaf(dev, rest, leaf);
		if (*card && (!region || *region)) return FLIPPY_RESULT_NO_PATH;
		int r = devices[dev].kind == DEV_MEMCARD ? mc_listdir(dev, dl) : vmc_listdir(dev, raw, dl);
		if (r || !cfg.dolphin_gci) return r;
		if (region) {
			int j = 0;
			for (int i = 0; i < dl->n; i++)
				if (dolphin_gci_leaf(dl->e[i].name)) dl->e[j++] = dl->e[i];
			dl->n = j;
		} else {
			for (unsigned i = 0; i < sizeof(dolphin_regions) / sizeof(*dolphin_regions); i++)
				if (dirlist_add(dl, dolphin_regions[i], 1, 0, 2026, 1, 1) < 0) return -1;
		}
		return 0;
	}
	if (devices[dev].kind == DEV_DVD) return strcmp(rest, "/") ? FLIPPY_RESULT_NO_PATH : dvd_listdir(dl);
	if (devices[dev].kind == DEV_GBA) return strcmp(rest, "/") ? FLIPPY_RESULT_NO_PATH : gba_listdir(dl);

	if (devices[dev].kind == DEV_FLIPPY) {
		int r = flippy_list_cached(rest, dl);
		if (!r) { x_parts_sweep(dev, path, dl); stage_list(rest, dl); }
		return r ? r : vmc_add_folders(path, dl);
	}

	fat_path(dev, rest, fp, sizeof(fp));
	DIR *dir = opendir(fp);
	if (!dir) return 100 + errno;
	struct dirent *de;
	int fail = 0;
	int plen = strlen(fp);
	while (!fail && (de = readdir(dir))) {
		if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
		char full[PATH_MAX_LEN + 8 + 256];
		snprintf(full, sizeof(full), "%s%s%s", fp, (plen && fp[plen - 1] == '/') ? "" : "/", de->d_name);
		struct stat st;
		int isdir = 0, y = 1980, m = 1, d = 1;
		u64 size = 0;
		if (stat(full, &st) == 0) {
			isdir = S_ISDIR(st.st_mode);
			size = st.st_size;
			struct tm tmv;
			if (gmtime_r(&st.st_mtime, &tmv)) { y = tmv.tm_year + 1900; m = tmv.tm_mon + 1; d = tmv.tm_mday; }
		} else if (de->d_type == DT_DIR) isdir = 1;
		if (dirlist_add(dl, de->d_name, isdir, size, y, m, d) < 0) fail = 1;
	}
	closedir(dir);
	if (!fail) x_parts_sweep(dev, path, dl);
	return fail ? -1 : vmc_add_folders(path, dl);
}

/* ---------- locked versions, for everything outside this section ---------- */

static int v_isdir(const char *path) { ST_LOCK(); int r = x_isdir(path); ST_UNLOCK(); return r; }
static int v_exists(const char *path) { ST_LOCK(); int r = x_exists(path); ST_UNLOCK(); return r; }
static s64 v_filesize(const char *path) { ST_LOCK(); s64 r = x_filesize(path); ST_UNLOCK(); return r; }
static int v_mkdir(const char *path) { ST_LOCK(); int r = x_mkdir(path); ST_UNLOCK(); return r; }
static int v_delete(const char *path) { ST_LOCK(); int r = x_delete(path); ST_UNLOCK(); free_dirty(); return r; }
static int v_dolphin_save(const char *path)
{
	char rest[PATH_MAX_LEN], raw[PATH_MAX_LEN];
	ST_LOCK();
	int dev = split_path(path, rest);
	const char *leaf = dev < 0 ? NULL : dolphin_leaf(dev, rest, vmc_resolve(dev, rest, raw));
	int save = leaf && dolphin_gci_leaf(leaf);
	ST_UNLOCK();
	return save;
}
static int v_listdir(const char *path, dirlist *dl) { ST_LOCK(); int r = x_listdir(path, dl); ST_UNLOCK(); return r; }
static atomic_int dvd_dead;                  /* the disc drive stopped answering (dvd_impl.h) */
static void v_rescan(void) { ST_LOCK(); flippy_index_clear(); dvd_dead = 0; x_rescan(1); dvd_request_probe(); ST_UNLOCK(); }
static int v_open(const char *path, vfile *vf, flippyfileinfo *fi, int write, u32 offset)
{
	ST_LOCK(); int r = x_open(path, vf, fi, write, offset); ST_UNLOCK(); return r;
}
/* an upload (SMB, FTP STOR) opens its target: on the FlippyDrive while the disc is read it may go to an SD card first (vf->staged) */
static int v_open_staging(const char *path, vfile *vf, flippyfileinfo *fi, u32 offset)
{
	ST_LOCK(); stage_plain_ok = 1; int r = x_open(path, vf, fi, 1, offset); stage_plain_ok = 0; ST_UNLOCK(); return r;
}
static int v_read(vfile *vf, void *buf, u32 len, u32 off) { ST_LOCK(); int r = x_read(vf, buf, len, off); ST_UNLOCK(); return r; }
static int v_write(vfile *vf, const void *buf, u32 len, u32 off) { ST_LOCK(); int r = x_write(vf, buf, len, off); ST_UNLOCK(); return r; }
static int v_close(vfile *vf) { ST_LOCK(); int r = x_close(vf); ST_UNLOCK(); return r; }

/* An upload that broke off (the connection dropped before the client closed the file): what arrived is deleted, so no
 * empty or half file stays under the name. Only on an SD card or the FlippyDrive: a memory card or cartridge save is
 * only written when it is complete, and deleting there would remove the save that was there before. */
static int leftover_deletable(const char *path)
{
	char rest[PATH_MAX_LEN];
	ST_LOCK();
	int dev = split_path(path, rest);
	int r = dev >= 0 && strcmp(rest, "/") && (devices[dev].kind == DEV_FLIPPY || devices[dev].kind == DEV_FAT) && !v_is_virtual(path);
	ST_UNLOCK();
	return r;
}
#define LEFTOVER_LATER 4
static struct { char path[PATH_MAX_LEN]; s64 size; u32 since; } leftover_later[LEFTOVER_LATER];   /* under st_lock */
/* deletes the file a broken upload left (size: what it holds, -1 not known). The FlippyDrive answers "busy" while the
 * disc holds the bus: then the background thread tries again (leftover_tick). 0, the result, or FLIPPY_RESULT_LOCKED when later. */
static int leftover_delete(const char *path, s64 size)
{
	int r = v_delete(path);
	if (r != FLIPPY_RESULT_LOCKED) return r == FLIPPY_RESULT_NO_FILE ? 0 : r;
	ST_LOCK();
	for (int i = 0; i < LEFTOVER_LATER; i++)
		if (!leftover_later[i].path[0]) {
			snprintf(leftover_later[i].path, sizeof(leftover_later[i].path), "%s", path);
			leftover_later[i].size = size;
			leftover_later[i].since = now_ms();
			break;
		}
	ST_UNLOCK();
	return r;
}
/* the background thread: the leftovers that waited for the FlippyDrive. One that changed size meanwhile (a new upload
 * under the same name) is left alone, and after 10 minutes one is given up. */
static void leftover_tick(void)
{
	for (int i = 0; i < LEFTOVER_LATER; i++) {
		char path[PATH_MAX_LEN];
		ST_LOCK();
		snprintf(path, sizeof(path), "%s", leftover_later[i].path);
		s64 size = leftover_later[i].size;
		int old = path[0] && now_ms() - leftover_later[i].since > 600000;
		ST_UNLOCK();
		if (!path[0]) continue;
		s64 now = v_filesize(path);
		int r = old || now < 0 || (size >= 0 && now != size) ? FLIPPY_RESULT_NO_FILE : v_delete(path);
		if (r == FLIPPY_RESULT_LOCKED) continue;
		if (!r) log_info(DEVN_FLIPPY, "deleted %s, left by an upload that did not finish", path);
		ST_LOCK();
		leftover_later[i].path[0] = 0;
		ST_UNLOCK();
	}
}

static void pcb_queue(const char *card_path);
#include "memcard_impl.h"
#include "dvd_impl.h"
#include "config_impl.h"

/* ======================================================================
 * Sessions
 * ==================================================================== */

struct term;

typedef struct {
	int id;
	struct term *t;          /* set while the session is a shell: replies go to the terminal */
	atomic_int active;       /* slot in use */
	atomic_int kick;         /* asked to leave to make room */
	int ctrl_eof;            /* a copy found the control connection closed (the close is already read, so read_cmd must not wait for it) */
	atomic_int in_cmd;       /* busy with a command (never kicked) */
	atomic_uint last_cmd;    /* when the last command finished, ms since start */
	s32 ctrl;
	s32 pasv;                /* listening data socket, -1 if none */
	char peer[20];
	int authed;              /* FTP: logged in (always, while no password is set) */
	char cwd[PATH_MAX_LEN];
	char rnfr[PATH_MAX_LEN];
	u32 rest;
	char rbuf[1024];
	int rlen;
	u8 *buf;                 /* IO_SIZE bytes, 32-byte aligned */
	u8 *buf2;                /* a second one: the card fills one while the network sends the other */
	flippyfileinfo *fi;      /* 32-byte aligned */
	flippyfileinfo *fi2;     /* second handle, for copies */
	char cpfr[PATH_MAX_LEN];
	sem_t wake;
	lwp_t thread;
	const char *svc;         /* "FTP", "SSH", "Shell", "SFTP", "SCP", "SMB": shown in the log */
} session;

static session sessions[MAX_SESSIONS];
static const char *svc(const session *s) { return s && s->svc ? s->svc : "SSH"; }

/* a line that belongs to a client: FTP sessions have id 1 to MAX_SESSIONS, the SSH family MAX_SESSIONS + 1 and up (SFTP, SCP and the shell are SSH sessions) */
static int client_byte(const session *s)
{
	int client = TV_CL_NONE;
	if (s && s->svc) {
		if (!strcmp(s->svc, "FTP")) client = tv_client_byte(TV_PROTO_FTP, s->id);
		else if (!strcmp(s->svc, "SSH") || !strcmp(s->svc, "SFTP") || !strcmp(s->svc, "SCP") || !strcmp(s->svc, "Shell")) client = tv_client_byte(TV_PROTO_SSH, s->id - MAX_SESSIONS);
	}
	return client;
}
/* a line of a client: the subject is its service tag (FTP, SSH, SFTP, SCP, Shell); plain, a warning or an error as the site says (red or orange band, counted) */
static void log_c(const session *s, const char *fmt, ...) { va_list ap; va_start(ap, fmt); say_level(TV_LV_INFO, client_byte(s), svc(s), fmt, ap); va_end(ap); }
static void log_c_err(const session *s, const char *fmt, ...) { va_list ap; va_start(ap, fmt); say_level(TV_LV_ERR, client_byte(s), svc(s), fmt, ap); va_end(ap); }
static void log_c_warn(const session *s, const char *fmt, ...) { va_list ap; va_start(ap, fmt); say_level(TV_LV_WARN, client_byte(s), svc(s), fmt, ap); va_end(ap); }
static const char *reason_text(int r);
/* what a client did, as one line when it is done: "<verb> <path>", "<verb> <path> -> <path2>", or "<verb> <path> failed: <reason>". The verbs are the LV_ words of logfmt.h, the same
 * for every protocol. A failure of gcremote or the card is an error; a request that cannot be done (no such file, the name is taken) is a plain line. */
static void log_c_done(const session *s, const char *verb, const char *path, const char *path2, int r)
{
	char to[PATH_MAX_LEN + 8] = "";
	if (path2) snprintf(to, sizeof(to), " -> %s", path2);
	if (!r) log_c(s, "%s %s%s", verb, path, to);
	else (r == FLIPPY_RESULT_DISK_ERR || r == FLIPPY_RESULT_NOT_READY || r == FLIPPY_RESULT_NOT_ENOUGH_CORE ? log_c_err : log_c)(s, "%s %s%s failed: %s", verb, path, to, reason_text(r));
}
static mutex_t sess_lock;
static int pasv_next;
static atomic_int quitting;
static atomic_int network_ready;

/* What the main thread should do next; set by SITE commands or the START button. */
enum { ACT_NONE, ACT_EXIT, ACT_REBOOT, ACT_RUN };
static atomic_int pending_action;
static atomic_int saves_writing;              /* save writes running right now */
static atomic_int save_writes[TV_SAVE_COUNT];
static int save_write_begin(int kind)
{
	atomic_fetch_add(&saves_writing, 1);
	if (pending_action) { atomic_fetch_sub(&saves_writing, 1); return SAVE_RESULT_STOPPING; }   /* do_action counts after pending_action is set */
	atomic_fetch_add(&save_writes[kind], 1);
	return 0;
}
static void save_write_end(int kind)
{
	atomic_fetch_sub(&save_writes[kind], 1);
	atomic_fetch_sub(&saves_writing, 1);
}

static atomic_int leave_force;            /* leaving on purpose with something running (the START hold, or a FORCE command): do_action does not wait for a save write. Set only together with the accepted action (request_action_f) */
static u8 *run_image;
static u32 run_len;
static char run_name[PATH_MAX_LEN];

/* Thread stacks come from the heap: libogc's own stack area is too small for all threads. */
static void *thread_stacks[32];              /* threads never end, so stacks are never freed */
static int nthread_stacks;

static int start_thread_prio(lwp_t *th, void *(*fn)(void *), void *arg, u32 stack, u8 prio, const char *what)
{
	void *mem = memalign(32, stack);
	if (!mem || LWP_CreateThread(th, fn, arg, mem, stack, prio) != 0) {    /* it returns EAGAIN etc., not negative */
		log_err(LS_GCREMOTE, "could not start %s (%s)", what, mem ? "thread" : "out of memory");
		free(mem);
		return -1;
	}
	if (nthread_stacks < 32) thread_stacks[nthread_stacks++] = mem;
	return 0;
}

static int start_thread(lwp_t *th, void *(*fn)(void *), void *arg, u32 stack, const char *what)
{
	return start_thread_prio(th, fn, arg, stack, 50, what);
}

static u32 now_ms(void)
{
	return diff_msec(boot_time, gettime());
}

/* File transfers for the Leave overlay, the refusal of remote exits and the update (PLAN-crt-video.md 5.9): one xfer_begin and exactly one xfer_end each, on every exit path,
 * which keep a slot of the table. FTP RETR and STOR, copies, SCP, SFTP file handles and SMB file handles have one. Only a transfer that moved data in the last
 * XFER_WINDOW_MS counts (xfers_active): a client that vanished in the middle (FTP STOR waits in net_recv without a timeout, an SMB connection without FIN stays until all
 * client slots are full) or an Explorer window that keeps a read handle open does not keep the count up, so START leaves at once. Every block sent, received, read or
 * written calls xfer_touch. */
#define XFER_SLOTS 96
#define XFER_WINDOW_MS TV_XFER_WINDOW_MS
static atomic_int xfer_used[XFER_SLOTS];
static atomic_uint xfer_last[XFER_SLOTS];       /* now_ms() of the last data (never 0 while the slot is used) */
static atomic_int xfer_progress[XFER_SLOTS];    /* percent + 1, 0 = unknown */
static atomic_int xfer_overflow;                /* transfers that found no slot: always counted until they end */
static u32 xfer_stamp(void) { u32 t = now_ms(); return t ? t : 1; }
/* the slot to hand to xfer_touch and xfer_end (-1: the table was full, counted as always active) */
static int xfer_begin(void)
{
	for (int i = 0; i < XFER_SLOTS; i++) {
		int zero = 0;
		if (atomic_compare_exchange_strong(&xfer_used[i], &zero, 1)) { atomic_store(&xfer_last[i], xfer_stamp()); return i; }
	}
	atomic_fetch_add(&xfer_overflow, 1);
	return -1;
}
static void xfer_touch(int id) { if (id >= 0) atomic_store(&xfer_last[id], xfer_stamp()); }
static void xfer_end(int id)
{
	if (id < 0) { atomic_fetch_sub(&xfer_overflow, 1); return; }
	atomic_store(&xfer_last[id], 0);
	atomic_store(&xfer_progress[id], 0);
	atomic_store(&xfer_used[id], 0);
	free_dirty();                                      /* a transfer ended: it may have written (the free space of the cards is read again in the background) */
}
static int xfers_active(void)
{
	unsigned stamp[XFER_SLOTS];
	unsigned window = XFER_WINDOW_MS;
#ifdef GCREMOTE_HOST
	if (getenv("GCREMOTE_TEST_XFER_MS")) window = (unsigned)atoi(getenv("GCREMOTE_TEST_XFER_MS"));
#endif
	for (int i = 0; i < XFER_SLOTS; i++) stamp[i] = atomic_load(&xfer_used[i]) ? atomic_load(&xfer_last[i]) : 0;
	return tv_xfers_active(stamp, XFER_SLOTS, now_ms(), window) + atomic_load(&xfer_overflow);
}

static int fat_space(int dev, u64 *total, u64 *free);
#include "gba_impl.h"

/* Caller holds st_lock and has established that the device is idle. */
static int fat_space(int dev, u64 *total, u64 *free)
{
	struct statvfs st;
	char root[16];
	snprintf(root, sizeof(root), "%s:/", devices[dev].name);
	if (statvfs(root, &st)) return -1;
	u64 unit = st.f_frsize ? st.f_frsize : st.f_bsize;
	*total = (u64)st.f_blocks * unit;
	*free = (u64)st.f_bfree * unit;
#ifdef GCREMOTE_HOST
	char fn[24];                                                 /* tests: "<name>.free" in the run dir holds the free bytes to report */
	snprintf(fn, sizeof(fn), "%s.free", devices[dev].name);
	FILE *ff = fopen(fn, "r");
	if (ff) { unsigned long long v; if (fscanf(ff, "%llu", &v) == 1) *free = v; fclose(ff); }
#endif
	return 0;
}

#include "stage_impl.h"

/* Leaving on purpose with something running (a FORCE command, or the START hold): `on` and the warning text for the log. It takes effect only when the action is really accepted,
 * so a FORCE command that fails (a missing file, "already stopping") leaves no flag and no false warning behind. */
typedef struct { int on; char warn[200]; } exit_force;

/* Only the first request wins. For ACT_RUN the image is handed over with it. With `ef` on, an accepted request sets leave_force (before the action is visible to the main
 * thread, so do_action does not wait for a save write) and logs the warning; a refused one does neither. */
static int request_action_f(int act, u8 *img, u32 len, const char *name, const exit_force *ef)
{
	LWP_MutexLock(sess_lock);
	int ok = pending_action == ACT_NONE;
	if (ok) {
		if (act == ACT_RUN) {
			run_image = img;
			run_len = len;
			snprintf(run_name, sizeof(run_name), "%s", name);
		}
		if (ef && ef->on) atomic_store(&leave_force, 1);
		pending_action = act;
	}
	LWP_MutexUnlock(sess_lock);
	if (ok && ef && ef->on) log_warn(LS_GCREMOTE, "%s", ef->warn);
	return ok;
}
static int request_action(int act, u8 *img, u32 len, const char *name) { return request_action_f(act, img, len, name, NULL); }

/* ---------- card I/O in the background ----------
 * One worker does the card reads and writes handed to it, so a transfer can read the next block
 * (or write the last one) while the network is busy with the current one. */

typedef struct aio_req {
	vfile *vf;
	void *buf;
	u32 len, off;
	int write, result;
	int no_sem;               /* no semaphore could be made (libogc2 has 64, the network stack uses them too): the request failed, nothing was queued */
	sem_t done;
	struct aio_req *next;
} aio_req;

static mutex_t aio_lock;
static sem_t aio_wake;
static aio_req *aio_head, *aio_tail;

static void *aio_thread(void *arg)
{
	for (;;) {
		LWP_SemWait(aio_wake);
		LWP_MutexLock(aio_lock);
		aio_req *r = aio_head;
		if (r) { aio_head = r->next; if (!aio_head) aio_tail = NULL; }
		LWP_MutexUnlock(aio_lock);
		if (!r) continue;
		r->result = r->write ? v_write(r->vf, r->buf, r->len, r->off) : v_read(r->vf, r->buf, r->len, r->off);
		LWP_SemPost(r->done);
	}
	return NULL;
}

static void aio_start(aio_req *r, vfile *vf, void *buf, u32 len, u32 off, int write)
{
	r->vf = vf; r->buf = buf; r->len = len; r->off = off; r->write = write; r->next = NULL;
	r->no_sem = 0;
	if (devices[vf->dev].kind == DEV_GBA) {          /* a cartridge read can wait for minutes (the ROM is dumped first): done by the caller, so the one worker keeps serving the other transfers */
		r->no_sem = 1;
		r->result = r->write ? v_write(vf, buf, len, off) : v_read(vf, buf, len, off);
		return;
	}
	if (LWP_SemInit(&r->done, 0, 1) != 0) { r->no_sem = 1; r->result = FLIPPY_RESULT_DISK_ERR; return; }
	LWP_MutexLock(aio_lock);
	if (aio_tail) aio_tail->next = r; else aio_head = r;
	aio_tail = r;
	LWP_MutexUnlock(aio_lock);
	LWP_SemPost(aio_wake);
}

static int aio_finish(aio_req *r)
{
	if (r->no_sem) return r->result;
	LWP_SemWait(r->done);
	LWP_SemDestroy(r->done);
	return r->result;
}

/* ---------- move across cards (copy + delete) ---------- */

static int shell_copy_meter(struct term *t, const char *path, u64 done, u64 total, int finish);

static void copy_report(session *s, int xf, const char *from, u64 done, u64 total, u64 *last, int *shown)
{
	if (xf >= 0 && total) atomic_store(&xfer_progress[xf], 1 + (int)(done * 100 / total));
	u64 now = gettime();
	if (s->t && diff_msec(*last, now) >= 500) {
		*shown |= shell_copy_meter(s->t, from, done, total, 0);
		*last = now;
	}
}

/* A long copy (FTP SITE CPTO, the shell's cp and mv) runs on the session's own thread, which then reads nothing from
 * the client: a client that went away would leave the disc, the SD card and the FlippyDrive busy until the copy ends
 * (35 minutes for a disc). So between two blocks, at most twice a second, the copy looks whether the client is still
 * there. FTP: the control connection closed or reset (a command sent meanwhile is kept in rbuf for read_cmd). Shell:
 * the SSH channel closed. */
static int conn_broken(s32 sock);
static int shell_client_gone(struct term *t);
static int copy_client_gone(void *arg)
{
	session *s = arg;
	if (s->t) return shell_client_gone(s->t);
	if (s->ctrl < 0) return 0;
	if (conn_broken(s->ctrl)) return 1;
	fd_set rf;
	FD_ZERO(&rf);
	FD_SET(s->ctrl, &rf);
	struct timeval tv = { 0, 0 };
	if (net_select(s->ctrl + 1, &rf, NULL, NULL, &tv) <= 0 || s->rlen >= (int)sizeof(s->rbuf) - 1) return 0;
	int r = net_recv(s->ctrl, s->rbuf + s->rlen, sizeof(s->rbuf) - 1 - s->rlen, 0);
	if (r <= 0) { s->ctrl_eof = 1; return 1; }
	net_count_rx((unsigned)r);
	s->rlen += r;
	return 0;
}
static int copy_gone_check(session *s, u32 *checked)
{
	u32 now = now_ms();
	if (now - *checked < 500) return 0;
	*checked = now;
	return copy_client_gone(s);
}

static int copy_file_run(session *s, const char *from, const char *to, int xf)
{
	vfile in, out;
	char sz[24];
	u64 last = gettime();
	int shown = 0;
	char fr[PATH_MAX_LEN], tr[PATH_MAX_LEN];
	int fdev = split_path(from, fr), todev = split_path(to, tr);
	int disc_to_flippy = fdev >= 0 && todev >= 0 && devices[fdev].kind == DEV_DVD && devices[todev].kind == DEV_FLIPPY;
	if (disc_to_flippy) stage_wait_disc();          /* the disc after the FlippyDrive was idle a moment (disc_free) */
	int r = v_open(from, &in, s->fi, 0, 0);
	if (r) return r;
	if (in.size > BIG_LIMIT) {                       /* copied by 32 bit offsets: it would stop at 4 GiB and a move would then delete the source */
		v_close(&in);
		return BIG_RESULT_4GIB;
	}
	int staged = 0;
	if (disc_to_flippy) {
		/* the drive and the FlippyDrive share a bus: the disc is read to an SD card in one go, then moved (stage_impl.h) */
		r = stage_begin(from, to, in.size);
		if (r) {
			log_c(s, LV_COPY " %s -> %s refused: %s", from, to, reason_text(r));
			v_close(&in);
			return r;
		}
		staged = 1;
	}
	r = v_open(to, &out, s->fi2, 1, 0);
	if (r) { v_close(&in); if (staged) stage_end(to, 0, 1); return r; }
	u64 off = 0;
	u32 checked = now_ms();
	while (!r && off < in.size) {
		u32 n = (in.size - off) > IO_SIZE ? IO_SIZE : (u32)(in.size - off);
		if (copy_gone_check(s, &checked)) { r = COPY_RESULT_GONE; break; }
		if (v_read(&in, s->buf, n, (u32)off)) {
			log_c_err(s, LV_COPY " %s failed: device error reading it after %s", from, fmt_size(sz, off));
			r = FLIPPY_RESULT_DISK_ERR;
		} else if (v_write(&out, s->buf, n, (u32)off)) {
			log_c_err(s, LV_COPY " %s failed: device error writing it after %s", to, fmt_size(sz, off));
			r = FLIPPY_RESULT_DISK_ERR;
		}
		xfer_touch(xf);
		if (!r) {
			off += n;
			copy_report(s, xf, from, off, in.size, &last, &shown);
		}
	}
	v_close(&in);
	int virtual_upload = buffered_card_upload(&out);
	if (r && whole_save_upload(&out)) out.virtual_failed = 1;
	int cr = v_close(&out);
	if (cr && !r) r = cr > 0 ? cr : FLIPPY_RESULT_DISK_ERR;
	int k = staged ? stage_end(to, !r, 1) : 0;
	if (k) r = stage_move(k - 1, xf, copy_client_gone, s);
	if (r == COPY_RESULT_GONE) log_c(s, LV_COPY " %s -> %s cancelled: %s", from, to, reason_text(r));
	if (shown) shell_copy_meter(s->t, from, off, in.size, r ? -1 : 1);
	/* do not leave a half-copied file behind; a memory card save is only written when complete,
	 * and deleting there would remove the save that was already on the card */
	char rest[PATH_MAX_LEN];
	int tdev = split_path(to, rest);
	if (r && !virtual_upload && !(tdev >= 0 && (devices[tdev].kind == DEV_MEMCARD || devices[tdev].kind == DEV_GBA))) leftover_delete(to, -1);   /* the FlippyDrive may still be busy a moment: then later */
	return r;
}

/* A failed download or unpacked file is taken away again, except on a memory card or a cartridge: the file of the same name
 * there is the save that was in place, and deleting it would remove that save (a failed write is never committed, see virtual_failed). */
static void drop_failed_output(const char *path)
{
	char rest[PATH_MAX_LEN];
	int dev = split_path(path, rest);
	if (dev >= 0 && (devices[dev].kind == DEV_MEMCARD || devices[dev].kind == DEV_GBA)) return;
	v_delete(path);
}

static int copy_file(session *s, const char *from, const char *to)
{
	int xf = xfer_begin();                         /* one copy, whatever way out copy_file_run takes */
	int r = copy_file_run(s, from, to, xf);
	xfer_end(xf);
	return r;
}

static int copy_tree(session *s, const char *from, const char *to, int depth, int del)
{
	if (depth > 16) return FLIPPY_RESULT_DENIED;
	if (!v_isdir(from)) {
		log_c(s, "%s %s -> %s", del ? LV_MOVE : LV_COPY, from, to);
		int r = copy_file(s, from, to);
		return r || !del ? r : v_delete(from);
	}
	int r = v_mkdir(to);
	if (r && !v_isdir(to)) return r;

	dirlist dl = {0};
	r = v_listdir(from, &dl);
	if (r < 0) r = FLIPPY_RESULT_NOT_ENOUGH_CORE;
	for (int i = 0; !r && i < dl.n; i++) {
		if (dl.e[i].synthetic) continue;  /* the original image is already part of this tree */
		char cf[PATH_MAX_LEN], ct[PATH_MAX_LEN];
		if (snprintf(cf, sizeof(cf), "%s/%s", from, dl.e[i].name) >= (int)sizeof(cf) ||
		    snprintf(ct, sizeof(ct), "%s/%s", to, dl.e[i].name) >= (int)sizeof(ct)) {
			r = FLIPPY_RESULT_INVALID_NAME;
			break;
		}
		r = copy_tree(s, cf, ct, depth + 1, del);
	}
	free(dl.e);
	return r || !del ? r : v_delete(from);
}

/* SITE CPTO: never overwrites, except a memory card save, which is backed up first. */
static int do_copy(session *s, const char *from, const char *to)
{
	char r1[PATH_MAX_LEN], r2[PATH_MAX_LEN];
	int d1 = split_path(from, r1), d2 = split_path(to, r2);
	if (d1 < 0 || d2 < 0 || !strcmp(r1, "/") || !strcmp(r2, "/")) return FLIPPY_RESULT_DENIED;
	size_t fl = strlen(from);
	if (!strncasecmp(to, from, fl) && (to[fl] == '/' || to[fl] == 0)) return FLIPPY_RESULT_DENIED;
	if (!v_exists(from)) return FLIPPY_RESULT_NO_FILE;
	/* a save on a memory card may be replaced: the old one goes to the backups folder first */
	if (v_exists(to) && devices[d2].kind != DEV_MEMCARD && devices[d2].kind != DEV_GBA) {
		char raw[PATH_MAX_LEN];
		ST_LOCK();
		const char *leaf = vmc_resolve(d2, r2, raw);
		ST_UNLOCK();
		if (!leaf || !*leaf || strchr(leaf, '/')) return FLIPPY_RESULT_EXIST;
	}
	return copy_tree(s, from, to, 0, 0);
}

static int do_rename(session *s, const char *from, const char *to)
{
	char r1[PATH_MAX_LEN], r2[PATH_MAX_LEN], f1[PATH_MAX_LEN + 8], f2[PATH_MAX_LEN + 8];
	int d1 = split_path(from, r1), d2 = split_path(to, r2);
	if (d1 < 0 || d2 < 0 || !strcmp(r1, "/") || !strcmp(r2, "/")) return FLIPPY_RESULT_DENIED;
	size_t fl = strlen(from);
	if (!strncasecmp(to, from, fl) && to[fl] == '/') return FLIPPY_RESULT_DENIED;   /* folder into itself */
	if (v_is_virtual(from) || v_is_virtual(to)) return FLIPPY_RESULT_WRITE_PROTECTED;
	if (v_exists(to) && (d1 != d2 || strcmp(from, to) == 0 || strcasecmp(from, to))) return FLIPPY_RESULT_EXIST;    /* a rename or move never overwrites; only a change of letter case is a rename to a name that "exists" */
	if (devices[d1].kind == DEV_GBA || devices[d2].kind == DEV_GBA) return FLIPPY_RESULT_DENIED;   /* a cartridge is copied, never moved */
	if (d1 != d2) return copy_tree(s, from, to, 0, 1);  /* across cards: copy, then delete */

	int r;
	if (devices[d1].kind == DEV_MEMCARD) return FLIPPY_RESULT_DENIED;   /* saves keep their own names */
	if (devices[d1].kind == DEV_DVD) return FLIPPY_RESULT_WRITE_PROTECTED;
	ST_LOCK();
	if (devices[d1].kind == DEV_FLIPPY) r = flippy_rename_cached(r1, r2);
	else {
		fat_path(d1, r1, f1, sizeof(f1));
		fat_path(d2, r2, f2, sizeof(f2));
		r = rename(f1, f2) == 0 ? 0 : 100 + errno;
	}
	ST_UNLOCK();
	return r;
}

/* a file renamed inside one device, the target may exist already (the target is taken away first by the caller): 0 or a reason */
static int path_rename_same_dev(const char *from, const char *to)
{
	char r1[PATH_MAX_LEN], r2[PATH_MAX_LEN], f1[PATH_MAX_LEN + 8], f2[PATH_MAX_LEN + 8];
	int d1 = split_path(from, r1), d2 = split_path(to, r2), r;
	if (d1 < 0 || d1 != d2 || devices[d1].kind > DEV_FAT) return FLIPPY_RESULT_DENIED;
	ST_LOCK();
	if (devices[d1].kind == DEV_FLIPPY) r = flippy_rename_cached(r1, r2);
	else {
		fat_path(d1, r1, f1, sizeof(f1));
		fat_path(d2, r2, f2, sizeof(f2));
		r = rename(f1, f2) == 0 ? 0 : 100 + errno;
	}
	ST_UNLOCK();
	return r;
}

/* from takes the name of the file to on the same device: to is put aside first and only deleted when from has its name, so a
 * failure never loses it (it is put back). to need not exist. 0 or a reason */
static int path_replace_same_dev(const char *from, const char *to)
{
	char aside[PATH_MAX_LEN];
	int r;
	if (snprintf(aside, sizeof(aside), "%s.gcremote-replaced", to) >= (int)sizeof(aside)) return FLIPPY_RESULT_INVALID_NAME;
	ST_LOCK();
	if (!v_exists(to)) r = path_rename_same_dev(from, to);
	else {
		if (v_exists(aside)) v_delete(aside);                               /* what an earlier failure left */
		if (!(r = path_rename_same_dev(to, aside))) {
			if ((r = path_rename_same_dev(from, to))) path_rename_same_dev(aside, to);
			else v_delete(aside);
		}
	}
	ST_UNLOCK();
	return r;
}

/* what stops a rename of from to to whatever is at the target (the checks of do_rename that come before it looks at the target) */
static int rename_refusal(const char *from, const char *to)
{
	char r1[PATH_MAX_LEN], r2[PATH_MAX_LEN];
	int d1 = split_path(from, r1), d2 = split_path(to, r2);
	if (d1 < 0 || d2 < 0 || !strcmp(r1, "/") || !strcmp(r2, "/")) return FLIPPY_RESULT_DENIED;
	size_t fl = strlen(from);
	if (!strncasecmp(to, from, fl) && to[fl] == '/') return FLIPPY_RESULT_DENIED;
	if (v_is_virtual(from) || v_is_virtual(to)) return FLIPPY_RESULT_WRITE_PROTECTED;
	if (devices[d1].kind == DEV_GBA || devices[d2].kind == DEV_GBA) return FLIPPY_RESULT_DENIED;
	if (d1 == d2 && devices[d1].kind == DEV_MEMCARD) return FLIPPY_RESULT_DENIED;
	if (devices[d2].kind == DEV_MEMCARD) return FLIPPY_RESULT_DENIED;       /* a save is never replaced by a rename */
	if (d1 == d2 && devices[d1].kind == DEV_DVD) return FLIPPY_RESULT_WRITE_PROTECTED;
	return 0;
}

/* A rename that replaces a file (SMB): everything is checked first, and the file at the target is put aside, not deleted, until the
 * rename has worked (a refused rename used to leave the target gone, and a target that is only another name of the source
 * (8.3 name) would have deleted the source). */
static int do_rename_replace(session *s, const char *from, const char *to)
{
	if (!strcasecmp(from, to) || !v_exists(to)) return do_rename(s, from, to);
	int r = rename_refusal(from, to);
	if (r) return r;
	char tr[PATH_MAX_LEN];
	int td = split_path(to, tr);
	if (td < 0 || devices[td].kind > DEV_FAT || v_isdir(to)) return FLIPPY_RESULT_EXIST;
	const char *base = strrchr(to, '/');
	if (base && strchr(base, '~')) return FLIPPY_RESULT_EXIST;              /* it may be the short name of the source itself: not touched */
	char aside[PATH_MAX_LEN];                                               /* split_path copies its device path into PATH_MAX_LEN */
	if (snprintf(aside, sizeof(aside), "%s.gcremote-replaced", to) >= (int)sizeof(aside)) return FLIPPY_RESULT_INVALID_NAME;
	if (v_exists(aside)) v_delete(aside);                                   /* what an earlier failure left */
	if ((r = path_rename_same_dev(to, aside))) return r;
	if ((r = do_rename(s, from, to))) { path_rename_same_dev(aside, to); return r; }
	v_delete(aside);
	return 0;
}

/* ---------- socket helpers ---------- */

/* sent (may be NULL) gets the bytes the network took, also when the send fails part way through */
static int send_all_n(s32 sock, const void *data, int len, int *sent)
{
	const u8 *p = data;
	if (sent) *sent = 0;
	while (len > 0) {
		int n = net_send(sock, p, len > 32768 ? 32768 : len, 0);
		if (!n) return -EPIPE;
#ifdef GCREMOTE_HOST
		if (n < 0) return -errno;
#else
		if (n < 0) return n;
#endif
		net_count_tx((unsigned)n);
		p += n;
		len -= n;
		if (sent) *sent += n;
	}
	return 0;
}

static int send_all(s32 sock, const void *data, int len)
{
	return send_all_n(sock, data, len, NULL);
}

static void term_line(struct term *t, const char *text, int failure);

static void reply(session *s, const char *fmt, ...)
{
	char buf[512];
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(buf, sizeof(buf) - 2, fmt, ap);
	va_end(ap);
	if (n < 0) return;
	if (s->t) {                                   /* shell: the text without the FTP reply code */
		const char *p = buf;
		int failure = 0;
		if (n >= 4 && isdigit((unsigned char)p[0]) && isdigit((unsigned char)p[1]) && isdigit((unsigned char)p[2]) && (p[3] == ' ' || p[3] == '-')) {
			failure = p[0] == '4' || p[0] == '5';
			p += 4;
		}
		if (*p == ' ') p++;
		term_line(s->t, p, failure);
		return;
	}
	if (n > (int)sizeof(buf) - 3) n = sizeof(buf) - 3;
	buf[n++] = '\r';
	buf[n++] = '\n';
	send_all(s->ctrl, buf, n);
}

/* Waits for the next command line. Looks up once a second so a session can be
 * asked to leave (kick) or the whole program can stop (quitting). */
static int read_cmd(session *s, char *out, int max)
{
	for (;;) {
		char *nl = memchr(s->rbuf, '\n', s->rlen);
		if (nl) {
			int n = nl - s->rbuf;
			int c = n;
			if (c > 0 && s->rbuf[c - 1] == '\r') c--;
			if (c > max - 1) c = max - 1;
			memcpy(out, s->rbuf, c);
			out[c] = 0;
			memmove(s->rbuf, nl + 1, s->rlen - (n + 1));
			s->rlen -= n + 1;
			return 1;
		}
		if (s->rlen >= (int)sizeof(s->rbuf) - 1) s->rlen = 0;
		for (;;) {
			if (quitting || s->kick || s->ctrl_eof) return 0;
			fd_set rf;
			FD_ZERO(&rf);
			FD_SET(s->ctrl, &rf);
			struct timeval tv = {1, 0};
			if (net_select(s->ctrl + 1, &rf, NULL, NULL, &tv) > 0) break;
		}
		int r = net_recv(s->ctrl, s->rbuf + s->rlen, sizeof(s->rbuf) - 1 - s->rlen, 0);
		if (r <= 0) return 0;
		net_count_rx((unsigned)r);
		s->rlen += r;
	}
}

/* Drain input before closing: closing with unread input sends a reset, which makes the peer
 * drop data it already received. libogc2 has no real half-close (net_shutdown is net_close). */
static void close_gently(s32 sock)
{
	u64 t0 = gettime();
	u8 junk[512];
	while (diff_msec(t0, gettime()) < (quitting ? 300 : 2000)) {
		fd_set rf;
		FD_ZERO(&rf);
		FD_SET(sock, &rf);
		struct timeval tv = { 0, 200000 };
		if (net_select(sock + 1, &rf, NULL, NULL, &tv) <= 0) break;
		if (net_recv(sock, junk, sizeof(junk), 0) <= 0) break;
	}
	net_close(sock);
}

/* After net_recv gave 0: was it the end of the data, or was the connection reset or aborted? libogc2's net_recv gives 0
 * for both (netconn_recv returns no buffer); lwIP keeps the reason in the connection, and SO_ERROR reads it (0 after a
 * normal end). A failed look counts as a broken connection. */
static int conn_broken(s32 sock)
{
	u32 e = 0;
	socklen_t l = sizeof(e);
	return net_getsockopt(sock, SOL_SOCKET, SO_ERROR, &e, &l) != 0 || e != 0;
}

static void close_pasv(session *s)
{
	if (s->pasv >= 0) net_close(s->pasv);
	s->pasv = -1;
}

static int open_pasv(session *s, u16 *port_out)
{
	close_pasv(s);
	for (int tries = 0; tries < PASV_RANGE; tries++) {
		LWP_MutexLock(sess_lock);
		u16 port = PASV_BASE + ((pasv_next++ * 37u + (u32)gettime()) % PASV_RANGE);     /* not the next port in line: a second client cannot guess it */
		LWP_MutexUnlock(sess_lock);
		s32 sock = net_socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
		if (sock < 0) return -1;
		struct sockaddr_in a;
		memset(&a, 0, sizeof(a));
		a.sin_family = AF_INET;
		a.sin_port = htons(port);
		a.sin_addr.s_addr = INADDR_ANY;
		if (net_bind(sock, (struct sockaddr *)&a, sizeof(a)) == 0 && net_listen(sock, 1) == 0) {
			s->pasv = sock;
			*port_out = port;
			return 0;
		}
		net_close(sock);
	}
	return -1;
}

/* The data connection of a passive transfer: only the client that is logged in on the control connection (its address) is let in
 * (a stranger who got to the port first used to be handed the transfer), for ms milliseconds in all. keep: when nobody came
 * the port stays open for a later call. */
static s32 accept_data_ms(session *s, s32 ms, int keep)
{
	if (s->pasv < 0) return -1;
	u64 t0 = gettime();
	for (;;) {
		s32 left = ms - (s32)diff_msec(t0, gettime());
		if (left <= 0) break;
		fd_set rf;
		FD_ZERO(&rf);
		FD_SET(s->pasv, &rf);
		struct timeval tv = { left / 1000, (left % 1000) * 1000 };
		if (net_select(s->pasv + 1, &rf, NULL, NULL, &tv) <= 0) break;
		struct sockaddr_in c;
		u32 clen = sizeof(c);
		s32 d = net_accept(s->pasv, (struct sockaddr *)&c, &clen);
		if (d < 0) break;
		char ip[20];
		inet_ntoa_r(c.sin_addr, ip, sizeof(ip));
		if (!strcmp(ip, s->peer)) { close_pasv(s); return d; }
		net_close(d);
		log_c_warn(s, "refused a data connection from %s, it is not this client", ip);
	}
	if (!keep) close_pasv(s);
	return -1;
}

static s32 accept_data(session *s) { return accept_data_ms(s, 15000, 0); }

static int join_path(const char *cwd, const char *arg, char *out)
{
	char tmp[2 * PATH_MAX_LEN + 2];
	char *parts[64];
	int np = 0;
	char *save = NULL;

	if (!arg || !*arg) snprintf(tmp, sizeof(tmp), "%s", cwd);
	else if (arg[0] == '/') snprintf(tmp, sizeof(tmp), "%s", arg);
	else snprintf(tmp, sizeof(tmp), "%s/%s", cwd, arg);

	for (char *t = strtok_r(tmp, "/", &save); t; t = strtok_r(NULL, "/", &save)) {
		if (!strcmp(t, ".")) continue;
		if (!strcmp(t, "..")) { if (np) np--; continue; }
		if (np < 64) parts[np++] = t;
	}
	if (!np) { strcpy(out, "/"); return 0; }
	int len = 0;
	out[0] = 0;
	for (int i = 0; i < np; i++) {
		int pl = strlen(parts[i]);
		if (len + 1 + pl >= PATH_MAX_LEN) return -1;
		out[len++] = '/';
		memcpy(out + len, parts[i], pl);
		len += pl;
		out[len] = 0;
	}
	return 0;
}

/* ---------- LIST / NLST ---------- */

static void cmd_list(session *s, const char *arg, int names_only)
{
	char path[PATH_MAX_LEN];
	int all = 0;
	while (arg && *arg == '-') {           /* skip ls-style flags such as "-la"; -a shows hidden names */
		while (*arg && *arg != ' ') { if (*arg == 'a') all = 1; arg++; }
		while (*arg == ' ') arg++;
	}
	if (join_path(s->cwd, arg, path) < 0 || !v_isdir(path)) {
		reply(s, "550 No such directory");
		close_pasv(s);
		return;
	}
	dirlist dl = {0};
	int r = v_listdir(path, &dl);
	if (r) {
		free(dl.e);
		close_pasv(s);
		if (r < 0) reply(s, "451 Out of memory");
		else reply(s, "550 Cannot read folder: %s", reason_text(r));
		return;
	}
	if (!all) dirlist_drop_hidden(&dl);
	reply(s, "150 Opening data connection");
	s32 d = accept_data(s);
	if (d < 0) { free(dl.e); reply(s, "425 No data connection"); return; }

	int fail = 0;
	for (int i = 0; !fail && i < dl.n; i++) {
		fentry *e = &dl.e[i];
		char line[PATH_MAX_LEN + 96];
		int n;
		if (names_only) n = snprintf(line, sizeof(line), "%s\r\n", e->name);
		else n = snprintf(line, sizeof(line), "%s 1 gc gc %llu %s %2d %5d %s\r\n",
		                  e->isdir ? "drwxrwxrwx" : "-rw-rw-rw-",
		                  e->isdir ? 0ULL : (unsigned long long)e->size,
		                  months[e->mon - 1], e->day, e->year, e->name);
		if (n >= (int)sizeof(line)) n = sizeof(line) - 1;
		if (n > 0 && send_all(d, line, n) < 0) fail = 1;
	}
	free(dl.e);
	net_close(d);
	reply(s, fail ? "426 Transfer aborted" : "226 Transfer complete");
}

/* ---------- RETR / STOR / APPE ---------- */

/* One table of reasons for every protocol (FTP, SFTP, SCP, SMB, the shell, the log): lower case, no ending period, one clause. A sender that starts a sentence with it puts a
 * capital on the first letter (refusal_text does, the shell prints it as it is). */
static const char *reason_text(int r)
{
	static char buf[64];
	switch (r) {
	case FLIPPY_RESULT_DISK_ERR: return "device error";
	case FLIPPY_RESULT_NOT_READY: return "device not ready";
	case FLIPPY_RESULT_NO_FILE: return "no such file";
	case FLIPPY_RESULT_NO_PATH: return "no such folder";
	case FLIPPY_RESULT_INVALID_NAME: return "invalid name";
	case FLIPPY_RESULT_DENIED: return "not allowed";
	case FLIPPY_RESULT_EXIST: return "already exists";
	case FLIPPY_RESULT_NOT_ENOUGH_CORE: return "out of memory";
	case FLIPPY_RESULT_TOO_MANY_OPEN_FILES: return "too many open files";
	case FLIPPY_RESULT_LOCKED: return "busy";
	case BIG_RESULT_4GIB: return "files over 4 GiB are not supported";
	case STAGE_RESULT_OFF: return "copies from the disc to the FlippyDrive go through an SD card, and the setting Where disc copies wait is Off";
	case STAGE_RESULT_ROOM: return stage_why;
	case STAGE_RESULT_BUSY: return "another copy from the disc to the FlippyDrive is running, try again when it is done";
	case MC_RESULT_NO_BACKUP: return home_dev() < 0 ? "no writable device for the backup, so nothing was changed" :
	                                                bk_busy_why ? "the FlippyDrive is busy reading the disc and no SD card has room for the backup, so nothing was changed" :
	                                                "could not make a backup of the old save, so nothing was changed";
	case GBA_RESULT_INUSE: return "another transfer is changing this save, try again when it is done";
	case GBA_RESULT_BUSY: return "the cartridge is being read, try again when that is done";
	case GBA_RESULT_SIZE: return "wrong size: a save must be exactly as big as the cartridge's save";
	case GBA_RESULT_STAGE: return "could not keep the new save on an SD card";
	case GBA_RESULT_LINK: return gba_gbp ? "the " LW_GBP " did not answer" : "the " LW_LINK " did not answer";
	case GBA_RESULT_TYPE: return "this " LW_GB_CART " type can only be read: its save sits behind special chip registers";
	case GBA_RESULT_VERIFY: return "the save did not read back right, so the old one was put back";
	case GBA_RESULT_WRITE: return "the save could not be written to the cartridge, the old one was put back and checked";
	case GBA_RESULT_HALF: return "the save could not be written and the old one could not be put back, the cartridge may hold a mix of old and new, the old save is in the " LW_BACKUPS;
	case GBA_RESULT_HALF_LOST: return "the save could not be written and the old one could not be put back, the cartridge may hold a mix of old and new, and no backup of the old save could be made";
	case SAVE_RESULT_STOPPING: return "gcremote is stopping or restarting, nothing was written";
	case COPY_RESULT_GONE: return "the client's connection closed, nothing was kept";
	}
	if (r >= 100) return strerror(r - 100);
	snprintf(buf, sizeof(buf), "error %d", r);
	return buf;
}

/* why a finished upload was not accepted (memory cards check the save when it is complete), lower case */
static const char *upload_reason(int r)
{
	const char *t;
	switch (r) {
	case FLIPPY_RESULT_INVALID_PARAMETER: t = "not a memory card save (.gci, .gcs, .sav) or memory card image (.raw)"; break;
	case FLIPPY_RESULT_DENIED: t = "not enough room on the " LW_MEMCARD; break;
	case MC_RESULT_NO_BACKUP: case GBA_RESULT_INUSE: case GBA_RESULT_BUSY: case GBA_RESULT_SIZE: case GBA_RESULT_LINK: case GBA_RESULT_TYPE: case GBA_RESULT_VERIFY:
	case GBA_RESULT_WRITE: case GBA_RESULT_HALF: case GBA_RESULT_HALF_LOST: case SAVE_RESULT_STOPPING: t = reason_text(r); break;
	default: t = "write error on the device";
	}
	return t;
}
/* the same as a sentence with a capital: for the client's reply */
static const char *refusal_text(char out[200], int r)
{
	snprintf(out, 200, "%s", upload_reason(r));
	if (out[0] >= 'a' && out[0] <= 'z') out[0] = (char)(out[0] - 32);
	return out;
}

static void transfer_done(session *s, int fail, const char *what, const char *verb, const char *path, u64 bytes, u64 t0, u32 card_ms)
{
	u32 ms = diff_msec(t0, gettime());
	char sz[24], tm[24], sp[24], cm[24];
	if (fail == 2) log_c_err(s, "%s %s failed: device error after %s", verb, path, fmt_size(sz, bytes));
	else if (fail) log_c(s, "%s %s cancelled by the client after %s", verb, path, fmt_size(sz, bytes));       /* the client dropped its data connection: its own doing, a plain line (no band, no blink, not counted) */
	if (fail == 2) reply(s, "451 %s error on the device", what);
	else if (fail) reply(s, "426 Transfer aborted");
	else {
		log_c(s, "%s %s (%s in %s, %s)", verb, path, fmt_size(sz, bytes), fmt_time(tm, ms), fmt_speed(sp, bytes, ms));
		reply(s, "226 Transfer complete: %s in %s (device %s), %s", fmt_size(sz, bytes), tm, fmt_time(cm, card_ms), sp);
	}
}

static void cmd_retr(session *s, const char *arg)
{
	char path[PATH_MAX_LEN];
	vfile vf;
	u64 off = s->rest;
	s->rest = 0;
	int r = join_path(s->cwd, arg, path) < 0 ? FLIPPY_RESULT_INVALID_NAME : v_open(path, &vf, s->fi, 0, 0);
	if (r) { reply(s, "550 Cannot open file: %s", reason_text(r)); close_pasv(s); return; }
	if (vf.size > BIG_LIMIT || off > BIG_LIMIT) { v_close(&vf); reply(s, "550 Cannot read file: %s", reason_text(BIG_RESULT_4GIB)); close_pasv(s); return; }

	{ char sz[24]; reply(s, "150 Sending %s (%s)", path, fmt_size(sz, vf.size)); }
	s32 d = accept_data(s);
	if (d < 0) { v_close(&vf); reply(s, "425 No data connection"); return; }

	int xf = xfer_begin();
	int fail = 0, cur = 0, pending = 0;
	u64 start = off, t0 = gettime();
	u32 partial = 0;                            /* bytes of the block that broke that the network did take */
	if (xf >= 0 && off < vf.size) atomic_store(&xfer_progress[xf], 1);
	u32 card_ms = 0, n = 0;                     /* card_ms: time spent waiting for the card */
	int read_ahead = 1;                         /* the next block is read while this one is sent, also on the FlippyDrive: its reads use the disc bus, not the network's */
	u8 *b[2] = { s->buf, s->buf2 };
	aio_req rq;
	if (off < vf.size) {
		n = (vf.size - off) > IO_SIZE ? IO_SIZE : (u32)(vf.size - off);
		aio_start(&rq, &vf, b[0], n, (u32)off, 0);
		pending = 1;
	}
	while (pending) {
		u64 c0 = gettime();
		int bad = aio_finish(&rq);
		card_ms += diff_msec(c0, gettime());
		pending = 0;
		if (bad) { fail = 2; break; }
		u32 got = n;
		u64 next = off + got;
		if (next < vf.size) {                       /* the next block comes while this one is sent */
			n = (vf.size - next) > IO_SIZE ? IO_SIZE : (u32)(vf.size - next);
			if (read_ahead) {
				aio_start(&rq, &vf, b[cur ^ 1], n, (u32)next, 0);
				pending = 1;
			}
		}
		int sent = 0;
		if (send_all_n(d, b[cur], (int)got, &sent) < 0) { partial = (u32)sent; fail = 1; break; }
		xfer_touch(xf);
		off = next;
		if (xf >= 0 && vf.size > start) atomic_store(&xfer_progress[xf], 1 + (int)((off - start) * 100 / (vf.size - start)));
		cur ^= 1;
	}
	if (pending) aio_finish(&rq);
	v_close(&vf);
	net_close(d);
	xfer_end(xf);
	transfer_done(s, fail, "Read", LV_DOWNLOAD, path, (off > start ? off - start : 0) + partial, t0, card_ms);
}

static void cmd_stor(session *s, const char *arg, int append)
{
	char path[PATH_MAX_LEN];
	vfile vf;
	u32 off = s->rest;
	s->rest = 0;
	int r = join_path(s->cwd, arg, path) < 0 ? FLIPPY_RESULT_INVALID_NAME : 0;
	if (!r && append) {                     /* APPE: continue at the current end of the file */
		s64 size = v_filesize(path);
		if (size > (s64)BIG_LIMIT) r = BIG_RESULT_4GIB;
		else off = size > 0 ? (u32)size : 0;
	}
	/* A whole file on an SD card or the FlippyDrive is written to <name>.gcremote-part next to it and only renamed over the
	 * target when all of it arrived: a dropped, idle or refused upload leaves the old file as it was. REST and APPE write into
	 * the file itself. Memory cards and cartridges have their own buffered upload. */
	char part[PATH_MAX_LEN];
	int part_slot = -1;
	if (!r && !append && !off) {
		char rest2[PATH_MAX_LEN];
		ST_LOCK();
		int dv = split_path(path, rest2);
		const char *leaf = strrchr(path, '/');
		if (dv >= 0 && (devices[dv].kind == DEV_FLIPPY || devices[dv].kind == DEV_FAT) && strcmp(rest2, "/") && !v_is_virtual(path) && !x_isdir(path)
		    && snprintf(part, sizeof(part), "%s" PART_SUFFIX, path) < (int)sizeof(part) && leaf && strlen(leaf + 1) + sizeof(PART_SUFFIX) - 1 <= 255) {
			if (part_is_busy(part)) r = FLIPPY_RESULT_LOCKED;              /* the same file is being uploaded by another client */
			else for (int i = 0; i < PART_SLOTS && part_slot < 0; i++)
				if (!part_busy[i][0]) { part_slot = i; snprintf(part_busy[i], sizeof(part_busy[i]), "%s", part); }
		}
		ST_UNLOCK();
	}
	if (!r) r = part_slot >= 0 ? v_open_staging(part, &vf, s->fi, 0) : v_open(path, &vf, s->fi, 1, off);
	int staged = !r && vf.staged;                /* on the FlippyDrive while the disc is read: the part file is kept on an SD card */
	if (staged) stage_join(part);
	if (r) {
		if (part_slot >= 0) { ST_LOCK(); part_busy[part_slot][0] = 0; ST_UNLOCK(); }
		if (r == GBA_RESULT_INUSE) { char rb[200]; reply(s, "550 %s", refusal_text(rb, r)); } else reply(s, "550 Cannot create file: %s", reason_text(r));
		close_pasv(s);
		return;
	}

	reply(s, "150 Ready to receive %s", path);
	s32 d = accept_data(s);
	if (d < 0) {
		v_close(&vf);
		if (staged) stage_end(part, 0, 0);
		else if (part_slot >= 0) v_delete(part);
		if (part_slot >= 0) { ST_LOCK(); part_busy[part_slot][0] = 0; ST_UNLOCK(); }
		reply(s, "425 No data connection");
		return;
	}

	int xf = xfer_begin();
	int fail = 0, cur = 0, pending = 0;
	u32 fill = 0, start = off, card_ms = 0, done_to = off;
	int too_big = 0;
	u64 t0 = gettime(), c0;
	u8 *b[2] = { s->buf, s->buf2 };
	aio_req rq;
	for (;;) {
		fd_set rf;                                  /* a client that went quiet in the middle of an upload does not hold the file, the device and the session for ever */
		FD_ZERO(&rf);
		FD_SET(d, &rf);
		struct timeval idle = { UPLOAD_IDLE_S, 0 };
		if (net_select(d + 1, &rf, NULL, NULL, &idle) <= 0) { fail = 1; break; }
		int n = net_recv(d, b[cur] + fill, IO_SIZE - fill, 0);
		if (n < 0) { fail = 1; break; }
		if (n == 0) {                               /* a reset reads as 0 too: only a normal end of the data completes the upload */
			if (conn_broken(d)) fail = 1;
			break;
		}
		net_count_rx((unsigned)n);
		xfer_touch(xf);
		fill += n;
		if ((u64)off + fill > BIG_LIMIT) { too_big = fail = 2; break; }   /* the offsets are 32 bit: never wrap round */
		if (fill == IO_SIZE) {                      /* written while the next block arrives */
			if (pending) {
				c0 = gettime();
				int bad = aio_finish(&rq);
				card_ms += diff_msec(c0, gettime());
				pending = 0;
				if (bad) { fail = 2; break; }
				done_to = off;
			}
			aio_start(&rq, &vf, b[cur], fill, off, 1);
			pending = 1;
			off += fill;
			fill = 0;
			cur ^= 1;
		}
	}
	if (pending) {
		c0 = gettime();
		if (aio_finish(&rq)) fail = 2;
		else done_to = off;
		card_ms += diff_msec(c0, gettime());
	}
	off = done_to;
	if (!fail && fill) {
		c0 = gettime();
		if (v_write(&vf, b[cur], fill, off)) fail = 2;
		else off += fill;
		card_ms += diff_msec(c0, gettime());
	}
	c0 = gettime();
	if (fail && whole_save_upload(&vf)) vf.virtual_failed = 1;
	int cr = v_close(&vf), pr = 0;
	if (staged) {                                  /* the temp file takes the target's name and is moved to the FlippyDrive later (stage_tick) */
		int ok = !fail && !cr;
		if (ok) stage_rename(part, path);
		stage_end(ok ? path : part, ok, 0);
	} else if (part_slot >= 0 && (fail || cr || (pr = path_replace_same_dev(part, path)))) v_delete(part);    /* the old file stays as it was */
	if (part_slot >= 0) {
		ST_LOCK();
		part_busy[part_slot][0] = 0;
		ST_UNLOCK();
	}
	card_ms += diff_msec(c0, gettime());
	net_close(d);
	xfer_end(xf);
	if (pr) { log_c_err(s, "%s %s failed: the new file could not take the old one's place (%s)", LV_UPLOAD, path, reason_text(pr)); reply(s, "451 Could not replace the file: %s", reason_text(pr)); return; }
	if (cr > 0 && !fail) { char rb[200]; log_c(s, "%s %s failed: %s", LV_UPLOAD, path, upload_reason(cr)); reply(s, "550 %s", refusal_text(rb, cr)); return; }
	if (cr && !fail) fail = 2;
	if (too_big) log_c_err(s, "%s %s failed: %s", LV_UPLOAD, path, reason_text(BIG_RESULT_4GIB));
	transfer_done(s, fail, "Write", LV_UPLOAD, path, off - start, t0, card_ms);
}

/* ---------- SITE ---------- */

static void site_log(session *s)
{
	char *copy = malloc(LOG_SIZE + 1);
	if (!copy) { reply(s, "451 Out of memory"); return; }
	LWP_MutexLock(log_lock);
	u32 n = log_fill, start = (log_pos + LOG_SIZE - log_fill) % LOG_SIZE;
	for (u32 i = 0; i < n; i++) copy[i] = logbuf[(start + i) % LOG_SIZE];
	LWP_MutexUnlock(log_lock);
	n = log_plain(copy, n);
	copy[n] = 0;

	/* multi-line reply: every log line is indented so it cannot look like a reply code */
	reply(s, "211-Log");
	char *p = copy;
	while (*p) {
		char *nl = strchr(p, '\n');
		int len = nl ? nl - p : (int)strlen(p);
		reply(s, " %.*s", len, p);
		p += len + (nl ? 1 : 0);
	}
	free(copy);
	reply(s, "211 End");
}

#ifndef GCREMOTE_HOST
/* Something on the digital AV port: its detect bit (VI DTV status, 0xCC00206E bit 0). libogc2's VIDEO_HaveComponentCable
 * also counts the 54 MHz clock that a progressive mode selects by itself, so in 480p it never read "free" again and auto
 * did not switch back to 240p when the cable was taken out (seen on a console). */
static int digital_port_used(void) { return *(vu16 *)0xCC00206E & 1; }
#endif

static void site_info(session *s)
{
	char cards[NDEV * 20 + 1] = "";                 /* a folder name is at most 18 characters (devnames.h), and a space */
	for (int k = 0, used = 0; k < NDEV; k++)
		if (devices[dev_order[k]].mounted && used < (int)sizeof(cards)) used += snprintf(cards + used, sizeof(cards) - used, " %s", devices[dev_order[k]].folder);
	int n = 0;
	for (int i = 0; i < MAX_SESSIONS; i++) n += sessions[i].active;
	reply(s, "211-gcremote v%s%s (%s)", VERSION, BUILD_MARK, GIT_HASH);
	reply(s, " build " BUILD);
	reply(s, " ip %s", localip);
	reply(s, " uptime %u s", now_ms() / 1000);
	reply(s, " devices%s", cards);
	if (devices[0].mounted && devices[DVD_DEV].mounted) reply(s, " disc bus %s", disc_has_bus() ? DEVN_DISC : DEVN_FLIPPY);
#ifndef GCREMOTE_HOST
	reply(s, " video %s, digital AV port %s", video_name(), digital_port_used() ? "in use" : "free");
#endif
	if (home_dev() >= 0) reply(s, " data %s:/%s", conf_card, conf_dir);
	else reply(s, " data none");
	reply(s, " started from %s", launch_text);
	reply(s, " ssh %s", ssh_ready > 0 ? ssh_fingerprint : "off");
	if (update_offer[0]) reply(s, " update %s is available (this is v%s%s)", update_offer, VERSION, BUILD_MARK);
	reply(s, " sessions %d of %d, you are %d", n, MAX_SESSIONS, s->id);
	{ char sz[24]; reply(s, " free memory %s", fmt_size(sz, (u32)SYS_GetArena1Size())); }
	if (flippy_zero_fixes) reply(s, " flippy bytes read again %u", flippy_zero_fixes);
	reply(s, "211 End");
}

/* Reads a DOL from a card into memory and hands it to the main thread to start. */
/* Reads and checks a DOL and asks the main thread to start it. NULL when that is under way,
 * else why not. */
static const char *start_dol(const char *path, flippyfileinfo *fi, u32 *len_out, const exit_force *ef)
{
	static char why[96];
	vfile vf;
	if (pending_action) return "already stopping or restarting";
	if (ef && ef->on && !strncasecmp(path, "/" DEVN_FLIPPY "/", sizeof("/" DEVN_FLIPPY "/") - 1)) {
		ST_LOCK(); di_to_flippy(); ST_UNLOCK();   /* a forced launch may cut off an active disc read */
	}
	int r = v_open(path, &vf, fi, 0, 0);
	if (r) { snprintf(why, sizeof(why), "cannot open %s: %s", path, reason_text(r)); return why; }
	if (vf.size < 256 || vf.size > MAX_DOL_SIZE) {
		v_close(&vf);
		snprintf(why, sizeof(why), "not a DOL file (size %llu)", (unsigned long long)vf.size);
		return why;
	}
	u32 len = (u32)vf.size;
	u8 *img = memalign(32, (len + IO_SIZE) & ~(IO_SIZE - 1));
	if (!img) { v_close(&vf); return "out of memory"; }
	for (u32 off = 0; !r && off < len; off += IO_SIZE)
		if (v_read(&vf, img + off, (len - off) > IO_SIZE ? IO_SIZE : len - off, off)) r = 1;
	v_close(&vf);
	if (r) { free(img); return "read error on the device"; }
	const char *bad = dol_check(img, len);
	if (bad) { free(img); snprintf(why, sizeof(why), "cannot start it: %s", bad); return why; }
	if (!request_action_f(ACT_RUN, img, len, path, ef)) { free(img); return "already stopping or restarting"; }
	*len_out = len;
	return NULL;
}

/* gcremote's own file, from the name it was started with ("sdb:/apps/gcremote/default.dol"). Only a name that points into a
 * mounted device counts: a console started by a loader that gives none does not know its file, and gcremote never guesses
 * (it could replace or start another program, a Swiss boot.dol for instance). */
static int own_path(char *out)
{
	const char *c = strchr(launch_path, ':');
	if (launch_dev >= 0 && c && c[1] && devices[launch_dev].mounted)
		return snprintf(out, PATH_MAX_LEN, "/%s%s%s", devices[launch_dev].folder, c[1] == '/' ? "" : "/", c + 1) < PATH_MAX_LEN ? 0 : -1;
	return -1;
}

/* starts gcremote again, so changed settings take effect */
/* "FORCE" as the last word of a command (any case): removed from s, 1 when it was there */
static int strip_force(char *s)
{
	size_t l = strlen(s);
	while (l && s[l - 1] == ' ') s[--l] = 0;
	if (l >= 5 && !strcasecmp(s + l - 5, "force") && (l == 5 || s[l - 6] == ' ')) {
		s[l - 5] = 0;
		l -= 5;
		while (l && s[l - 1] == ' ') s[--l] = 0;
		return 1;
	}
	return 0;
}

/* The remote ways out (SITE EXIT, REBOOT, RESTART, RUN and the shell's stop, reboot, restart, run) are refused while a transfer or a save write runs, unless the command
 * ends in FORCE (PLAN-crt-video.md 5.9 part 9). Returns 1 = refused: msg holds the reply text, nothing was changed. 0 = go ahead: with FORCE and something running, note holds
 * " (FORCE: 2 transfers and 1 save write are cut)" and `ef` says so: the caller hands it to the action (request_action_f, start_dol, restart_self), which sets leave_force and
 * logs the warning only once the action is accepted. `upper`: FORCE in capitals (FTP). */
static int exit_gate(const char *peer, const char *cmd, int force, int upper, char *msg, size_t n, char *note, size_t nn, exit_force *ef)
{
	char busy[96];
	note[0] = 0;
	ef->on = 0; ef->warn[0] = 0;
	tv_busy_text(busy, sizeof(busy), xfers_active(), saves_writing);
	if (!busy[0]) return 0;
	if (!force) {
		snprintf(msg, n, "busy: %s; add %s to do it anyway (%s %s)", busy, upper ? "FORCE" : "force", cmd, upper ? "FORCE" : "force");
		log_info(LS_GCREMOTE, "exit request from %s not done: %s", peer, busy);
		return 1;
	}
	char cut[96], was[96];
	snprintf(cut, sizeof(cut), "%s", busy);
	snprintf(was, sizeof(was), "%s", busy);
	char *p = strstr(cut, " is running");
	if (p) strcpy(p, " is cut");
	else if ((p = strstr(cut, " are running"))) strcpy(p, " are cut");
	p = strstr(was, " is running");
	if (p) strcpy(p, " was running");
	else if ((p = strstr(was, " are running"))) strcpy(p, " were running");
	snprintf(note, nn, " (FORCE: %s)", cut);
	snprintf(ef->warn, sizeof(ef->warn), "left on purpose by a FORCE command from %s while %s", peer, was);
	ef->on = 1;
	return 0;
}

static const char *restart_self(flippyfileinfo *fi, const exit_force *ef)
{
	char path[PATH_MAX_LEN];
	u32 len;
	if (own_path(path)) return "gcremote does not know which file it was started from: start it again by hand";
	return start_dol(path, fi, &len, ef);
}

static void site_run(session *s, const char *arg, const exit_force *ef)
{
	char path[PATH_MAX_LEN];
	u32 len = 0;
	if (!*arg || join_path(s->cwd, arg, path) < 0) { reply(s, "550 Cannot open file"); return; }
	const char *why = start_dol(path, s->fi, &len, ef);
	if (why) { reply(s, "%s %s", strstr(why, "already") ? "450" : "550", why); return; }
	{ char sz[24]; reply(s, "200 Starting %s (%s). This connection will close.", path, fmt_size(sz, len)); }
}


/* SITE DEVICES (and the shell's devices): what each device answers, for finding out why one is not mounted. */
static void site_devices(session *s)
{
	reply(s, "211-Devices");
#ifdef GCREMOTE_HOST
	reply(s, " %s: %s", devices[0].folder, devices[0].mounted ? "mounted" : "not found");
#else
	static u8 sec[512] ATTRIBUTE_ALIGN(32);
	for (int k = 0; k < NDEV; k++) {
		int i = dev_order[k];
		if (devices[i].kind == DEV_FLIPPY) { reply(s, " %s: %s", devices[i].folder, devices[i].mounted ? "mounted" : "not found"); continue; }
		if (devices[i].kind == DEV_DVD) {
			reply(s, " %s (%s): %s", devices[i].folder, devices[i].label, !devices[i].mounted ? "not found" :
			      !disc_free() ? "busy" : dvd_media == DVD_MEDIA_EMPTY ? "no disc" : dvd_state);
			continue;
		}
		if (devices[i].kind == DEV_GBA) {
			gba_info_t g;
			gba_snapshot(&g);
			if (devices[i].mounted && g.cart) reply(s, " %s (%s): connected, %s %s", devices[i].folder, devices[i].label, cart_kind(g.hdr, g.gb), g.name);
			else reply(s, " %s (%s): %s", devices[i].folder, devices[i].label, devices[i].mounted ? "connected" : "not found");
			continue;
		}
		if (devices[i].kind == DEV_MEMCARD) {
			reply(s, " %s (%s): %s", devices[i].folder, devices[i].label, devices[i].mounted ? "mounted" :
			      probe_block(i) ? probe_block(i) : "not found");
			continue;
		}
		if (!devices[i].mounted && probe_block(i)) { reply(s, " %s (%s): %s", devices[i].folder, devices[i].label, probe_block(i)); continue; }
		if (dev_dead[i]) { reply(s, " %s (%s): not looked at, it did not answer when gcremote started", devices[i].folder, devices[i].label); continue; }
		ST_LOCK();
		DISC_INTERFACE *io = devices[i].iface();
		int mounted = devices[i].mounted;
		int up = 0, ins = 0, rd = 0;
		u32 nsec = 0, bps = 0;
		if (io) {
			up = mounted && i == 6 ? 1 : io->startup(io);     /* GC Loader startup resets the drive */
			ins = up && io->isInserted(io);
			nsec = io->numberOfSectors;
			bps = io->bytesPerSector;
			if (ins) {
				memset(sec, 0, sizeof(sec));
				DCInvalidateRange(sec, 512);
				rd = io->readSectors(io, 0, 1, sec);
			}
		}
		ST_UNLOCK();
		{ char sz[24]; reply(s, " %s (%s): %s, startup %s, inserted %s, %u sectors, sector size %u, %s",
		      devices[i].folder, devices[i].label, mounted ? "mounted" : "not mounted",
		      up ? "ok" : "failed", ins ? "yes" : "no", nsec, bps, fmt_size(sz, (u64)nsec * (bps ? bps : 512))); }
		if (!ins) continue;
		if (!rd) { reply(s, "   reading sector 0 failed"); continue; }
		reply(s, "   sector 0: signature %02X%02X, jump %02X %02X %02X, OEM '%.8s', fs16 '%.8s', fs32 '%.8s'",
		      sec[510], sec[511], sec[0], sec[1], sec[2], (char *)sec + 3, (char *)sec + 0x36, (char *)sec + 0x52);
		u32 first_start = 0;
		for (int p = 0; p < 4; p++) {
			u8 *e = sec + 446 + 16 * p;
			u32 start = e[8] | e[9] << 8 | e[10] << 16 | (u32)e[11] << 24;
			u32 size  = e[12] | e[13] << 8 | e[14] << 16 | (u32)e[15] << 24;
			if (e[4] || start || size)
				reply(s, "   partition %d: type %02X, boot flag %02X, start %u, %u sectors", p + 1, e[4], e[0], start, size);
			if (!first_start && e[4]) first_start = start;
		}
		if (first_start && first_start < nsec) {
			ST_LOCK();
			memset(sec, 0, sizeof(sec));
			DCInvalidateRange(sec, 512);
			rd = io->readSectors(io, first_start, 1, sec);
			ST_UNLOCK();
			if (!rd) reply(s, "   reading sector %u failed", first_start);
			else {
				reply(s, "   sector %u: signature %02X%02X, jump %02X %02X %02X, OEM '%.8s', label '%.11s', fs '%.8s'",
				      first_start, sec[510], sec[511], sec[0], sec[1], sec[2], (char *)sec + 3, (char *)sec + 0x2B, (char *)sec + 0x36);
				reply(s, "   bytes/sector %u, sectors/cluster %u, reserved %u, FATs %u, root entries %u, total16 %u, sectors/FAT %u, total32 %u",
				      sec[11] | sec[12] << 8, sec[13], sec[14] | sec[15] << 8, sec[16], sec[17] | sec[18] << 8,
				      sec[19] | sec[20] << 8, sec[22] | sec[23] << 8,
				      sec[32] | sec[33] << 8 | sec[34] << 16 | (u32)sec[35] << 24);
			}
		}
		if (!mounted) {
			static u8 big[64 * 512] ATTRIBUTE_ALIGN(32);
			int ok_at[6], m;
			ST_LOCK();
			for (int n = 2, k = 0; n <= 64; n *= 2, k++) {
				DCInvalidateRange(big, n * 512);
				ok_at[k] = io->readSectors(io, first_start ? first_start : 0, n, big);
			}
			m = fat_try_mount(i);
			if (m) devices[i].mounted = 1;
			ST_UNLOCK();                                 /* the answers go out after the lock is given back: a client that stops reading cannot hold the devices */
			for (int n = 2, k = 0; n <= 64; n *= 2, k++) reply(s, "   read %d sectors at once: %s", n, ok_at[k] ? "ok" : "failed");
			reply(s, "   mount attempt now: %s", m ? "worked, the device is available" : "failed");
		}
	}
#endif
	reply(s, "211 End");
}


/* ---------- formatting an SD slot ---------- */

#ifndef GCREMOTE_HOST
typedef struct { DISC_INTERFACE *io; u32 total; u32 last_pct; const char *folder; } fmt_ctx;
static int fmt_write(void *c, u32 sector, u32 count, const void *buf)
{
	fmt_ctx *f = c;
	return f->io->writeSectors(f->io, sector, count, buf);
}
static int fmt_flush(void *c) { fmt_ctx *f = c; return f->io->flush ? f->io->flush(f->io) : 1; }
static void fmt_progress(void *c, u32 sector)
{
	fmt_ctx *f = c;
	u32 pct = (u32)((u64)sector * 100 / f->total);
	if (pct >= f->last_pct + 10) { f->last_pct = pct - pct % 10; log_info(f->folder, "formatting, %u%%", f->last_pct); }
}
#endif

static void site_format(session *s, char *arg)
{
	char *a = arg, *b = strchr(arg, ' '), *c;
	if (b) { *b++ = 0; while (*b == ' ') b++; } else b = "";
	if ((c = strchr(b, ' '))) { *c++ = 0; while (*c == ' ') c++; } else c = "";
	int dev = -1;
	for (int i = 0; i < NDEV; i++) if (!strcasecmp(a, devices[i].folder)) dev = i;
	if (dev < 0) { reply(s, "501 Usage: SITE FORMAT <device> <device again> [fat32|exfat], e.g. " DEVN_SDCARD_B " " DEVN_SDCARD_B); return; }
	int exfat = !strcasecmp(c, "exfat");
	if (*c && !exfat && strcasecmp(c, "fat32")) { reply(s, "501 The file system is fat32 (the default) or exfat"); return; }
	if (devices[dev].kind == DEV_FLIPPY) { reply(s, "550 The FlippyDrive cannot be formatted from here"); return; }
	if (devices[dev].kind != DEV_FAT) { reply(s, "550 Only SD cards can be formatted (" DEVN_FORMAT_LIST ")"); return; }
	if (dev == launch_dev) { reply(s, "550 gcremote was started from this device (%s)", launch_text); return; }
	if (dev == data_dev) { reply(s, "550 %s holds gcremote's settings and backups", devices[dev].label); return; }
	if (dev_handles[dev] > 0) { reply(s, "550 %s is in use: a file on it is open", devices[dev].label); return; }
	if (strcmp(a, b)) { reply(s, "501 Type the slot name twice to confirm: SITE FORMAT %s %s", a, a); return; }
#ifdef GCREMOTE_HOST
	reply(s, "502 Not available in the test build");
#else
	ST_LOCK();
	DISC_INTERFACE *io = devices[dev].iface();
	if (devices[dev].mounted) { fat_unmount_all(dev); devices[dev].mounted = 0; }
	if (!io || !io->startup(io) || !io->isInserted(io)) {
		ST_UNLOCK();
		reply(s, "550 No SD card in %s", devices[dev].label);
		return;
	}
	u32 total = io->numberOfSectors;
	if (!total || total == ~0u) {
		devices[dev].mounted = fat_try_mount(dev);
		ST_UNLOCK();
		reply(s, "550 %s does not report its size, so it cannot be formatted here", devices[dev].label);
		return;
	}
	fmt_plan plan;
	const char *why = exfat ? exfat_plan(total, &plan) : fat32_plan(total, &plan);
	if (why) { devices[dev].mounted = fat_try_mount(dev); ST_UNLOCK(); reply(s, "550 %s", why); return; }
	const char *fsname = exfat ? "exFAT" : "FAT32";
	{ char sz[24], cl[24]; log_info(devices[dev].folder, "formatting %s as %s, %s clusters", fmt_size(sz, (u64)total * 512), fsname, fmt_size(cl, (u64)plan.sec_per_clus * 512)); };
	u8 *buf = memalign(32, 64 * 512);
	fmt_ctx ctx = { io, total, 0, devices[dev].folder };
	fmt_disk disk = { &ctx, fmt_write, fmt_flush, fmt_progress };
	int r = buf ? (exfat ? exfat_format : fat32_format)(&disk, total, "GAMECUBE", (u32)gettime(), buf, &why) : -1;
	free(buf);
	devices[dev].mounted = fat_try_mount(dev);
	int mounted = devices[dev].mounted;
	ST_UNLOCK();
	if (r) { log_err(devices[dev].folder, "format failed: %s", why ? why : "out of memory"); reply(s, "451 Format failed: %s", why ? why : "out of memory"); return; }
	(mounted ? log_info : log_warn)(devices[dev].folder, "formatted%s", mounted ? ", mounted again" : ", but it does not mount");
	{ char sz[24], cl[24]; reply(s, "200 %s formatted: %s, %s, %s clusters, label GAMECUBE%s", devices[dev].label, fsname, fmt_size(sz, (u64)total * 512),
	      fmt_size(cl, (u64)plan.sec_per_clus * 512), mounted ? "" : " (it did not mount afterwards)"); }
#endif
}

#include "shell_impl.h"
#include "ssh_impl.h"
#include "netextra_impl.h"
#include "https_impl.h"
#include "zip_impl.h"
#include "smb_impl.h"
#include "pcbackup_impl.h"
#include "gbp_impl.h"
#include "screenshot_impl.h"
#include "pad_impl.h"

static void cmd_site(session *s, char *arg)
{
	char *sub = arg;
	char *rest = strchr(arg, ' ');
	if (rest) { *rest++ = 0; while (*rest == ' ') rest++; }
	else rest = "";
	for (char *c = sub; *c; c++) *c = toupper((unsigned char)*c);

	if (!strcmp(sub, "LOG")) site_log(s);
	else if (!strcmp(sub, "INFO")) site_info(s);
	else if (!strcmp(sub, "RESCAN")) { v_rescan(); site_info(s); }
	else if (!strcmp(sub, "DEVICES")) site_devices(s);
	else if (!strcmp(sub, "FORMAT")) site_format(s, rest);
	else if (!strcmp(sub, "CPFR")) {
		char r2[PATH_MAX_LEN];
		if (join_path(s->cwd, rest, s->cpfr) == 0 && split_path(s->cpfr, r2) >= 0 && strcmp(r2, "/") && v_exists(s->cpfr))
			reply(s, "350 Ready for SITE CPTO");
		else { s->cpfr[0] = 0; reply(s, "550 No such file or folder"); }
	}
	else if (!strcmp(sub, "CPTO")) {
		char path[PATH_MAX_LEN];
		int r = (s->cpfr[0] && join_path(s->cwd, rest, path) == 0) ? do_copy(s, s->cpfr, path) : FLIPPY_RESULT_INVALID_NAME;
		s->cpfr[0] = 0;
		if (r == 0) reply(s, "250 Copied");
		else reply(s, "550 Copy failed: %s", reason_text(r));
	}
	else if (!strcmp(sub, "RUN")) {
		int force = strip_force(rest);
		char cmd[PATH_MAX_LEN + 16], msg[200], note[120];
		exit_force ef;
		snprintf(cmd, sizeof(cmd), "SITE RUN %s", rest);
		if (exit_gate(s->peer, cmd, force, 1, msg, sizeof(msg), note, sizeof(note), &ef)) reply(s, "450 %s", msg);
		else site_run(s, rest, &ef);
	}
	else if (!strcmp(sub, "PAD")) site_pad(s, rest);
	else if (!strcmp(sub, "SCREENSHOT")) {
		char shot[PATH_MAX_LEN];
		int mode = shot_mode(rest);
		const char *why = mode < 0 ? "usage: SITE SCREENSHOT [SMALL | TINY]" : screenshot(shot, sizeof(shot), mode);
		reply(s, why ? "550 %s" : "200 %s", why ? why : shot);
	}
	else if (!strcmp(sub, "RESTART") || !strcmp(sub, "EXIT") || !strcmp(sub, "REBOOT")) {
		int force = strip_force(rest);
		char cmd[24], msg[200], note[120];
		exit_force ef;
		snprintf(cmd, sizeof(cmd), "SITE %s", sub);
		if (exit_gate(s->peer, cmd, force, 1, msg, sizeof(msg), note, sizeof(note), &ef)) { reply(s, "450 %s", msg); return; }
		const char *wait = note[0] ? note : saves_writing ? " (after the save write that is running)" : "";
		if (!strcmp(sub, "RESTART")) {
			const char *why = restart_self(s->fi, &ef);
			reply(s, why ? "550 %s" : "200 Restarting gcremote%s. This connection will close.", why ? why : wait);
		}
		else if (!strcmp(sub, "EXIT")) {
			if (request_action_f(ACT_EXIT, NULL, 0, NULL, &ef)) reply(s, "200 Leaving gcremote%s. This connection will close.", wait);
			else reply(s, "450 Already stopping or restarting");
		}
		else {
			if (request_action_f(ACT_REBOOT, NULL, 0, NULL, &ef)) reply(s, "200 Resetting the console%s. This connection will close.", wait);
			else reply(s, "450 Already stopping or restarting");
		}
	}
	else if (!strcmp(sub, "HELP")) reply(s, "214 SITE LOG | INFO | DEVICES | RESCAN | CPFR <from> + CPTO <to> | FORMAT <device> <device> [EXFAT] | RUN <file.dol> [FORCE] | RESTART [FORCE] | SCREENSHOT [SMALL | TINY] | PAD <key>[:ms] ... | EXIT [FORCE] | REBOOT [FORCE]");
	else reply(s, "502 Unknown SITE command (try SITE HELP)");
}

/* ---------- one client ---------- */

static void handle_session(session *s)
{
	char line[PATH_MAX_LEN + 32];
	char path[PATH_MAX_LEN];

	reply(s, "220 gcremote v%s%s on GameCube", VERSION, BUILD_MARK);
	s->authed = 0;
	while (read_cmd(s, line, sizeof(line))) {
		char *st = line;                    /* clients send telnet control bytes before ABOR */
		while (*st && !isalpha((unsigned char)*st)) st++;
		if (st != line) memmove(line, st, strlen(st) + 1);
		char *arg = strchr(line, ' ');
		if (arg) { *arg++ = 0; while (*arg == ' ') arg++; }
		else arg = "";
		for (char *c = line; *c; c++) *c = toupper((unsigned char)*c);
		s->in_cmd = 1;

		if (!strcmp(line, "USER")) { s->authed = 0; reply(s, ssh_password[0] ? "331 Password please" : "331 Any password will do"); }
		else if (!strcmp(line, "PASS")) {
			s->authed = !ssh_password[0] || !strcmp(arg, ssh_password);
			if (s->authed) reply(s, "230 Logged in");
			else { log_c_warn(s, "wrong password from %s", s->peer); reply(s, "530 Wrong password"); }
		}
		else if (!strcmp(line, "SYST")) reply(s, "215 UNIX Type: L8");
		else if (!strcmp(line, "QUIT")) { reply(s, "221 Bye"); s->in_cmd = 0; close_pasv(s); return; }
		else if (!s->authed && ssh_password[0] && strcmp(line, "FEAT") && strcmp(line, "OPTS") && strcmp(line, "NOOP")) reply(s, "530 Log in first");
		else if (!strcmp(line, "FEAT")) {
			static const char feat[] = "211-Features:\r\n SIZE\r\n EPSV\r\n PASV\r\n REST STREAM\r\n APPE\r\n UTF8\r\n211 End\r\n";
			send_all(s->ctrl, feat, sizeof(feat) - 1);
		}
		else if (!strcmp(line, "OPTS") || !strcmp(line, "NOOP") || !strcmp(line, "MODE") || !strcmp(line, "STRU"))
			reply(s, "200 OK");
		else if (!strcmp(line, "TYPE")) reply(s, "200 Type set (always binary)");
		else if (!strcmp(line, "PWD") || !strcmp(line, "XPWD")) reply(s, "257 \"%s\"", s->cwd);
		else if (!strcmp(line, "CWD") || !strcmp(line, "XCWD") || !strcmp(line, "CDUP") || !strcmp(line, "XCUP")) {
			const char *a = (!strcmp(line, "CDUP") || !strcmp(line, "XCUP")) ? ".." : arg;
			if (join_path(s->cwd, a, path) == 0 && v_isdir(path)) {
				strcpy(s->cwd, path);
				reply(s, "250 Directory is now %s", s->cwd);
			} else reply(s, "550 No such directory");
		}
		else if (!strcmp(line, "PASV")) {
			u16 port;
			int a, b, c, d;
			if (open_pasv(s, &port) < 0 || sscanf(localip, "%d.%d.%d.%d", &a, &b, &c, &d) != 4)
				reply(s, "425 Cannot open passive port");
			else
				reply(s, "227 Entering Passive Mode (%d,%d,%d,%d,%d,%d)", a, b, c, d, port >> 8, port & 0xff);
		}
		else if (!strcmp(line, "EPSV")) {
			u16 port;
			if (open_pasv(s, &port) < 0) reply(s, "425 Cannot open passive port");
			else reply(s, "229 Entering Extended Passive Mode (|||%u|)", port);
		}
		else if (!strcmp(line, "PORT") || !strcmp(line, "EPRT")) reply(s, "502 Use passive mode");
		else if (!strcmp(line, "LIST")) cmd_list(s, arg, 0);
		else if (!strcmp(line, "NLST")) cmd_list(s, arg, 1);
		else if (!strcmp(line, "RETR")) cmd_retr(s, arg);
		else if (!strcmp(line, "STOR")) cmd_stor(s, arg, 0);
		else if (!strcmp(line, "APPE")) cmd_stor(s, arg, 1);
		else if (!strcmp(line, "ABOR")) reply(s, "226 Nothing to abort");
		else if (!strcmp(line, "ALLO")) reply(s, "202 Not needed");
		else if (!strcmp(line, "HELP")) reply(s, "214 gcremote: passive mode FTP, plus SITE HELP");
		else if (!strcmp(line, "SITE")) cmd_site(s, arg);
		else if (!strcmp(line, "REST")) {
			unsigned long long at = strtoull(arg, NULL, 10);
			if (at > BIG_LIMIT) reply(s, "501 %s", "Files over 4 GiB are not supported");
			else { s->rest = (u32)at; reply(s, "350 Restarting at %u", s->rest); }
		}
		else if (!strcmp(line, "SIZE")) {
			s64 size = join_path(s->cwd, arg, path) == 0 ? v_filesize(path) : -1;
			if (size >= 0) reply(s, "213 %llu", (unsigned long long)size);
			else reply(s, "550 No such file");
		}
		else if (!strcmp(line, "MKD") || !strcmp(line, "XMKD")) {
			int r = join_path(s->cwd, arg, path) == 0 ? v_mkdir(path) : FLIPPY_RESULT_INVALID_NAME;
			log_c_done(s, LV_MKDIR, r == FLIPPY_RESULT_INVALID_NAME ? arg : path, NULL, r);
			if (r == 0) reply(s, "257 \"%s\" created", path);
			else reply(s, "550 Cannot make folder: %s", reason_text(r));
		}
		else if (!strcmp(line, "DELE") || !strcmp(line, "RMD") || !strcmp(line, "XRMD")) {
			int r = join_path(s->cwd, arg, path) == 0 ? v_delete(path) : FLIPPY_RESULT_INVALID_NAME;
			log_c_done(s, LV_DELETE, r == FLIPPY_RESULT_INVALID_NAME ? arg : path, NULL, r);
			if (r == 0) reply(s, "250 Deleted");
			else if (r >= GBA_RESULT_INUSE && r <= SAVE_RESULT_STOPPING) { char rb[200]; reply(s, "550 %s", refusal_text(rb, r)); }   /* a save change that was refused or failed */
			else reply(s, "550 Delete failed: %s", reason_text(r));
		}
		else if (!strcmp(line, "RNFR")) {
			char rest[PATH_MAX_LEN];
			if (join_path(s->cwd, arg, s->rnfr) == 0 && split_path(s->rnfr, rest) >= 0 &&
			    strcmp(rest, "/") && v_exists(s->rnfr)) reply(s, "350 Ready for RNTO");
			else { s->rnfr[0] = 0; reply(s, "550 No such file or folder"); }
		}
		else if (!strcmp(line, "RNTO")) {
			int r = (s->rnfr[0] && join_path(s->cwd, arg, path) == 0) ? do_rename(s, s->rnfr, path) : FLIPPY_RESULT_INVALID_NAME;
			if (r != FLIPPY_RESULT_INVALID_NAME) log_c_done(s, LV_RENAME, s->rnfr, path, r);
			s->rnfr[0] = 0;
			if (r == 0) reply(s, "250 Renamed");
			else reply(s, "550 Rename failed: %s", reason_text(r));
		}
		else reply(s, "502 Command not implemented");

		s->last_cmd = now_ms();
		s->in_cmd = 0;
	}
	if (quitting) reply(s, "421 gcremote is stopping or restarting");
	else if (s->kick) reply(s, "421 Idle connection closed to make room for another client");
	close_pasv(s);
}

static void *session_thread(void *arg)
{
	session *s = arg;
	for (;;) {
		LWP_SemWait(s->wake);
		handle_session(s);
		net_close(s->ctrl);
		log_c(s, "%s disconnected", s->peer);
		LWP_MutexLock(sess_lock);
		s->active = 0;
		LWP_MutexUnlock(sess_lock);
	}
	return NULL;
}

/* sockets open now: listeners, the name service, sessions (FTP counts its data socket too) */
static int sockets_in_use(void)
{
	int n = cfg.ftp + cfg.ssh + cfg.smb + cfg.netbios + smb_conns + atomic_load(&bg_sockets);
	for (int i = 0; i < MAX_SESSIONS; i++) n += sessions[i].active ? 2 : 0;
	for (int i = 0; i < MAX_SSH; i++) n += sshs[i].active;
	return n;
}

static void *accept_thread(void *arg)
{
	s32 lsock = net_socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
	listener_keepalive(lsock);
	struct sockaddr_in a;
	memset(&a, 0, sizeof(a));
	a.sin_family = AF_INET;
	a.sin_port = htons(CTRL_PORT);
	a.sin_addr.s_addr = INADDR_ANY;
	if (lsock < 0 || net_bind(lsock, (struct sockaddr *)&a, sizeof(a)) || net_listen(lsock, 4)) {
		log_err(LS_FTP, "could not listen on port %d", CTRL_PORT);
		return NULL;
	}
	log_info(LS_FTP, "ready for clients");

	for (;;) {
		struct sockaddr_in c;
		u32 clen = sizeof(c);
		s32 cs = net_accept(lsock, (struct sockaddr *)&c, &clen);
		if (cs < 0) continue;
		if (quitting) { net_close(cs); continue; }

		if (sockets_in_use() + 2 > SOCKET_LIMIT) {
			static const char busy[] = "421 Too many connections right now (SMB uses some), try again\r\n";
			net_send(cs, busy, sizeof(busy) - 1, 0);
			close_gently(cs);
			continue;
		}
		session *slot = NULL;
		LWP_MutexLock(sess_lock);
		for (int i = 0; i < MAX_SESSIONS && !slot; i++)
			if (!sessions[i].active) slot = &sessions[i];
		if (slot) {
			slot->ctrl = cs;
			slot->pasv = -1;
			slot->kick = 0;
			slot->ctrl_eof = 0;
			slot->in_cmd = 0;
			slot->rest = 0;
			slot->rlen = 0;
			slot->rnfr[0] = 0;
			slot->cpfr[0] = 0;
			strcpy(slot->cwd, "/");
			inet_ntoa_r(c.sin_addr, slot->peer, sizeof(slot->peer));
			slot->last_cmd = now_ms();
			slot->active = 1;
		} else {
			/* full: ask the longest-idle session to leave, so the next attempt gets in */
			session *victim = NULL;
			u32 worst = IDLE_KICK_MS;
			u32 now = now_ms();
			for (int i = 0; i < MAX_SESSIONS; i++) {
				session *x = &sessions[i];
				u32 idle = now - x->last_cmd;
				if (x->active && !x->in_cmd && !x->kick && idle >= worst) { victim = x; worst = idle; }
			}
			if (victim) victim->kick = 1;
		}
		LWP_MutexUnlock(sess_lock);

		if (slot) {
			log_c(slot, "%s connected", slot->peer);
			LWP_SemPost(slot->wake);
		} else {
			static const char full[] = "421 All connections are in use, try again in a moment\r\n";
			send_all(cs, full, sizeof(full) - 1);
			net_close(cs);
		}
	}
	return NULL;
}


/* ======================================================================
 * TV screen: status panel on top, activity log below. Only the main thread draws.
 * ==================================================================== */

/* ---------- settings menu (Y on the controller) ---------- */
#ifndef GCREMOTE_HOST

enum { MENU_BOOL, MENU_MARGIN, MENU_CHOICE, MENU_NUMBER, MENU_TEXT, MENU_IP, MENU_SECRET, MENU_ZONE };
typedef struct { int value; const char *ini, *label; } menu_option;
static const menu_option update_opts[] = {
	{ UPD_OFF, "off", "Off" }, { UPD_PROMPT, "prompt", "Ask" }, { UPD_AUTO, "auto", "Auto" }, { 0, NULL, NULL }
}, analog_opts[] = {
	{ VID_AUTO, "auto", "Auto" }, { VID_240P, "240p", "240p" }, { VID_288P, "288p", "288p" }, { VID_480I, "480i", "480i" },
	{ VID_576I, "576i", "576i" }, { 0, NULL, NULL }
}, digital_opts[] = {
	{ VID_240P, "240p", "240p" }, { VID_288P, "288p", "288p" }, { VID_480I, "480i", "480i" },
	{ VID_576I, "576i", "576i" }, { VID_480P, "480p", "480p" }, { VID_576P, "576p", "576p" }, { 0, NULL, NULL }
}, sectors_opts[] = {
	{ 0, "auto", "Auto" }, { 8, "8", "8" }, { 16, "16", "16" }, { 32, "32", "32" }, { 64, "64", "64" }, { 128, "128", "128" },
	{ 0, NULL, NULL }
}, staging_opts[] = {
	{ STAGE_AUTO, "auto", "Automatic" }, { 1, DEVN_SDCARD_A, "SD card in slot A" }, { 2, DEVN_SDCARD_B, "SD card in slot B" },
	{ 3, DEVN_SDCARD_SP2, "SD card in SP2" }, { STAGE_OFF, "off", "Off" }, { 0, NULL, NULL }
};
#define RECOMMENDED "Recommended: leave at default."
typedef struct {
	const char *label, *section, *key, *help, *effects, *notice;
	int kind, limit, *val;
	const menu_option *options;
} menu_item;
static const menu_item menu_items[] = {
	{ "FTP", "ftp", "enabled", "FTP server for file transfer.", "On: allow FTP. Off: deny FTP.", NULL, MENU_BOOL, 0, &cfg.ftp },
	{ "SSH", "ssh", "enabled", "Remote terminal, SFTP and SCP file transfer.", "On: allow SSH. Off: deny SSH.", NULL, MENU_BOOL, 0, &cfg.ssh },
	{ "SMB", "smb", "enabled", "Windows file sharing, also works on Mac and Linux.", "On: share files. Off: stop sharing.", NULL, MENU_BOOL, 0, &cfg.smb },
	{ "SMB guests", "smb", "guest", "Guest access while no password is set.", "On: allow guests. Off: require a login.", NULL, MENU_BOOL, 0, &cfg.smb_guest },
	{ "Dolphin GCI", "memcard", "dolphin_gci", "Show memory cards as Dolphin GCI folders over SMB.", NULL, NULL, MENU_BOOL, 0, &cfg.dolphin_gci },
	{ "NetBIOS", "netbios", "enabled", "Answers to your configured host name on the local network.", "On: answer. Off: use the IP address.", NULL, MENU_BOOL, 0, &cfg.netbios },
	{ "Time sync", "clock", "sync", "Set the clock from the internet.", "On: set it automatically. Off: keep the console clock.", NULL, MENU_BOOL, 0, &cfg.clock_sync },
	{ "Time zone", "clock", "timezone", "Automatic time zone or a manual offset from UTC.", NULL, NULL, MENU_ZONE, 0 },
	{ "DHCP", "network", "dhcp", "How the network address is assigned.", "On: get an IP address automatically. Off: use the fixed address below.", NULL, MENU_BOOL, 0, &cfg.dhcp },
	{ "Host name", "network", "name", "Network name: letters, digits and hyphens.", NULL, NULL, MENU_TEXT, 15 },
	{ "IP address", "network", "address", "Fixed IPv4 address when DHCP is off.", NULL, NULL, MENU_IP, 15 },
	{ "Netmask", "network", "netmask", "Subnet mask when DHCP is off.", NULL, NULL, MENU_IP, 15 },
	{ "Gateway", "network", "gateway", "Router address when DHCP is off.", NULL, NULL, MENU_IP, 15 },
	{ "DNS", "network", "dns", "Name server address. Empty uses the gateway.", NULL, NULL, MENU_IP, 15 },
	{ "Password", "security", "password", "Login password for all services. Use a strong password.", NULL, NULL, MENU_SECRET, 63 },
	{ "Auto backup saves", "backup", "autobackup_saves", "Back up old saves. Keep new SMB", "cartridge saves on SD until verified.", RECOMMENDED, MENU_BOOL, 0, &cfg.save_backup },
	{ "Backups kept", "backup", "save_backups_kept", "Copies kept of each save, or All.", NULL, NULL, MENU_NUMBER, 9999, &cfg.save_keep },
	{ "Backup share", "backup", "target", "Also copy backups to \\\\server\\share. Empty disables it.", NULL, NULL, MENU_TEXT, 232 },
	{ "Backup user", "backup", "user", "Login name for the backup share.", NULL, NULL, MENU_TEXT, 63 },
	{ "Backup password", "backup", "password", "Login password for the backup share.", NULL, NULL, MENU_SECRET, 63 },
	{ "ROM caching", "backup", "cache_roms", "Store a copy of cartridge ROMs for faster repeat downloads.", "On: reuse copies. Off: save space.", NULL, MENU_BOOL, 0, &cfg.rom_cache },
	{ "Update", "update", "mode", "Off: manual only. Ask: offer an update. Auto: install verified updates.", NULL, NULL, MENU_CHOICE, 0, &cfg.update_mode, update_opts },
	{ "Update repo", "update", "repo", "GitHub repository for updates, as owner/repo.", NULL, NULL, MENU_TEXT, 95 },
	{ "Analog AV", "screen", "analog", "Mode on the analog AV port. Auto: 240p on NTSC, 288p on PAL consoles.", NULL, NULL, MENU_CHOICE, 0, &cfg.analog_mode, analog_opts },
	{ "Digital AV", "screen", "digital", "Mode with something on the digital AV port.", NULL, NULL, MENU_CHOICE, 0, &cfg.digital_mode, digital_opts },
	{ "Margin analog", "screen", "analog_margin", "0 to 15 percent on each side on the analog AV port. X: test picture.", NULL, NULL, MENU_MARGIN, 0, &cfg.analog_margin },
	{ "Margin digital", "screen", "digital_margin", "0 to 15 percent on each side on the digital AV port. X: test picture.", NULL, NULL, MENU_MARGIN, 0, &cfg.digital_margin },
	{ "SD read size", "sdcard", "sectors", "Sectors read at once. Auto tries 64 and can fall back.", NULL, NULL, MENU_CHOICE, 0, &cfg.sd_sectors, sectors_opts },
	{ "Disc drive", "disc", "enabled", "Original disc drive access.", "On: show the drive. Off: leave it alone.", NULL, MENU_BOOL, 0, &cfg.disc },
	{ "Where disc copies wait", "disc", "copy_staging", "Copies from the disc to the FlippyDrive wait on this SD card first.", "Automatic: the first SD card with room. Off: no such copies.", NULL, MENU_CHOICE, 0, &cfg.disc_staging, staging_opts },
	{ "Remote pad", "security", "remote_pad", "Send controller input with SSH pad or FTP SITE PAD.", "On: allow network control. Off: local only.", RECOMMENDED, MENU_BOOL, 0, &cfg.remote_pad },
};
#define MENU_N ((int)(sizeof(menu_items) / sizeof(menu_items[0])))
#define MENU_TEXT_MAX 233
_Static_assert(MENU_N <= TV_MENU_MAX, "TV settings table is too large");
/* menu_pos counts the rows you can stop on: the Install row first while an update is offered, then the items, then "Save and restart" */
static int menu_open, menu_pos, menu_top, menu_val[MENU_N];
static char menu_text[MENU_N][MENU_TEXT_MAX], menu_original[MENU_N][MENU_TEXT_MAX];
static struct { int item, row, col, layout, show; u32 back_since; char text[MENU_TEXT_MAX]; const char *msg; } keyboard = { .item = -1 };
static tv_zone zone;
static int zone_item = -1;
static const char *menu_msg = "";
static u32 tv_update_ask_since;                 /* when the first A on the Install row was pressed */
static int menu_had_offer;                      /* whether the Install row was there when menu_key last looked */
static u32 menu_notice_until;                   /* until when the "Transfers running" line (menu_msg) is shown */
/* an install or a restart while a transfer runs would cut it: the same rule as the other exits, here as a line on the settings page for 5 seconds and nothing done */
static const char menu_busy_msg[] = TV_NOTICE_BUSY;
static int tv_refuse_busy(void)
{
	if (!xfers_active() && !saves_writing) return 0;
	menu_msg = menu_busy_msg;
	menu_notice_until = now_ms() + TV_NOTICE_MS;
	return 1;
}
static int test_open, test_dirty, test_item;    /* the test picture is on the screen / has to be drawn again / the margin row it belongs to */
static const char menu_saved_msg[] = "Saved";   /* shown for 3 seconds after a save that did not restart (modes and margins are live) */
static const char menu_putback_msg[] = "Video mode put back";
static const char menu_no_card[] = "No device for settings";
#define MENU_SAVED_MS 3000
/* after Setup changed the picture's video mode: A keeps it, B or 10 seconds without A put the old modes back (a TV that
 * shows nothing cannot be answered); a restart for other changed settings waits until then */
#define VCONFIRM_MS 10000
static int vconfirm, vconfirm_restart, vconfirm_left, vconfirm_old[2];
static u32 vconfirm_since;
static char vconfirm_msg[64];
/* saving the changes made now restarts gcremote: a changed setting that is not live (the margin works at once) */
static int menu_changed(int i)
{
	return menu_items[i].val ? menu_val[i] != *menu_items[i].val : strcmp(menu_text[i], menu_original[i]) != 0;
}

static int menu_needs_restart(void)
{
	for (int i = 0; i < MENU_N; i++)
		if (menu_changed(i) && menu_items[i].kind != MENU_MARGIN && menu_items[i].val != &cfg.analog_mode && menu_items[i].val != &cfg.digital_mode) return 1;
	return 0;
}

/* the margin in percent per side of the AV port in use: the value being changed while the settings page is open (the test
 * picture shows the row it was opened from), else the saved one */
static int margin_in_use(void)
{
	int *port = digital_port_used() ? &cfg.digital_margin : &cfg.analog_margin, v = *port;
	if (menu_open) for (int i = 0; i < MENU_N; i++) if (menu_items[i].val == port) v = menu_val[i];
	if (menu_open && test_open) v = menu_val[test_item];
	return v < 0 ? 0 : v > 15 ? 15 : v;
}

static const menu_option *menu_option_for(const menu_item *m, int value, int dir)
{
	int n = 0, current = 0;
	while (m->options[n].ini) { if (m->options[n].value == value) current = n; n++; }
	return &m->options[(current + dir + n) % n];
}

static void menu_restart_now(void)
{
	static flippyfileinfo fi ATTRIBUTE_ALIGN(32);
	const char *why = restart_self(&fi, NULL);
	if (why) { log_err(LS_GCREMOTE, "restart failed: %s", why); menu_msg = "Saved. Start gcremote again to use them"; }
	else menu_open = 0;
}

/* the countdown line of the keep-or-undo question, from the main loop; 10 seconds without A put the old modes back */
static void vconfirm_done(int keep);
static void vconfirm_tick(void)
{
	if (!vconfirm) return;
	u32 gone = now_ms() - vconfirm_since;
	if (gone >= VCONFIRM_MS) { vconfirm_done(0); return; }
	int left = (int)((VCONFIRM_MS - gone + 999) / 1000);
	if (left == vconfirm_left) return;
	vconfirm_left = left;
	snprintf(vconfirm_msg, sizeof(vconfirm_msg), "Keep %s? A: keep, B: undo (%d s)", video_name(), left);
	menu_msg = vconfirm_msg;
	draw_screen();
}

static void vconfirm_done(int keep)
{
	vconfirm = 0;
	if (keep) log_info(LS_SETTINGS, "video mode %s kept", video_name());
	else {
		conf_change back[2];
		int n = 0;
		for (int i = 0; i < MENU_N; i++) {
			int k = menu_items[i].val == &cfg.analog_mode ? 0 : menu_items[i].val == &cfg.digital_mode ? 1 : -1;
			if (k < 0) continue;
			*menu_items[i].val = menu_val[i] = vconfirm_old[k];
			back[n++] = (conf_change){ menu_items[i].section, menu_items[i].key, menu_option_for(&menu_items[i], vconfirm_old[k], 0)->ini };
		}
		if (conf_set_batch(back, n)) log_err(LS_SETTINGS, "could not write config.ini");
		video_apply(1);
		log_info(LS_SETTINGS, "video mode not kept, back to %s", video_name());
	}
	menu_msg = keep ? menu_saved_msg : menu_putback_msg;
	menu_notice_until = now_ms() + MENU_SAVED_MS;
	if (vconfirm_restart) menu_restart_now();
	draw_screen();
}

static const char *menu_check_text(const menu_item *m, const char *s)
{
	size_t n = strlen(s);
	if (n && (s[0] == ' ' || s[n - 1] == ' ' || strchr(s, ';'))) return "No edge spaces or semicolons";
	if (m->kind == MENU_IP && n && !conf_ip(s)) return "Enter a valid IPv4 address";
	if (!strcmp(m->key, "name") && (!n || s[0] == '-' || s[n - 1] == '-' ||
	    strspn(s, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-") != n)) return "Use letters, digits or hyphens";
	if (!strcmp(m->key, "repo")) {
		const char *slash = strchr(s, '/');
		if (!slash || slash == s || !slash[1] || strchr(slash + 1, '/') ||
		    strspn(s, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789/_-.") != n)
			return "Use owner/repo";
	}
	return NULL;
}

static int keyboard_key(u32 down, u32 held)
{
	const menu_item *m = &menu_items[keyboard.item];
	int redraw = down != 0;
	if (down & PAD_BUTTON_B) keyboard.back_since = now_ms() | 1;
	if (keyboard.back_since && (held & PAD_BUTTON_B)) {
		if (now_ms() - (keyboard.back_since & ~1u) >= 700) { keyboard.item = -1; return 1; }
		return redraw;
	}
	size_t len = strlen(keyboard.text);
	if (keyboard.back_since) {
		keyboard.back_since = 0;
		if (len) keyboard.text[--len] = 0;
		keyboard.msg = NULL;
		redraw = 1;
	}
	if (down & PAD_BUTTON_START) {
		keyboard.msg = menu_check_text(m, keyboard.text);
		if (!keyboard.msg) {
			snprintf(menu_text[keyboard.item], MENU_TEXT_MAX, "%s", keyboard.text);
			keyboard.item = -1;
		}
		return 1;
	}
	if ((down & PAD_BUTTON_X) && m->kind != MENU_IP) keyboard.layout = (keyboard.layout + 1) % 3;
	if ((down & PAD_BUTTON_Y) && m->kind == MENU_SECRET) keyboard.show = !keyboard.show;
	if (down & PAD_BUTTON_UP) keyboard.row = (keyboard.row + 3) % 4;
	if (down & PAD_BUTTON_DOWN) keyboard.row = (keyboard.row + 1) % 4;
	const char *row = tv_keyboard_row(keyboard.layout, keyboard.row);
	int width = (int)strlen(row);
	if (keyboard.col >= width) keyboard.col = width - 1;
	if (down & PAD_BUTTON_LEFT) keyboard.col = (keyboard.col + width - 1) % width;
	if (down & PAD_BUTTON_RIGHT) keyboard.col = (keyboard.col + 1) % width;
	if ((down & PAD_BUTTON_A) && len < (size_t)m->limit) {
		keyboard.text[len++] = row[keyboard.col];
		keyboard.text[len] = 0;
		keyboard.msg = NULL;
	}
	return redraw;
}

static void zone_open(int item)
{
	int minutes = 0, summer = 0;
	int automatic = tz_parse(menu_text[item], &minutes, &summer, 1) != 0;
	zone = (tv_zone){ .automatic = automatic, .negative = minutes < 0, .hours = abs(minutes) / 60,
	                  .minutes = abs(minutes) % 60, .summer = summer };
	zone_item = item;
}

static void zone_key(u32 down)
{
	if (down & PAD_BUTTON_B) { zone_item = -1; return; }
	if (down & PAD_BUTTON_START) {
		char *v = menu_text[zone_item];
		if (zone.automatic) snprintf(v, MENU_TEXT_MAX, "auto");
		else tz_text((zone.negative ? -1 : 1) * (zone.hours * 60 + zone.minutes), zone.summer, v, MENU_TEXT_MAX);
		zone_item = -1;
		return;
	}
	if (!zone.automatic) {
		if ((down & PAD_BUTTON_UP) && zone.row > 0) zone.row--;
		if ((down & PAD_BUTTON_DOWN) && zone.row < 4) zone.row++;
	}
	int dir = !!(down & PAD_BUTTON_RIGHT) - !!(down & PAD_BUTTON_LEFT);
	if (dir) tv_zone_step(&zone, dir);
}

/* `shown`, `total` and `sel0` are what the last drawing said about the page: the rows it showed, the rows it has and the body row of the first selectable row */
static u32 menu_navigation(u32 held)
{
	static u32 key, next;
	u32 nav = held & (PAD_BUTTON_UP | PAD_BUTTON_DOWN | PAD_BUTTON_LEFT | PAD_BUTTON_RIGHT), now = now_ms();
	if (nav != key) { key = nav; next = now + 350; return key; }
	if (!key || (s32)(now - next) < 0) return 0;
	next = now + 110;
	return key;
}

static void menu_key(u32 down, int shown, int total, int sel0)
{
	if (!menu_open) {
		if (!(down & PAD_BUTTON_Y)) return;
		char *cfg_text = malloc(CONF_MAX);
		int have = cfg_text && conf_text(cfg_text, CONF_MAX) >= 0;
		for (int i = 0; i < MENU_N; i++) {
			const menu_item *m = &menu_items[i];
			if (m->val) menu_val[i] = *m->val;
			else {
				int max = m->limit > 0 ? m->limit + 1 : MENU_TEXT_MAX;
				if (!have || ini_get(cfg_text, m->section, m->key, menu_text[i], max))
					ini_get(conf_default, m->section, m->key, menu_text[i], max);
				if (m->kind == MENU_IP && !conf_ip(menu_text[i]) && strcmp(m->key, "dns")) {
					const char *value = !strcmp(m->key, "address") ? cfg.address : !strcmp(m->key, "netmask") ? cfg.netmask : cfg.gateway;
					snprintf(menu_text[i], MENU_TEXT_MAX, "%s", value);
				}
				snprintf(menu_original[i], MENU_TEXT_MAX, "%s", menu_text[i]);
			}
		}
		free(cfg_text);
		menu_open = 1;
		menu_pos = 0;                         /* the Install row when there is one, else the first item */
		menu_had_offer = update_offer[0] != 0;
		menu_top = 0;
		menu_msg = home_dev() < 0 ? menu_no_card : "";
		tv_update_ask = 0;
		return;
	}
	if (vconfirm) {                                                             /* the keep-or-undo question owns A and B */
		if (down & PAD_BUTTON_A) vconfirm_done(1);
		else if (down & PAD_BUTTON_B) vconfirm_done(0);
		return;
	}
	if (test_open) {                                                            /* the test picture: Left and Right change the margin (0 .. 15), A cycles it, */
		{
			int i = test_item, v = menu_val[i];
			if (down & PAD_BUTTON_LEFT) v = tv_margin_step(v, -1);
			if (down & PAD_BUTTON_RIGHT) v = tv_margin_step(v, 1);
			if (down & PAD_BUTTON_A) v = tv_margin_a(v);
			if (v != menu_val[i]) { menu_val[i] = v; test_dirty = 1; }
		}
		if (down & (PAD_BUTTON_X | PAD_BUTTON_B | PAD_BUTTON_START)) test_open = 0;     /* X (as on the settings row), B or START go back to the settings */
		return;
	}
	{                                                                           /* the offer came or went while the page is open: the cursor stays on its item, the ask is reset */
		int has = update_offer[0] != 0;
		if (has != menu_had_offer) {
			tv_menu_offer_sync(&menu_pos, &tv_update_ask, menu_had_offer, has);
			menu_top = tv_menu_top((has ? -1 : 0) + menu_pos, menu_top, shown, total);       /* the Install row has its own place above the body: the body does not change */
			menu_had_offer = has;
		}
	}
	if (!down) return;
	int off = update_offer[0] ? 1 : 0, nrow = off + MENU_N + 1;
	/* the update key helper first: the Install row asks on the first A and installs on the second; any other key cancels the ask */
	int key = (down & PAD_BUTTON_A) ? TV_KEY_A : (down & PAD_BUTTON_B) ? TV_KEY_B : TV_KEY_OTHER;
	int r = tv_update_key(&tv_update_ask, &update_tv_later, off, off && menu_pos == 0 ? TV_UPD_ROW : TV_UPD_MENU, key);
	if (r == TV_UPD_CONSUMED) { if (tv_update_ask) tv_update_ask_since = now_ms() ? now_ms() : 1; return; }
	if (r == TV_UPD_INSTALL) { if (tv_refuse_busy()) return; update_go = 1; menu_open = 0; return; }       /* the same install the A key of the home page ran before; unsaved changes are dropped */
	int move = ((down & PAD_BUTTON_DOWN) ? 1 : 0) - ((down & PAD_BUTTON_UP) ? 1 : 0);
	if (move) {
		menu_pos += move;
		if (menu_pos < 0) menu_pos = 0;
		if (menu_pos > nrow - 1) menu_pos = nrow - 1;
		menu_top = tv_menu_top(sel0 + menu_pos, menu_top, shown, total);
	}
	int it = menu_pos - off;                                                    /* the item under the cursor: -1 Install row, MENU_N "Save and restart" */
	if (down & PAD_BUTTON_B) { menu_open = 0; tv_update_ask = 0; return; }
	if (it >= 0 && it < MENU_N && menu_items[it].kind == MENU_MARGIN) {
		if (down & PAD_BUTTON_LEFT) menu_val[it] = tv_margin_step(menu_val[it], -1);
		if (down & PAD_BUTTON_RIGHT) menu_val[it] = tv_margin_step(menu_val[it], 1);
		if (down & PAD_BUTTON_A) menu_val[it] = tv_margin_a(menu_val[it]);        /* A on a margin row: 0, 1, 5, 10, 15 and round */
		if (down & PAD_BUTTON_X) { test_open = 1; test_item = it; test_dirty = 1; return; }       /* X on a margin row: the test picture */
	}
	if (it >= 0 && it < MENU_N) {
		const menu_item *m = &menu_items[it];
		int dir = !!(down & PAD_BUTTON_RIGHT) - !!(down & PAD_BUTTON_LEFT);
		int a = !!(down & PAD_BUTTON_A);
		if (m->kind == MENU_BOOL && (dir || a)) menu_val[it] = !menu_val[it];
		else if (m->kind == MENU_CHOICE && (dir || a)) menu_val[it] = menu_option_for(m, menu_val[it], dir ? dir : 1)->value;
		else if (m->kind == MENU_NUMBER && dir) {
			if (dir < 0 && menu_val[it] > 0) menu_val[it]--;
			if (dir > 0 && menu_val[it] < m->limit) menu_val[it]++;
		} else if (m->kind == MENU_ZONE && a) {
			zone_open(it);
			return;
		} else if (!m->val && a) {
			keyboard.item = it; keyboard.row = keyboard.col = keyboard.show = 0;
			keyboard.layout = m->kind == MENU_IP ? TV_KB_IP : TV_KB_LOWER;
			keyboard.back_since = 0; keyboard.msg = NULL;
			snprintf(keyboard.text, sizeof(keyboard.text), "%s", menu_text[it]);
			return;
		}
	}
	if ((down & PAD_BUTTON_START) || ((down & PAD_BUTTON_A) && it == MENU_N)) {
		if (home_dev() < 0) { menu_msg = menu_no_card; return; }
		int restart = menu_needs_restart();
		if (tv_refuse_busy()) return;
		const char *address = NULL, *netmask = NULL;
		int dhcp = 1;
		conf_change changes[MENU_N];
		char values[MENU_N][24];
		int n = 0;
		for (int i = 0; i < MENU_N; i++) {
			const menu_item *m = &menu_items[i];
			if (!strcmp(m->section, "network")) {
				if (m->val == &cfg.dhcp) dhcp = menu_val[i];
				if (!strcmp(m->key, "address")) address = menu_text[i];
				if (!strcmp(m->key, "netmask")) netmask = menu_text[i];
			}
			if (!menu_changed(i)) continue;
			const char *v = values[n];
			if (m->kind == MENU_MARGIN) tv_margin_text(values[n], sizeof(values[n]), menu_val[i], 0);
			else if (m->kind == MENU_BOOL) v = menu_val[i] ? "on" : "off";
			else if (m->kind == MENU_CHOICE) v = menu_option_for(m, menu_val[i], 0)->ini;
			else if (m->kind == MENU_NUMBER) { if (menu_val[i]) snprintf(values[n], sizeof(values[n]), "%d", menu_val[i]); else v = "all"; }
			else v = menu_text[i];
			changes[n++] = (conf_change){ m->section, m->key, v };
		}
		if (!dhcp && (!address || !netmask || !conf_ip(address) || !conf_ip(netmask))) {
			menu_msg = "Set an IP address and netmask for DHCP off";
			return;
		}
		if (n && conf_set_batch(changes, n)) {
			menu_msg = "Could not write config.ini";
			return;
		}
		int old[2] = { cfg.analog_mode, cfg.digital_mode };
		GXRModeObj *before = rmode;
		for (int i = 0; i < MENU_N; i++)                                    /* the modes and the margins work without a restart */
			if (menu_items[i].kind == MENU_MARGIN || menu_items[i].val == &cfg.analog_mode || menu_items[i].val == &cfg.digital_mode) *menu_items[i].val = menu_val[i];
		video_apply(1);
		log_info(LS_SETTINGS, "saved");
		if (rmode != before) {                                              /* the picture changed: keep or undo first */
			vconfirm = 1; vconfirm_restart = restart; vconfirm_old[0] = old[0]; vconfirm_old[1] = old[1];
			vconfirm_since = now_ms(); vconfirm_left = -1;
			vconfirm_tick();
			return;
		}
		if (!restart) {                                                     /* only live settings (modes, margins) changed, or none: the page stays, the message row says it is saved */
			menu_msg = menu_saved_msg;
			menu_notice_until = now_ms() + MENU_SAVED_MS;
			return;
		}
		menu_restart_now();
	}
}
#endif

static gba_retry_t cart_retry;

static int cart_retry_input(int available, u32 down)
{
	static u32 dismissed;
	if (!available) return 0;
	gba_retry_t offer;
	if (!gba_retry_snapshot(&offer)) return cart_retry.dev != 0;
	if (cart_retry.dev && (offer.generation != cart_retry.generation || offer.dev != cart_retry.dev)) {
		cart_retry.dev = 0;
		draw_screen();
	}
	if (!cart_retry.dev) {
		if (!offer.dev || offer.generation == dismissed) return 0;
		cart_retry = offer;
		log_info(LS_BACKUP, "pending save for %s: choose Retry, Later or Keep on the TV", offer.name);
		draw_screen();
		return 1;                   /* a key pressed before the prompt was drawn is not confirmation */
	}
	if (down & (PAD_BUTTON_A | PAD_BUTTON_B | PAD_BUTTON_X)) {
		if (!(down & PAD_BUTTON_B)) {
			int keep = !!(down & PAD_BUTTON_X);
			int r = gba_retry_action(&cart_retry, keep);
			if (r) log_warning(WARN_CART_SAVE, LS_BACKUP, "could not %s the pending save: %s; reinsert the cartridge to try again",
			                   keep ? "keep" : "retry", reason_text(r));
		}
		dismissed = cart_retry.generation;
		cart_retry.dev = 0;
		draw_screen();
	}
	return 1;
}

#ifndef GCREMOTE_HOST
static tv_state tv_st;
static tv_screen tv_cur, tv_old;
static tv_scroll tv_sc;
static tv_leave_ctx lk;
static int tv_page;                             /* TV_PAGE_MAIN, TV_PAGE_STATUS or TV_PAGE_LOG; the settings page is drawn over any of them */
static int status_top;                          /* rows of the status page scrolled off the top */
static unsigned err_seen;
static atomic_int dev_free_mb1[NDEV];           /* free megabytes + 1 of each FAT device, 0 = unknown: written by the background thread (status_refresh), read by the drawing */
static atomic_int dev_total_mb1[NDEV];
static atomic_uint status_seen_ms;              /* when the status page was last visible (0 never) */
static atomic_int dev_mc_free[NDEV];            /* a memory card: free blocks + 1, 0 = unknown (status_refresh) */
static atomic_int dev_mc_blocks[NDEV];          /* a memory card: its size in blocks, 0 = unknown */

static void draw_screen(void);

/* The text of "2 transfers and 1 save write were running" for the log lines of a deliberate leave */
static void leave_counts_text(char *out, int n)
{
	char b[96];
	tv_busy_text(b, sizeof(b), xfers_active(), saves_writing);
	char *p = strstr(b, " is running");
	if (!p) p = strstr(b, " are running");
	int plural = p && p[1] == 'a';
	if (p) *p = 0;
	snprintf(out, (size_t)n, "%s %s running", b, plural ? "were" : "was");
}

/* START on the controller (5.9): the state machine is tv_leave_key (tvscreen.c, tested); this only does what it says */
static void leave_key(u32 down, u32 held)
{
	switch (tv_leave_key(&lk, !!(down & PAD_BUTTON_START), !!(down & PAD_BUTTON_B), !!(held & PAD_BUTTON_START), now_ms(), xfers_active(), saves_writing)) {
	case TV_LK_EXIT:
		request_action(ACT_EXIT, NULL, 0, NULL);
		break;
	case TV_LK_EXIT_FORCE: {
		char c[120];
		exit_force ef;
		leave_counts_text(c, sizeof(c));
		ef.on = 1;
		snprintf(ef.warn, sizeof(ef.warn), "left on purpose while %s", c);
		request_action_f(ACT_EXIT, NULL, 0, NULL, &ef);                   /* the flag and the warning only when the request is accepted */
		break;
	}
	case TV_LK_REDRAW:
		draw_screen();
		break;
	default: break;
	}
}

/* Size and free space of the cards for the status page, known BEFORE the page is opened (item 12). The size comes from the disc interface (numberOfSectors) when the draw asks for it;
 * the free space is read in this background thread, never on the main thread (statvfs can scan the whole FAT and holds the card lock while it does): once right after a card was
 * mounted, again every 60 seconds while idle, and right after a transfer, a delete or a format finished (free_gen). Never while a transfer or a save write runs, one device per
 * call, one call a second. The last value stays in dev_free_mb1 until the next read. A memory card's directory is in RAM once it is mounted: its free blocks are counted from it.
 * The decision is tv_free_refresh_due (tested). */
static void status_refresh(void)
{
	static int next;
	static u32 done_at[NDEV], last;
	static unsigned gen_done[NDEV];
	static int have[NDEV];
	u32 now = now_ms();
	if (now - last < 1000) return;
	for (int n = 0; n < NDEV; n++) {
		int i = (next + n) % NDEV;
		int fat = devices[i].kind == DEV_FAT && strcmp(devices[i].folder, DEVN_GCLOADER) != 0, mc = devices[i].kind == DEV_MEMCARD;
		if (!devices[i].mounted || (!fat && !mc)) {
			atomic_store(&dev_free_mb1[i], 0); atomic_store(&dev_total_mb1[i], 0);
			atomic_store(&dev_mc_free[i], 0); atomic_store(&dev_mc_blocks[i], 0);
			have[i] = 0; done_at[i] = 0;
			continue;
		}
		int busy = dev_handles[i] > 0 || xfers_active() > 0 || saves_writing > 0;
		if (!tv_free_refresh_due(busy, have[i], gen_done[i] != atomic_load(&free_gen), now, done_at[i], 60000)) continue;
		next = (i + 1) % NDEV;
		last = now;
		if (ST_TRYLOCK() != 0) return;
		if (!devices[i].mounted || dev_handles[i] || xfers_active() || saves_writing) { ST_UNLOCK(); return; }
		unsigned gen = atomic_load(&free_gen);
		if (mc) {
			u32 total, free;
			if (!mc_space(i, &total, &free)) {
				atomic_store(&dev_mc_blocks[i], (int)total);
				atomic_store(&dev_mc_free[i], (int)free + 1);
			}
		} else {
			u64 total, free;
			if (!fat_space(i, &total, &free)) {
				atomic_store(&dev_total_mb1[i], (int)(total >> 20) + 1);
				atomic_store(&dev_free_mb1[i], (int)(free >> 20) + 1);
			}
		}
		ST_UNLOCK();
		gen_done[i] = gen;
		have[i] = 1;
		done_at[i] = now_ms() ? now_ms() : 1;
		return;
	}
}
static tv_geom tv_g, tv_g_last;                 /* the text grid of the video mode in use, and the one the screen was last drawn with */
static int tv_was_test;                         /* the test picture was the last thing drawn: the text rows have to be drawn again */

#endif

static void draw_screen(void)
{
#ifndef GCREMOTE_HOST
	tv_video v = { rmode->fbWidth, rmode->xfbHeight, rmode->viWidth, rmode->viHeight, (int)rmode->viTVMode, margin_in_use() };
	tv_geometry(&v, &tv_g);
	u8 *fb = MEM_K1_TO_K0(xfb);
	if (memcmp(&tv_g, &tv_g_last, sizeof(tv_g))) {            /* first draw, or the margin changed: start from black */
		tv_clear(fb, &tv_g);
		DCFlushRange(fb, tv_g.stride * tv_g.height);
		memset(&tv_old, 0, sizeof(tv_old));
		tv_g_last = tv_g;
	}
	if (test_open) {                                          /* the test picture owns the screen */
		if (test_dirty || memcmp(&tv_g, &tv_g_last, sizeof(tv_g))) { tv_draw_test(fb, &v, &tv_g); DCFlushRange(fb, tv_g.stride * tv_g.height); test_dirty = 0; tv_was_test = 1; }
		return;                                               /* before the log copy: log_dirty stays set, that is fine */
	}
	if (tv_was_test) {                                        /* back from the test picture: black, then every row again */
		tv_clear(fb, &tv_g);
		DCFlushRange(fb, tv_g.stride * tv_g.height);
		memset(&tv_old, 0, sizeof(tv_old));
		tv_was_test = 0;
	}
	char *copy = malloc(LOG_SIZE + 1);
	if (!copy) return;
	LWP_MutexLock(log_lock);
	u32 len = log_fill, start = (log_pos + LOG_SIZE - log_fill) % LOG_SIZE, lines_said = log_lines;
	for (u32 i = 0; i < len; i++) copy[i] = logbuf[(start + i) % LOG_SIZE];
	log_dirty = 0;
	LWP_MutexUnlock(log_lock);
	copy[len] = 0;
	{                                                         /* once the ring has wrapped its oldest entry is cut: the page starts at the first whole entry */
		u32 skip = tv_log_start(copy, len);
		memmove(copy, copy + skip, len - skip + 1);
		len -= skip;
	}

	tv_state *st = &tv_st;
	memset(st, 0, sizeof(*st));
	st->cols = tv_g.cols; st->rows = tv_g.rows;
	st->version = VERSION; st->build_mark = BUILD_MARK; st->git_hash = GIT_HASH;
	st->net_ready = network_ready; st->status = status_text; st->net_adapter = net_adapter; st->gateway = net_gateway;
	st->ip = localip; st->host = host_name;
	st->dhcp = cfg.dhcp; st->netbios = tv_netbios_on(cfg.netbios, nbns_state); st->smb = cfg.smb; st->ftp = cfg.ftp; st->ssh = cfg.ssh; st->ssh_state = ssh_ready;
	gba_info_t gba_now;
	memset(&gba_now, 0, sizeof(gba_now));
	gba_snapshot(&gba_now);
	static char disc_title[sizeof(dvd_name)];
	if (tv_page == TV_PAGE_STATUS && ST_TRYLOCK() == 0) {
		size_t len = strlen(dvd_name);
		if (len >= 4 && !strcmp(dvd_name + len - 4, ".iso")) len -= 4;
		snprintf(disc_title, sizeof(disc_title), "%.*s", (int)len, dvd_name);
		ST_UNLOCK();
	}
	int player = atomic_load(&player_status);
	int read_status = atomic_load(&gb_read_status);
	int preparing = gbpl_gb_preparing();
	tv_device_state link_state;
	int link_port = gba_link_ui_get(&link_state);
	char player_read[24] = "";
	if (tv_page == TV_PAGE_STATUS) {
		if (player == PLAYER_READING && read_status != GB_READ_NONE) gb_read_text(player_read, sizeof(player_read));
		else if (preparing) snprintf(player_read, sizeof(player_read), "Preparing reader");
		else if (player == PLAYER_WAIT_CART) snprintf(player_read, sizeof(player_read), "Insert cartridge");
		else if (player == PLAYER_READING) snprintf(player_read, sizeof(player_read), "Detecting game");
	}
	int player_error = player == PLAYER_UNREADABLE || read_status == GB_READ_NO_HEADER ||
	                   read_status == GB_READ_NO_DATA || read_status == GB_READ_FAILED;
	int gba_copy = gba_dumping && gba_now.cart && !gba_now.gb;
	unsigned gba_read_bytes = gba_copy ? atomic_load(&gba_dumped) : 0;
	unsigned rom_total = player == PLAYER_READY && gba_copy ? gba_now.romsize : 0;
	if (player == PLAYER_READY && gba_now.gb && gb_rom_opens > 0) {            /* a Game Boy ROM copied straight from the cartridge */
		u32 of, got = gbpl_gb_rom_got(&of);
		if (of) { gba_read_bytes = got * 2048; rom_total = of * 2048; }
	}
	int cart_copy = gba_copy || gb_rom_opens;
	tv_device_state player_state = player_error ? TV_DEV_WARN :
	                               player == PLAYER_READING || (player == PLAYER_READY && cart_copy) ? TV_DEV_READING :
	                               player == PLAYER_READY ? TV_DEV_READY : TV_DEV_DIM;
	for (int k = 0; k < NDEV && st->nfolders < TV_MAX_FOLDERS; k++) {
		int i = dev_order[k];
		if (devices[i].kind == DEV_GBA) continue;         /* both cartridge devices have independent presence and read state */
		int un = devices[i].kind == DEV_FAT && !devices[i].mounted && fat_unformatted[i] && strcmp(devices[i].folder, DEVN_GCLOADER);
		if (!dev_shown(i) && !un) continue;
		tv_folder *f = &st->folders[st->nfolders++];
		f->name = devices[i].folder; f->unformatted = un; f->fs = un ? fat_found_fs[i] : NULL;
		f->start = i == launch_dev;
		if (devices[i].kind == DEV_FLIPPY) f->busy = disc_has_bus() && (dev_handles[DVD_DEV] || dvd_probe == DVD_PROBE_ACTIVE);
		if (devices[i].kind == DEV_DVD) {
			int media = atomic_load(&dvd_media);
			int probe = atomic_load(&dvd_probe);
			if (!dvd_dead) st->disc_check = probe == DVD_PROBE_QUEUED ? TV_DISC_QUEUED : probe == DVD_PROBE_ACTIVE ? TV_DISC_CHECKING : TV_DISC_IDLE;
			f->state = dvd_dead || media == DVD_MEDIA_ERROR ? TV_DEV_WARN :
			           probe == DVD_PROBE_ACTIVE || dev_handles[DVD_DEV] ? TV_DEV_READING :
			           media == DVD_MEDIA_EMPTY ? TV_DEV_DIM : !disc_free() ? TV_DEV_WARN :
			           media == DVD_MEDIA_PRESENT ? TV_DEV_READY : TV_DEV_DIM;
			if (probe != DVD_PROBE_ACTIVE && media == DVD_MEDIA_PRESENT && disc_title[0]) f->note = disc_title;
		}
		int fmb = atomic_load(&dev_free_mb1[i]);
		f->free_bytes = (devices[i].kind == DEV_FAT && !un && fmb > 0) ? ((long long)(fmb - 1) << 20) : -1;
		f->total_bytes = -1;
		if (devices[i].kind == DEV_FAT && !un && devices[i].mounted && strcmp(devices[i].folder, DEVN_GCLOADER)) {      /* the size from the disc interface, no card access */
			int total = atomic_load(&dev_total_mb1[i]);
			if (total > 0) f->total_bytes = (long long)(total - 1) << 20;
			else {
				DISC_INTERFACE *io = devices[i].iface();
				if (io && io->numberOfSectors && io->numberOfSectors != ~0u) f->total_bytes = (long long)io->numberOfSectors * (io->bytesPerSector ? io->bytesPerSector : 512);
			}
		}
		if (devices[i].kind == DEV_MEMCARD && devices[i].mounted) {
			f->blocks = atomic_load(&dev_mc_blocks[i]);
			int mf = atomic_load(&dev_mc_free[i]);
			f->free_bytes = mf > 0 ? (long long)(mf - 1) * MC_BLOCK : -1;
		}
	}
	char link_name[16];
	if (link_port && st->nfolders < TV_MAX_FOLDERS) {
		snprintf(link_name, sizeof(link_name), DEVN_GBALINK_FMT, link_port);
		int ready = link_state == TV_DEV_READY;
		int reading = ready && player != PLAYER_READY && gba_copy;
		st->folders[st->nfolders++] = (tv_folder){ .name = link_name, .state = reading ? TV_DEV_READING : link_state,
		                                         .free_bytes = -1, .total_bytes = -1,
		                                         .rom_read = gba_read_bytes, .rom_total = reading ? gba_now.romsize : 0,
		                                         .note = link_state == TV_DEV_READING ? "Connecting" :
		                                                 ready && gba_now.cart && player != PLAYER_READY ? gba_now.name : NULL };
	}
	if (player && st->nfolders < TV_MAX_FOLDERS) {
		st->folders[st->nfolders++] = (tv_folder){ .name = DEVN_GBPLAYER, .state = player_state, .free_bytes = -1, .total_bytes = -1,
		                                         .rom_read = gba_read_bytes, .rom_total = rom_total,
		                                         .note = player_read[0] ? player_read : player == PLAYER_READY && gba_now.cart ? gba_now.name : NULL };
	}
	for (int i = 0; i < MAX_SESSIONS; i++) st->ftp_n += sessions[i].active;
	for (int i = 0; i < MAX_SSH; i++) st->ssh_n += sshs[i].active;
	st->ftp_max = MAX_SESSIONS; st->ssh_max = MAX_SSH; st->smb_n = smb_conns; st->smb_max = SMB_MAX_CLIENTS;
	st->save_note = tv_save_note; st->saves_writing = saves_writing; st->xfers_active = xfers_active();
	st->hold_ms = lk.since ? (int)(now_ms() - lk.since) : 0; st->leave_open = lk.open;
	st->xfer_percent = -1;
	if (lk.open && st->xfers_active == 1)
		for (int i = 0; i < XFER_SLOTS; i++) {
			u32 stamp = atomic_load(&xfer_last[i]);
			if (stamp && (s32)(now_ms() - stamp) < XFER_WINDOW_MS) { st->xfer_percent = atomic_load(&xfer_progress[i]) - 1; break; }
		}
	for (int i = 0; i < TV_SAVE_COUNT; i++) if (save_writes[i]) st->save_kinds |= 1u << i;
	int status_visible = tv_status_visible(tv_page, menu_open, lk.open, tv_g.cols, tv_g.rows);
	static char last_err[96], last_warn[96];
	LWP_MutexLock(log_lock);
	st->err_count = atomic_load(&log_err_count); st->warn_count = atomic_load(&log_warn_count);
	if (status_visible) log_pending_warn = 0;
	st->warn_new = log_pending_warn != 0;
	snprintf(last_err, sizeof(last_err), "%s", log_last_err); snprintf(last_warn, sizeof(last_warn), "%s", log_last_warn);
	st->last_err_s = log_last_err_s; st->last_warn_s = log_last_warn_s;
	LWP_MutexUnlock(log_lock);
	st->last_err = st->err_count ? last_err : NULL; st->last_warn = st->warn_count ? last_warn : NULL;
	st->launch_path = launch_path;
	if (status_visible) err_seen = st->err_count;
	st->err_new = st->err_count > err_seen;
	st->blink = tv_blink_phase(now_ms());                                  /* the box behind X:status: half a second on, half a second off */
	st->top = status_top;
	st->uptime_s = (unsigned)(diff_msec(boot_time, gettime()) / 1000);
	st->update_mode = cfg.update_mode; st->update_check = update_checked; st->update_latest = update_latest;
	st->update_newer = update_latest[0] && version_cmp(update_latest, VERSION) > 0;
	st->conf_src = conf_src; st->conf_card = conf_card;
	char data_path[48];
	if (home_dev() >= 0) { snprintf(data_path, sizeof(data_path), "%s:/%s", conf_card, conf_dir); st->data_path = data_path; }
	st->update_tag = update_offer[0] ? update_offer : NULL; st->update_hidden = update_tv_later; st->update_ask = tv_update_ask; st->page = tv_page;
	st->retry_cart = cart_retry.dev ? cart_retry.name : NULL;
	st->log = copy;
	{                                                                /* the speeds: the average of the last second, worked out once a second (5.3) */
		static u32 net_t0, net_tx0, net_rx0;
		static unsigned up_rate, down_rate;
		u32 t = now_ms(), tx = atomic_load(&net_tx_bytes), rx = atomic_load(&net_rx_bytes);
		if (!net_t0) { net_t0 = t ? t : 1; net_tx0 = tx; net_rx0 = rx; }
		else if (t - net_t0 >= 1000) {
			u32 dt = t - net_t0;
			up_rate = (unsigned)((u64)(tx - net_tx0) * 1000 / dt);
			down_rate = (unsigned)((u64)(rx - net_rx0) * 1000 / dt);
			net_t0 = t; net_tx0 = tx; net_rx0 = rx;
		}
		st->up_rate = up_rate; st->down_rate = down_rate;
	}
	st->menu_restart = menu_open && menu_needs_restart();
	if (zone_item >= 0) st->zone = &zone;
	st->menu_open = menu_open; st->menu_sel = menu_pos; st->menu_top = menu_top; st->menu_msg = menu_msg;
	st->menu_n = MENU_N < TV_MENU_MAX ? MENU_N : TV_MENU_MAX;
	static char values[TV_MENU_MAX][24], menu_key_text[TV_MENU_MAX][32];
	for (int i = 0; menu_open && i < st->menu_n; i++) {
		const menu_item *m = &menu_items[i];
		st->menu[i].label = m->label;
		snprintf(menu_key_text[i], sizeof(menu_key_text[i]), "%s.%s", m->section, m->key);
		st->menu[i].key = menu_key_text[i]; st->menu[i].help = m->help;
		st->menu[i].effects = m->effects; st->menu[i].notice = m->notice;
		st->menu[i].on = menu_val[i];
		st->menu[i].changed = menu_changed(i);
		switch (m->kind) {
		case MENU_BOOL: break;
		case MENU_MARGIN: tv_margin_text(values[i], sizeof(values[i]), menu_val[i], 1); st->menu[i].text = values[i]; break;
		case MENU_NUMBER: if (menu_val[i]) snprintf(values[i], sizeof(values[i]), "%d", menu_val[i]); else snprintf(values[i], sizeof(values[i]), "All");
		                  st->menu[i].text = values[i]; break;
		case MENU_CHOICE: st->menu[i].text = menu_option_for(m, menu_val[i], 0)->label; break;
		case MENU_SECRET: st->menu[i].text = menu_text[i][0] ? "****" : "Empty"; break;
		case MENU_ZONE: st->menu[i].text = !strcasecmp(menu_text[i], "auto") ? "Auto" : menu_text[i][0] ? menu_text[i] : "Empty"; break;
		default: st->menu[i].text = menu_text[i][0] ? menu_text[i] : "Empty"; break;
		}
	}
	if (keyboard.item >= 0) {
		st->keyboard_open = 1;
		st->keyboard_title = menu_items[keyboard.item].label;
		st->keyboard_secret = menu_items[keyboard.item].kind == MENU_SECRET;
		st->keyboard_show = keyboard.show;
		st->keyboard_layout = keyboard.layout;
		st->keyboard_row = keyboard.row;
		st->keyboard_col = keyboard.col;
		st->keyboard_text = keyboard.text;
		st->keyboard_msg = keyboard.msg;
	}
	st->ssh_key = ssh_fingerprint;

	tv_scroll_follow(&tv_sc, lines_said, now_ms());                 /* the running count, not the lines in the ring: that stays flat once it is full */
	st->back = tv_sc.back;
	tv_layout(st, &tv_cur);
	tv_sc.back = tv_cur.back;
	free(copy);

	/* draw only the rows that changed since the last drawing, and flush exactly those lines so the video chip sees them */
	int top = tv_cur.n > tv_old.n ? tv_cur.n : tv_old.n;
	for (int r = 0; r < top; r++) {
		const char *a = r < tv_cur.n ? tv_cur.row[r] : "", *b = r < tv_old.n ? tv_old.row[r] : "";
		if (!strcmp(a, b)) continue;
		unsigned off, len;
		tv_draw_row(fb, &tv_g, r, a);
		tv_row_span(&tv_g, r, &off, &len);
		DCFlushRange(fb + off, len);
	}
	memcpy(&tv_old, &tv_cur, sizeof(tv_old));
#endif
}

/* Redraw straight away when the log changed, and every time the blink phase changes (twice a second, exactly: a 500 ms timer would be a little longer than the phase). */
static void maybe_draw(void)
{
	static int phase = -1;
	if (tv_redraw_due(log_dirty, now_ms(), &phase)) draw_screen();
}

/* ======================================================================
 * main
 * ==================================================================== */

/* [screen] digital with something on the digital AV port (component cable, GCVideo HDMI adapters), else [screen] analog,
 * whose auto is 240p on NTSC and MPAL consoles and 288p on PAL ones. 240p, 480i and 480p are 60 Hz (PAL 60 on PAL
 * consoles), 288p, 576i and 576p the 50 Hz PAL modes. */
static GXRModeObj *video_pick(void)
{
#ifdef GCREMOTE_HOST
	return VIDEO_GetPreferredMode(NULL);
#else
	u32 tv = VIDEO_GetCurrentTvMode();
	int want = digital_port_used() ? cfg.digital_mode : cfg.analog_mode;
	if (want == VID_AUTO) want = tv == VI_PAL || tv == VI_EURGB60 ? VID_288P : VID_240P;     /* the analog port's auto */
	if (want == VID_480P) return tv == VI_NTSC ? &TVNtsc480Prog : tv == VI_MPAL ? &TVMpal480Prog : &TVEurgb60Hz480Prog;
	if (want == VID_240P) return tv == VI_NTSC ? &TVNtsc240Ds : tv == VI_MPAL ? &TVMpal240Ds : &TVEurgb60Hz240Ds;
	if (want == VID_288P) return &TVPal288DsScale;
	if (want == VID_576I) return &TVPal576IntDfScale;
	if (want == VID_576P) return &TVPal576ProgScale;
	return tv == VI_NTSC ? &TVNtsc480IntDf : tv == VI_MPAL ? &TVMpal480IntDf : &TVEurgb60Hz480IntDf;
#endif
}

static const char *video_name(void)
{
#ifdef GCREMOTE_HOST
	return "480i";
#else
	int scan = rmode->viTVMode & 3, pal = (rmode->viTVMode >> 2) == VI_PAL;
	return scan == VI_PROGRESSIVE ? (pal ? "576p" : "480p") : scan == VI_NON_INTERLACE ? (pal ? "288p" : "240p") : (pal ? "576i" : "480i");
#endif
}

/* one framebuffer for every mode (the biggest is 640 x 576), so a switch while running frees nothing a screenshot could be reading */
static void video_set(GXRModeObj *m)
{
	rmode = m;
#ifdef GCREMOTE_HOST
	if (!xfb) xfb = MEM_K0_TO_K1(SYS_AllocateFramebuffer(rmode));
#else
	if (!xfb) xfb = MEM_K0_TO_K1(SYS_AllocateFramebuffer(&TVPal576ProgScale));
#endif
	void *fb = xfb;
	VIDEO_Configure(rmode);
	VIDEO_SetNextFramebuffer(fb);
	VIDEO_SetBlack(FALSE);
	VIDEO_Flush();
	VIDEO_WaitVSync();
	if (rmode->viTVMode & VI_NON_INTERLACE) VIDEO_WaitVSync();
#ifndef GCREMOTE_HOST
	VIDEO_ClearFrameBuffer(rmode, fb, COLOR_BLACK);               /* the text is drawn by tvdraw.c straight into the framebuffer: no console */
#endif
}

/* after config.ini and Setup (now = 1), and 4 times a second from the main loop: plugging something into the digital AV
 * port or taking it out switches to the mode of that port (after the same answer twice in a row) */
static void video_apply(int now)
{
#ifdef GCREMOTE_HOST
	(void)now;
	return;
#else
	static GXRModeObj *seen;
	static int logged;
	GXRModeObj *m = video_pick();
	if (m == rmode && logged) { seen = NULL; return; }
	if (m != rmode) {
		if (!now && logged && m != seen) { seen = m; return; }
		seen = NULL;
		video_set(m);
		memset(&tv_g_last, 0, sizeof(tv_g_last));
	}
	logged = 1;
	log_info(LS_GCREMOTE, "video mode %s", video_name());
#endif
}

static void init_video(void)
{
	VIDEO_Init();
	PAD_Init();
	video_set(video_pick());
}

/* Stops card activity for good: waits for the operation in progress, then lets
 * the FlippyDrive firmware and the SD library close and flush everything. */
static void stop_cards(void)
{
	ST_LOCK();                                   /* never released */
	if (devices[0].mounted && di_flippy_ok()) flippy_closefrom(1);
	if (!bus_hung[3]) di_to_flippy();             /* the next program finds the FlippyDrive as usual */
	gbpl_stop();
	for (int i = 1; i < NDEV; i++)
		if (devices[i].mounted) { if (devices[i].kind == DEV_MEMCARD) mc_unmount(i); else if (devices[i].kind == DEV_FAT) fat_unmount_all(i); }
}

static void do_action(int act)
{
	if (act == ACT_RUN) log_info(LS_GCREMOTE, "starting %s", run_name);
	else log_info(LS_GCREMOTE, act == ACT_REBOOT ? "resetting the console" : "leaving");

	status_text = act == ACT_RUN ? "Starting another program" : act == ACT_REBOOT ? "Resetting" : "Leaving";
	network_ready = 0;
	if (saves_writing > 0 && !leave_force) {      /* never cut a save write short: the cartridge or card could be left half written (a hold or FORCE says it is meant) */
		log_info(LS_GCREMOTE, "waiting for a save write to finish first (hold START for 5 seconds to leave anyway)");
		status_text = "Finishing a save write...";
		u32 held_since = 0;
		while (saves_writing > 0) {   /* no fixed limit: a Game Boy save change can take far more than 10 minutes */
			VIDEO_WaitVSync();
			maybe_draw();
			PAD_ScanPads();
			if (PAD_ButtonsHeld(0) & PAD_BUTTON_START) {
				if (!held_since) held_since = now_ms() ? now_ms() : 1;
				else if (now_ms() - held_since >= 5000) {
					log_err(LS_GCREMOTE, "leaving while a save write was running: the save may be cut short or half written");
					break;
				}
			} else held_since = 0;
		}
		status_text = act == ACT_RUN ? "Starting another program" : act == ACT_REBOOT ? "Resetting" : "Leaving";
	}
	quitting = 1;                 /* sessions say goodbye and close their connections */
	smb_stop();
	/* wait (up to 5 s) until every session has really closed, so clients notice at once */
	for (int i = 0; i < 300; i++) {
		int busy = 0;
		for (int k = 0; k < MAX_SESSIONS; k++) busy += sessions[k].active;
		for (int k = 0; k < MAX_SSH; k++) busy += sshs[k].active;
		busy += smb_running + stage_busy();
		if (!busy && i >= 30) break;
		VIDEO_WaitVSync();
		maybe_draw();
	}
	stop_cards();
	draw_screen();

	if (act == ACT_RUN) {
		/* argv[0] in gcremote's own naming ("flippy:/Apps/x.dol"), which main() understands */
		char argv0[PATH_MAX_LEN + 8];
		const char *slash = strchr(run_name + 1, '/');
		snprintf(argv0, sizeof(argv0), "%.*s:%s", slash ? (int)(slash - run_name - 1) : 0, run_name + 1, slash ? slash : "/");
		run_dol(run_image, run_len, argv0);              /* does not return when it works */
	}
#ifndef GCREMOTE_HOST
	dvd_leave();                                         /* the console restarts: the FlippyDrive restarts first */
#endif
	if (act == ACT_REBOOT) SYS_ResetSystem(SYS_HOTRESET, 0, 0);
	exit(0);
}

/* keeps the screen up for ms; START leaves to the loader */
static void wait_or_leave(u32 ms)
{
	u32 t0 = now_ms();
	while (now_ms() - t0 < ms) {
		VIDEO_WaitVSync();
		maybe_draw();
		PAD_ScanPads();
		if (PAD_ButtonsDown(0) & PAD_BUTTON_START) do_action(ACT_EXIT);
	}
}

/* The Broadband Adapter answers its EXI ID (channel 0, device 2) like libogc2's own driver checks it. */
#ifdef GCREMOTE_HOST
static int bba_present(void) { return shim_bba_present(); }
#else
static int bba_present(void)
{
	u32 id = 0;
	return EXI_GetID(EXI_CHANNEL_0, EXI_DEVICE_2, &id) && id == 0x04020200;
}
#endif

#define NET_GRACE 10                     /* seconds without a Broadband Adapter before other adapters get their one try */

/* Brings the network up; nothing else can run without it. libogc2's if_config sets its "started" flag before it
 * can fail, so a second call after -1 returns 0 although nothing was set up (and gcremote would run with address
 * 0.0.0.0): it is called exactly ONCE, when the Broadband Adapter answers its ID (looked for every second). Other
 * adapters (W5500, ...) cannot be seen that way: if no Broadband Adapter shows within NET_GRACE seconds, the one
 * call is made anyway. If that fails, the message stays and only START (leave) works: restart with the adapter in.
 * if_config returns -2 when the adapter is there but nobody answered DHCP: then the interface exists and lwIP keeps
 * asking by itself, so only the address is waited for. */
static void network_up(char *netmask, char *gateway)
{
	static char status[96];
	int called = 0;
	if (atomic_load(&late_on_bus[0]) > 0) {                         /* the Broadband Adapter shares the EXI channel of slot A, whose start check was given up and still runs */
		log_warning(WARN_NETWORK, LS_NETWORK, "waiting for slot A to answer, the adapter shares its bus");
		status_text = "Waiting for slot A to answer";
		draw_screen();
		while (atomic_load(&late_on_bus[0]) > 0) wait_or_leave(500);
	}
	for (int attempt = 1;; attempt++) {
		s32 r = -1;
		int fresh = 0;
		if (!called && (bba_present() || attempt >= NET_GRACE)) {
			called = 1;
			fresh = 1;
			r = if_config(localip, netmask, gateway, cfg.dhcp);
			if (r >= 0) return;
		}
		/* the one try is made: without an answer nothing more happens until gcremote starts again, so no counter */
		if (r == -2) snprintf(status, sizeof(status), "No answer from the router (cable?)");
		else if (called) snprintf(status, sizeof(status), "No network adapter: connect it and start again");
		else snprintf(status, sizeof(status), "Looking for a network adapter");
		status_text = status;
		if (attempt == 1 || fresh) log_warning(WARN_NETWORK, LS_NETWORK, "%s", status);
		draw_screen();
#ifndef GCREMOTE_HOST
		if (r == -2) {
			struct in_addr a;
			while (!(a.s_addr = net_gethostip())) wait_or_leave(1000);
			inet_ntoa_r(a, localip, sizeof(localip));                 /* the gateway is not known this way: DNS needs [network] dns */
			gateway[0] = 0;
			return;
		}
#endif
		wait_or_leave(1000);
	}
}

static void flippy_index_warm(void)
{
	if (!flippy_index_warming) return;
	u64 started = gettime();
	const char *partial = NULL;
	char path[PATH_MAX_LEN] = "/";
	flippy_index_dir *walk = NULL;
	int next_file = 0;
	ST_LOCK();
	unsigned generation = flippy_index_gen;
	for (;;) {
		if (generation != flippy_index_gen || flippy_open_files || xfers_active() || saves_writing || quitting || pending_action) {
			partial = "interrupted by other work";
			break;
		}
		if (diff_msec(started, gettime()) >= FLIPPY_SCAN_MS) {
			partial = "startup time limit";
			break;
		}
		if (!flippy_index_find(path)) {
			dirlist list = {0};
			int r = flippy_list_live(path, &list, started);
			if (r == -2) partial = "startup scan limit";
			else if (r) partial = r < 0 ? "not enough memory" : reason_text(r);
			else if (!flippy_index_store(path, &list)) partial = "index memory limit";
			free(list.e);
			if (partial) break;
		}

		if (!walk) walk = flippy_dirs;
		int more = 0;
		while (walk) {
			if (next_file == walk->count) { walk = walk->next; next_file = 0; continue; }
			const flippy_index_entry *e = &walk->files[next_file++];
			if (!e->isdir) continue;
			const char *dir = flippy_index_strings(walk);
			if (snprintf(path, sizeof(path), "%s%s%s", dir, dir[1] ? "/" : "", dir + e->name) >= (int)sizeof(path)) {
				partial = "folder path too long";
				break;
			}
			if (!flippy_index_find(path)) { more = 1; break; }
		}
		if (!more) break;
		ST_UNLOCK();
		usleep(1000);
		ST_LOCK();
	}
	unsigned dirs = 0, entries = 0;
	for (flippy_index_dir *d = flippy_dirs; d; d = d->next) { dirs++; entries += (unsigned)d->count; }
	size_t bytes = flippy_index_bytes;
	flippy_index_warming = 0;
	ST_UNLOCK();
	char elapsed[24], size[24];
	log_info(DEVN_FLIPPY, "indexed %u folders and %u entries in %s (%s%s%s)", dirs, entries,
	         fmt_time(elapsed, diff_msec(started, gettime())), fmt_size(size, bytes),
	         partial ? ", lazy cache for the rest: " : ", complete", partial ? partial : "");
}

/* A disc check that was asked for (A on Status, rescan, a closed lid seen while the drive had the bus).
 * The drive never gets the bus just to watch the lid: on real hardware it spins the disc up every time. */
static void dvd_probe_idle(void)
{
	if (dvd_probe != DVD_PROBE_QUEUED || !devices[DVD_DEV].mounted || dvd_dead || pending_action || xfers_active() || saves_writing ||
	    ST_TRYLOCK() != 0) return;
	if (!dev_handles[DVD_DEV] && disc_free() && dvd_lid_settled() && (!dvd_needs_bus() || !dvd_enter())) {
		dvd_check_media();                                            /* an open lid cancels the check */
		if (dvd_probe == DVD_PROBE_QUEUED) {
			atomic_store(&dvd_probe, DVD_PROBE_ACTIVE);
			log_info(DEVN_DISC, "checking the disc");
			dvd_refresh(1);
			atomic_store(&dvd_probe, DVD_PROBE_IDLE);
		}
	}
	ST_UNLOCK();
}

/* Names, the clock, backups and idle media checks share one background thread. */
static int bg_running;                     /* the background thread started: it does the full rescan, the main thread only x_check_removed */
static void *background_thread(void *arg)
{
	s32 nb = cfg.netbios ? udp_open(NBNS_PORT) : -1;
	if (cfg.netbios && nb < 0) log_warn(LS_NETBIOS, "port 137 not available");
	nbns_state = !cfg.netbios ? 0 : nb < 0 ? -1 : 1;
	flippy_index_warm();
	stage_cleanup();
	u32 next_clock = 0, next_pcb = now_ms() + 600000;
	while (!quitting) {
		gba_retry_refresh();
		dvd_probe_idle();
		/* Looking for swapped cards and replacing the running file are slow and may stop on a device that does not answer: here, not on the
		 * main thread, which keeps the TV and the START button going */
		if (diff_msec(last_rescan, gettime()) >= RESCAN_MS && st_lock_wait(500) == 0) {   /* waits its turn between two blocks of a copy */
			x_rescan(0);                         /* swapped cards show up without anyone listing / */
			ST_UNLOCK();
		}
		update_tick();
		if (cfg.clock_sync && (s32)(now_ms() - next_clock) >= 0)
			next_clock = now_ms() + (clock_sync() ? 30 : 6 * 3600) * 1000u;   /* again in 30 s while offline */
		if (tz_retry_at && (s32)(now_ms() - tz_retry_at) >= 0) tz_retry();      /* the time zone lookup failed: once a minute until it works */
		update_poll();
		leftover_tick();
		int slicing = stage_tick();                      /* the move of a staged disc copy: a thread of its own, or slices here */
		if (pcb_due || (s32)(now_ms() - next_pcb) >= 0) {
			pcb_due = 0;
			pcb_run();
			next_pcb = now_ms() + 600000;                /* waiting copies are tried every 10 minutes */
		}
#ifndef GCREMOTE_HOST
		status_refresh();                                /* free space for the status page, off the main thread */
#endif
		if (nb >= 0) nbns_poll(nb, slicing ? 0 : 1000);  /* while it moves in slices the round does not wait */
		else if (!slicing) usleep(200000);
	}
	return NULL;
}

#ifndef GCREMOTE_HOST
/* The first look at the devices, one device at a time on a helper thread, so a device that never answers cannot stop
 * the start (a console without a FlippyDrive froze on "Checking storage devices", 8 Dec 2026). The TV names the device
 * being checked and keeps drawing; one that does not answer in time is skipped for this run. START leaves.
 *
 * A skipped check may still run: its thread is let go (detached, its stack stays), the device and every other device
 * on the same bus are marked dead (nothing touches them again, not even the rescan), and when the check ends by itself
 * it undoes what it mounted (probe_one). While one still runs the rescan leaves its bus alone, and the network waits when
 * the adapter's bus is the one that hangs. */
static atomic_int probe_res[NDEV];         /* 0 still checking, 1 found, 2 not found, 3 given up by the start (the thread cleans up) */
static atomic_uint probe_drive_date;       /* what the disc interface answered at start (di_take_back), 0 = nothing */

/* the EXI channel a device sits on: 0 slot A, 1 slot B, 2 serial port 2, 3 the DVD interface, 4 none */
static int probe_bus(int i)
{
	return (i == 1 || i == 4 || i == 7) ? 0 : (i == 2 || i == 5 || i == 8) ? 1 : (i == 3 || i == 9) ? 2 : (i == 0 || i == 6 || devices[i].kind == DEV_DVD) ? 3 : 4;
}

/* the adapter in serial port 1 kept interrupting (exiguard.c): the devices in slot A that would unmask its line again
 * are not started (memory card and MMCE register an EXI callback for channel 0, the SD driver does not) */
static void serial1_check(void)
{
	static int done;
	if (done || !exig_serial_port1_noisy()) return;
	done = 1;
	dev_dead[4] = dev_dead[7] = 1;
	log_warn(LS_NETWORK, "serial port 1 adapter keeps interrupting, %s and %s are not used until the next start", DEVN_MEMCARD_A, DEVN_MMCE_A);
}

static void probe_mark_bus_dead(int bus)
{
	for (int k = 0; k < NDEV; k++) {
		if (probe_bus(k) != bus || bus >= 4) continue;
		dev_dead[k] = 1;
		if (devices[k].mounted) {      /* found before the bus hung: its reads would wait on the bus with st_lock held. Let go without touching the bus (no unmount, no flush) */
			devices[k].mounted = 0;
			log_warn(devices[k].folder, "not used until the next start, a device on the same bus did not answer");
		}
	}
}

/* a check that was given up and ended by itself: what it mounted is taken away again, the device stays dead */
static void probe_undo_late(int i)
{
	ST_LOCK();
	if (devices[i].kind == DEV_FAT) {
		DISC_INTERFACE *io = devices[i].iface();
		fat_unmount_all(i);
		if (io) io->shutdown(io);
	} else if (devices[i].kind == DEV_MEMCARD) mc_unmount(i);
	devices[i].mounted = 0;
	ST_UNLOCK();
}

static void *probe_one(void *arg)
{
	int i = (int)(intptr_t)arg, ok;
	if (i == 0) {
		u32 date = di_take_back();
		atomic_store(&probe_drive_date, date);
		if (date && date != DI_DATE_FLIPPY) { DVD_Init(); ok = 0; }          /* a drive that is not a FlippyDrive: libogc2's own inquiry (10 s, then a reset) is not needed */
		else ok = flippy_init() == FLIPPY_RESULT_OK;
	}
	else if (i == 6 && atomic_load(&probe_drive_date) && atomic_load(&probe_drive_date) != DI_DATE_GCLOADER) ok = 0;   /* its startup would wait for a drive that is not there */
	else if (devices[i].kind == DEV_FAT) ok = !probe_block(i) && fat_try_mount(i);
	else ok = mc_try_mount(i);
	int expect = 0;
	if (!atomic_compare_exchange_strong(&probe_res[i], &expect, ok ? 1 : 2)) {     /* the start gave up on this check */
		if (ok) probe_undo_late(i);
		atomic_fetch_sub(&late_on_bus[probe_bus(i)], 1);
	}
	return NULL;
}

/* START while a check runs: it gets a moment to end, then a command it has on the DVD interface is given up, so no
 * transfer is in flight when gcremote leaves */
static void probe_leave(int i)
{
	u32 t0 = now_ms();
	while (atomic_load(&probe_res[i]) == 0 && now_ms() - t0 < 3000) usleep(10000);
	if (atomic_load(&probe_res[i]) == 0 && probe_bus(i) == 3) di_abort();
	do_action(ACT_EXIT);
}

static void probe_devices_guarded(void)
{
	dvmRegisterFsDriver(&g_vfatFsDriver);
	dvmRegisterFsDriver(&g_exfatFsDriver);
	PAD_ScanPads();                                      /* so a button already held at start is not taken for a new press */
	int bus_dead[5] = { 0 };
	static char status[64];
	for (int pass = 0; pass < 2; pass++)                 /* FlippyDrive and SD cards first, then memory cards (probe_block needs them in that order) */
		for (int i = 0; i < NDEV; i++) {
			int kind = devices[i].kind;
			if (pass == 0 ? !(kind == DEV_FLIPPY || kind == DEV_FAT) : kind != DEV_MEMCARD) continue;
			if (bus_dead[probe_bus(i)]) { dev_dead[i] = 1; probe_incomplete = 1; continue; }
			serial1_check();
			if (dev_dead[i]) { probe_incomplete = 1; continue; }   /* serial port 1 keeps interrupting (serial1_check) */
			if (i != 0 && probe_block(i)) continue;
			snprintf(status, sizeof(status), "Checking %s", devices[i].folder);
			status_text = status;
			draw_screen();
			atomic_store(&probe_res[i], 0);
			/* its own thread, collected again when it is done: libogc2 has only 16 threads (start_thread's never end) */
			lwp_t th = LWP_THREAD_NULL;
			void *stk = memalign(32, 64 * 1024);
			int made = stk && LWP_CreateThread(&th, probe_one, (void *)(intptr_t)i, stk, 64 * 1024, 50) == 0;
			if (!made) {                                  /* never run the check here: it is the one that may not return */
				free(stk);
				log_err(devices[i].folder, "could not start the check, skipped until the next start");
				dev_dead[i] = 1;
				probe_incomplete = 1;
				continue;
			}
			u32 t0 = now_ms(), limit = (i == 0 || i == 6) ? 18000 : 8000;      /* a missing drive takes libogc2's inquiry about 14 s */
			u32 shown = 0;
			int skipped = 0;
			while (!atomic_load(&probe_res[i])) {
				VIDEO_WaitVSync();
				PAD_ScanPads();
				u32 down = PAD_ButtonsDown(0);
				if (down & PAD_BUTTON_START) probe_leave(i);
				u32 el = now_ms() - t0;
				if (el > limit) {
					int expect = 0;
					if (atomic_compare_exchange_strong(&probe_res[i], &expect, 3)) { skipped = 1; break; }
					break;                                /* it ended just now */
				}
				if (el / 1000 != shown) {
					shown = el / 1000;
					snprintf(status, sizeof(status), "Checking %s %us", devices[i].folder, (unsigned)shown);
					draw_screen();
				} else maybe_draw();
			}
			if (skipped) {                                /* its thread and stack stay: the check may still be running */
				atomic_fetch_add(&late_on_bus[probe_bus(i)], 1);
				LWP_DetachThread(th);
				probe_incomplete = 1;
				bus_hung[probe_bus(i)] = 1;
				bus_dead[probe_bus(i)] = 1;              /* its check may still hold the bus: leave the other devices on it alone */
				probe_mark_bus_dead(probe_bus(i));         /* also the ones checked before it: the rescan would look at them */
				log_err(devices[i].folder, "did not answer, skipped until the next start");
				continue;
			}
			LWP_JoinThread(th, NULL);
			free(stk);
			devices[i].mounted = atomic_load(&probe_res[i]) == 1;
		}
	last_rescan = gettime();
}
#endif

int main(int argc, char **argv)
{
	dev_order_build();
	LWP_MutexInit(&log_lock, false);
	LWP_MutexInit(&st_lock, true);
	LWP_MutexInit(&sess_lock, false);
	LWP_MutexInit(&aio_lock, false);
	LWP_MutexInit(&web_lock, false);
	LWP_SemInit(&aio_wake, 0, 64);
	{ lwp_t th; start_thread(&th, aio_thread, NULL, 64 * 1024, "the device worker"); }
	init_video();
	log_info(LS_GCREMOTE, "v%s%s (%s) started", VERSION, BUILD_MARK, GIT_HASH);
	boot_time = gettime();
	status_text = "Checking storage devices";
	draw_screen();
#ifndef GCREMOTE_HOST
	{
		u32 sp1 = exig_quiet_serial_port1();     /* before any probe: a Broadband Adapter that holds its interrupt froze the start (8 Dec 2026) */
		if (sp1 && sp1 != 0xFFFFFFFFu) { char hx[12]; log_info(LS_NETWORK, "serial port 1 holds a device with ID %s", fmt_hex(hx, sp1, 8)); }
		usleep(20000);                           /* an adapter that keeps interrupting shows within this */
		serial1_check();
	}
#endif
	if (argc > 0 && argv && argv[0]) {
		snprintf(launch_path, sizeof(launch_path), "%s", argv[0]);
		/* gcremote's own folder and short names ("sdcard-a:/..."), then Swiss' (sdc: = SD2SP2, fldrv:,
		 * gcldr:, mcpa: mcpb: mcpc: = MMCE) and libogc's (carda: cardb: sd:) */
		static const struct { const char *prefix; int dev; } other[] = {
			{ "sdc:", 3 }, { "sd:", 3 }, { "fldrv:", 0 }, { "gcldr:", 6 }, { "mcpa:", 7 }, { "mcpb:", 8 }, { "mcpc:", 9 },
			{ "carda:", 1 }, { "cardb:", 2 },
		};
		const char *a0 = argv[0];
		for (int i = 0; i < NDEV && launch_dev < 0; i++) {
			int fl = strlen(devices[i].folder);
			if ((!strncasecmp(a0, devices[i].folder, fl) && a0[fl] == ':')) launch_dev = i;
		}
		size_t plen = 0;
		if (launch_dev >= 0 && !strncasecmp(a0, devices[launch_dev].folder, strlen(devices[launch_dev].folder)) && a0[strlen(devices[launch_dev].folder)] == ':') plen = strlen(devices[launch_dev].folder) + 1;
		for (unsigned i = 0; i < sizeof(other) / sizeof(other[0]) && launch_dev < 0; i++)
			if (!strncmp(a0, other[i].prefix, strlen(other[i].prefix))) { launch_dev = other[i].dev; plen = strlen(other[i].prefix); }
		if (launch_dev >= 0 && plen) snprintf(launch_text, sizeof(launch_text), "/%s%s%s", devices[launch_dev].folder, a0[plen] == '/' ? "" : "/", a0 + plen);
		else snprintf(launch_text, sizeof(launch_text), "%s", a0);
	}
#ifdef GCREMOTE_HOST
	probe_devices();
#else
	probe_devices_guarded();
#endif
	{
		int n = 0;
		for (int i = 0; i < NDEV; i++)                            /* what the first look found: one line per device, like a card put in later */
			if (devices[i].mounted && devices[i].kind != DEV_DVD && devices[i].kind != DEV_GBA) { log_info(devices[i].folder, "found"); n++; }
		if (!n) log_info(LS_GCREMOTE, "no storage device found");
	};

	status_text = "Reading settings";                   /* every step names itself: a hang shows where (8 Dec 2026) */
	draw_screen();
	conf_init();
	status_text = "Setting the video mode";
	draw_screen();
	video_apply(1);
	status_text = "Checking for updates";
	draw_screen();
	update_startup();
	status_text = "Checking the disc drive";
	draw_screen();
	devices[DVD_DEV].mounted = cfg.disc && !devices[6].mounted && !bus_hung[3] && dvd_hw_present();
	if (devices[DVD_DEV].mounted) dvd_check_media();
	int read_sectors = cfg.sd_sectors ? cfg.sd_sectors : 64;
	if (read_sectors != sd_page_sectors) {                 /* mount conservatively before config.ini, then try the requested size */
		sd_page_sectors = read_sectors;
		static char remount_status[64];
		ST_LOCK();
		for (int i = 1; i < NDEV; i++) {
			if (devices[i].kind != DEV_FAT || !devices[i].mounted) continue;
			snprintf(remount_status, sizeof(remount_status), "Reading %s with %d sectors at a time", devices[i].folder, read_sectors);   /* a card that fails with the bigger size is tried again: the TV says where it is */
			status_text = remount_status;
			draw_screen();
			fat_unmount_all(i);
			devices[i].mounted = fat_try_mount(i);
		}
		ST_UNLOCK();
		log_info(LS_SETTINGS, "SD cards are read %d sectors at a time", sd_page_sectors);
	}

	status_text = "Starting cartridge reader";
	draw_screen();
	gba_start();
	status_text = cfg.dhcp ? "Starting network adapter (DHCP)" : "Starting network adapter (fixed address)";
	draw_screen();
	char netmask[16] = {0}, gateway[16] = {0};
	if (!cfg.dhcp) {
		snprintf(localip, sizeof(localip), "%s", cfg.address);
		snprintf(netmask, sizeof(netmask), "%s", cfg.netmask);
		snprintf(gateway, sizeof(gateway), "%s", cfg.gateway);
	}
	network_up(netmask, gateway);
	log_warning_resolved(WARN_NETWORK);
	for (unsigned i = 1; i <= 4; i++) {                                        /* the first interface that is not the loopback */
		char nm[8];
		if (if_indextoname(i, nm) && strncmp(nm, "lo", 2)) { snprintf(net_adapter, sizeof(net_adapter), "%s", tv_adapter_name(nm)); break; }
	}
	snprintf(net_gateway, sizeof(net_gateway), "%s", gateway);
	network_ready = 1;
	log_info(LS_NETWORK, "up, address %s, gateway %s", localip, gateway);
	log_info(LS_NETWORK, "adapter %s", net_adapter);
	log_info(LS_GCREMOTE, "started from %s", launch_text);
	netextra_start(gateway);

	for (int i = 0; i < MAX_SESSIONS && cfg.ftp; i++) {
		session *s = &sessions[i];
		s->id = i + 1;
		s->svc = "FTP";
		s->pasv = -1;
		s->buf = memalign(32, IO_SIZE);
		s->buf2 = memalign(32, IO_SIZE);
		s->fi = memalign(32, sizeof(flippyfileinfo));
		s->fi2 = memalign(32, sizeof(flippyfileinfo));
		LWP_SemInit(&s->wake, 0, 1);
		start_thread(&s->thread, session_thread, s, 128 * 1024, "an FTP worker");
	}
	lwp_t th;
	if (cfg.ftp) start_thread(&th, accept_thread, NULL, 32 * 1024, "the FTP listener");
	if (cfg.ssh) ssh_start();
	if (cfg.smb) smb_start();
	flippy_index_warming = devices[0].mounted;
	bg_running = !start_thread(&th, background_thread, NULL, 256 * 1024, "the background work");        /* HTTPS (update check and install) needs as much as an SSH worker */
	log_info(LS_SERVICES, "FTP %s, SSH %s, SMB %s", cfg.ftp ? "on" : "off", cfg.ssh ? "on" : "off", cfg.smb ? "on" : "off");
	if (cfg.remote_pad) log_info(LS_REMOTE_PAD, "on");

	for (;;) {
		VIDEO_WaitVSync();
		maybe_draw();
		PAD_ScanPads();
		static u32 vpad_prev;
		u32 vheld = vpad_held(), vdown = vheld & ~vpad_prev;                       /* the remote pad (pad_impl.h) is OR-ed with controller 1: the same edges and held keys */
		vpad_prev = vheld;
		u32 down = PAD_ButtonsDown(0) | vdown, held = PAD_ButtonsHeld(0) | vheld;
		(void)held;
#ifndef GCREMOTE_HOST
		int retry = cart_retry_input(!lk.open && !menu_open && !tv_update_ask, down);
		int owner = retry ? -1 : tv_key_owner(lk.open, menu_open, tv_page == TV_PAGE_MAIN && (down & PAD_BUTTON_Y));
		int sy = PAD_StickY(0), sx = PAD_StickX(0);
		u32 stick = (sy > 40 ? PAD_BUTTON_UP : sy < -40 ? PAD_BUTTON_DOWN : 0) |
		            (sx > 40 ? PAD_BUTTON_RIGHT : sx < -40 ? PAD_BUTTON_LEFT : 0);
		if (owner == TV_OWN_MENU) {
			down |= menu_navigation(held | stick);
			if (zone_item >= 0) { if (down) { zone_key(down); draw_screen(); } }
			else if (keyboard.item >= 0) { if (keyboard_key(down, held)) draw_screen(); }
			else {
				menu_key(down, tv_cur.menu_rows, tv_cur.menu_total, tv_cur.menu_sel0);
				if (down) draw_screen();
			}
		}
		else if (!retry) { menu_navigation(0); leave_key(down, held); }
#else
		if (!cart_retry_input(1, down) && (down & PAD_BUTTON_START)) request_action(ACT_EXIT, NULL, 0, NULL);
#endif
#ifndef GCREMOTE_HOST
		if (owner == TV_OWN_PAGE) {                                           /* B hides the update notice on the home page; X and B change the page (5.5, 5.7) */
			int key = (down & PAD_BUTTON_B) ? TV_KEY_B : (down & PAD_BUTTON_A) ? TV_KEY_A : (down & PAD_BUTTON_X) ? TV_KEY_X : (down & PAD_TRIGGER_Z) ? TV_KEY_Z : TV_KEY_OTHER;
			if (tv_page == TV_PAGE_STATUS && key == TV_KEY_A) {
				dvd_request_probe();
				draw_screen();
			}
			if (tv_clear_key(tv_page, key)) {                                 /* Z on the status page: the counts, the last error and warning and the blinking box are cleared */
				LWP_MutexLock(log_lock);
				log_last_err[0] = log_last_warn[0] = 0; log_last_err_s = log_last_warn_s = 0;
				atomic_store(&log_err_count, 0); atomic_store(&log_warn_count, 0);
				log_pending_warn = 0;
				LWP_MutexUnlock(log_lock);
				err_seen = 0;
				draw_screen();
			}
			int r = tv_update_key(&tv_update_ask, &update_tv_later, update_offer[0] != 0, tv_page == TV_PAGE_MAIN ? TV_UPD_MAIN : TV_UPD_OTHER, key);
			if (r == TV_UPD_CONSUMED) draw_screen();
			else if (key == TV_KEY_X || key == TV_KEY_B) {
				int np = tv_page_key(tv_page, key);
				if (np != tv_page) {
					tv_page = np;
					if (np == TV_PAGE_LOG) tv_sc.back = 0;                    /* the log page starts at the newest entries */
					if (np == TV_PAGE_STATUS) status_top = 0;
					draw_screen();
				}
			}
		}
		if (owner == TV_OWN_PAGE && tv_page == TV_PAGE_STATUS) {                        /* the status page scrolls when it does not fit: D-pad one row, left and right one page, C-stick one row */
			static u32 stick_was;
			int page = tv_cur.status_rows > 1 ? tv_cur.status_rows - 1 : 1;
			int scroll_y = abs(sy) > 40 ? sy : PAD_SubStickY(0), move = 0;
			if (down & PAD_BUTTON_UP) move -= 1;
			if (down & PAD_BUTTON_DOWN) move += 1;
			if (down & PAD_BUTTON_LEFT) move -= page;
			if (down & PAD_BUTTON_RIGHT) move += page;
			if (abs(scroll_y) > 40) { if (!stick_was || now_ms() - stick_was >= 150) { move += scroll_y > 0 ? -1 : 1; stick_was = now_ms() ? now_ms() : 1; } }
			else stick_was = 0;
			if (move) {
				int max = tv_cur.status_total > tv_cur.status_rows ? tv_cur.status_total - tv_cur.status_rows : 0;
				status_top += move;
				if (status_top > max) status_top = max;
				if (status_top < 0) status_top = 0;
				draw_screen();
			}
		}
		if (owner == TV_OWN_PAGE && tv_page == TV_PAGE_LOG) {                           /* scroll back through the log: only on the log page */
			int stick_active = abs(sx) > 40 || abs(sy) > 40;
			tv_input in = { .up = !!(held & PAD_BUTTON_UP), .down = !!(held & PAD_BUTTON_DOWN),
			                .left = !!(held & (PAD_BUTTON_LEFT | PAD_TRIGGER_L)), .right = !!(held & (PAD_BUTTON_RIGHT | PAD_TRIGGER_R)),
			                .stick_y = stick_active ? sy : PAD_SubStickY(0), .stick_x = stick_active ? sx : PAD_SubStickX(0) };
			if (tv_scroll_keys(&tv_sc, &in, now_ms(), tv_cur.log_rows > 1 ? tv_cur.log_rows - 1 : 1)) draw_screen();
		}
		if (!retry && tv_status_visible(tv_page, menu_open, lk.open, tv_g.cols, tv_g.rows)) atomic_store(&status_seen_ms, now_ms() ? now_ms() : 1);   /* the background thread reads free space while this is fresh */
#endif
#ifndef GCREMOTE_HOST
		if (lk.open) {
			static u32 leave_drawn;
			static int last_x = -1, last_s = -1;
			if (xfers_active() != last_x || saves_writing != last_s || now_ms() - leave_drawn >= 200) {
				last_x = xfers_active(); last_s = saves_writing; leave_drawn = now_ms();
				draw_screen();
			}
		}
		if (menu_notice_until && (s32)(now_ms() - menu_notice_until) >= 0) {      /* the "Transfers running" line has been shown for 5 seconds */
			menu_notice_until = 0;
			if (menu_msg == menu_busy_msg || menu_msg == menu_saved_msg || menu_msg == menu_putback_msg) { menu_msg = ""; draw_screen(); }
		}
		if (tv_update_ask && now_ms() - tv_update_ask_since >= 10000) { tv_update_ask = 0; draw_screen(); }      /* 10 seconds without the second A cancel the ask */
		vconfirm_tick();
#endif
		{
			static u64 video_checked;
			if (diff_msec(video_checked, gettime()) >= 250) {     /* the digital AV port plugged in or out */
				video_checked = gettime();
				GXRModeObj *was = rmode;
				video_apply(0);
				if (rmode != was) draw_screen();
			}
		}
		{
			/* Cards taken out or swapped are let go here even while the background thread is busy with something slow; it
			 * finds and mounts cards. Without that thread the whole look runs here. */
			static u64 removed_checked;
			if (diff_msec(removed_checked, gettime()) >= RESCAN_MS && ST_TRYLOCK() == 0) {
				removed_checked = gettime();
				if (bg_running) x_check_removed();
				else x_rescan(0);
				ST_UNLOCK();
			}
		}
		if (pending_action) do_action(pending_action);
	}
	return 0;
}
