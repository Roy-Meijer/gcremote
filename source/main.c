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
#include <ogc/timesupp.h>
#include <network.h>
#include <fat.h>
#include <sdcard/gcsd.h>
#include <ogc/dvd.h>
#include <ogc/mmce.h>
#include "flippy.h"

/* While the real drive has the disc bus (a disc in use, dvd_impl.h), FlippyDrive calls are
 * refused; the bus goes back once the disc has been idle a while (main loop). */
static int di_flippy_ok(void);
static int disc_has_bus(void);
static int disc_free(void);
static void di_idle_tick(void);
#ifndef GCREMOTE_HOST
static void di_take_back(void);
#endif
#define flippy_open(...)      (di_flippy_ok() ? flippy_open(__VA_ARGS__) : FLIPPY_RESULT_LOCKED)
#define flippy_close(...)     (di_flippy_ok() ? flippy_close(__VA_ARGS__) : FLIPPY_RESULT_LOCKED)
#define flippy_pread(...)     (di_flippy_ok() ? flippy_pread(__VA_ARGS__) : FLIPPY_RESULT_LOCKED)
#define flippy_pwrite(...)    (di_flippy_ok() ? flippy_pwrite(__VA_ARGS__) : FLIPPY_RESULT_LOCKED)
#define flippy_opendir(...)   (di_flippy_ok() ? flippy_opendir(__VA_ARGS__) : FLIPPY_RESULT_LOCKED)
#define flippy_readdir(...)   (di_flippy_ok() ? flippy_readdir(__VA_ARGS__) : FLIPPY_RESULT_LOCKED)
#define flippy_closedir(...)  (di_flippy_ok() ? flippy_closedir(__VA_ARGS__) : FLIPPY_RESULT_LOCKED)
#define flippy_mkdir(...)     (di_flippy_ok() ? flippy_mkdir(__VA_ARGS__) : FLIPPY_RESULT_LOCKED)
#define flippy_unlink(...)    (di_flippy_ok() ? flippy_unlink(__VA_ARGS__) : FLIPPY_RESULT_LOCKED)
#define flippy_rename(...)    (di_flippy_ok() ? flippy_rename(__VA_ARGS__) : FLIPPY_RESULT_LOCKED)
#define flippy_closefrom(...) (di_flippy_ok() ? flippy_closefrom(__VA_ARGS__) : FLIPPY_RESULT_LOCKED)
#include "dolrun.h"
#include "format.h"
#include "tvscreen.h"
#include "tvdraw.h"
#include "devnames.h"
#include "logfmt.h"

#define BUILD         "2026-12-05a"
#define VERSION       "0.1"              /* release tags are v<VERSION>; update compares them */
#if defined(__has_include)
#if __has_include("buildinfo.h")
#include "buildinfo.h"                   /* GIT_HASH and BUILD_MARK, written by the Makefile */
#endif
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
#define RESCAN_MS     3000      /* look for inserted/removed cards at most this often */
#define SD_CACHE_PAGES 16
static int sd_page_sectors = 8;  /* sectors per card read; [cards] sd_sectors in config.ini (some adapters fail at 64) */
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
static char ssh_password[64];             /* one password for every service; "" = none (config.ini) */

enum { UPD_OFF, UPD_PROMPT, UPD_AUTO };

typedef struct {                          /* config.ini, see config_impl.h */
	int dhcp;
	char address[16], netmask[16], gateway[16], dns[16];
	int ftp, ssh, smb, smb_guest, netbios, clock_sync;
	int save_backup, mc_replace;          /* [backup] autobackup_saves, [memcard] replace */
	int sd_sectors;
	int disc;
	int gba;
	int gb_player, rom_cache;             /* [gameboy] player: GBPL_OFF / GBPL_GBA / GBPL_GB; [backup] cache_roms */
	int save_keep;                        /* [backup] save_backups_kept: per save, 0 = all */
	int update_mode;                      /* [update] mode: UPD_OFF / UPD_PROMPT / UPD_AUTO */
	int remote_pad;                       /* [security] remote_pad: SITE PAD and the pad command press controller keys; off by default */
	int margin;                           /* [screen] margin: TV_MARGIN_AUTO (-1, `auto`) = per video mode, else the percent of the picture left empty on EACH side, 0..15 */
} settings;

static settings cfg = { 1, "", "255.255.255.0", "", "", 1, 1, 1, 1, 1, 1, 1, 1, 8, 1, 1, 2, 0, 20, 1, 0, TV_MARGIN_AUTO };

#define SOCKET_LIMIT 15            /* lwIP has 16 sockets; one stays free for clock and name queries */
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
static char launch_path[128] = "unknown";
static char launch_text[160] = "unknown";   /* the same as a folder path (/sdcard-a/apps/gcremote/default.dol) for the log and SITE INFO; launch_path stays what the loader gave */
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
static char log_last_err[96], log_last_warn[96];      /* the text of the last error and warning, and the uptime (seconds) when it was said; under log_lock; Z on the status page clears all four */
static unsigned log_last_err_s, log_last_warn_s;

/* Ring entry: level, client, timestamp marker and time, then the sanitised text and newline. The Home page omits the time. */
static void say_level(int level, int client, const char *subject, const char *fmt, va_list ap)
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
	if (level == TV_LV_ERR) atomic_fetch_add(&log_err_count, 1);
	else if (level == TV_LV_WARN) atomic_fetch_add(&log_warn_count, 1);
	LWP_MutexLock(log_lock);
	if (level == TV_LV_ERR || level == TV_LV_WARN) {
		char *dst = level == TV_LV_ERR ? log_last_err : log_last_warn;
		snprintf(dst, sizeof(log_last_err), "%.*s", n > 0 && line[n - 1] == '\n' ? n - 1 : n, line);
		*(level == TV_LV_ERR ? &log_last_err_s : &log_last_warn_s) = (unsigned)(diff_msec(boot_time, gettime()) / 1000);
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
static DISC_INTERFACE *get_io_mmca(void) { return &__io_mmcea; }
static DISC_INTERFACE *get_io_mmcb(void) { return &__io_mmceb; }
static DISC_INTERFACE *get_io_mmc2(void) { return &__io_mmce2; }

/* Indexes 0-5 are used by number in places (probe_block, the FlippyDrive is 0, the GC Loader is 6, and main());
 * new devices go at the end. The order the devices are SHOWN in is a separate table: dev_order[] below,
 * built from DEVN_ORDER in devnames.h. Use it for every list shown to a person. */
static device devices[] = {
	{ "flippy", DEVN_FLIPPY,   DEVL_FLIPPY,   DEV_FLIPPY, NULL,         0 },
	{ "sda",    DEVN_SDCARD_A, DEVL_SDCARD_A, DEV_FAT,    get_io_gcsda, 0 },
	{ "sdb",    DEVN_SDCARD_B, DEVL_SDCARD_B, DEV_FAT,    get_io_gcsdb, 0 },
	{ "sd2",    DEVN_SDCARD_SP2, DEVL_SDCARD_SP2, DEV_FAT, get_io_gcsd2, 0 },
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
static const char *conf_dir = ".gcremote";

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
static int dvd_hw_present(void);
static void mc_unmount(int dev);

/* One lock for all card access. The x_ functions expect it to be held;
 * the v_ functions take it. It is recursive so a slip cannot deadlock. */
static mutex_t st_lock;
#define ST_LOCK()   LWP_MutexLock(st_lock)
#define ST_UNLOCK() LWP_MutexUnlock(st_lock)

/* Scratch structures for short FlippyDrive operations, only used under st_lock. */
static flippydirinfo  g_dir   ATTRIBUTE_ALIGN(32);
static flippyfilestat g_ent   ATTRIBUTE_ALIGN(32);
static flippyfileinfo g_probe ATTRIBUTE_ALIGN(32);
static u64 last_rescan;
static u8 fat_sick[NDEV];                  /* an SD card gave an I/O error: started again at the next look */
static u8 fat_unformatted[NDEV];           /* the card answers, but no FAT or exFAT volume can be mounted on it (shown on the status page only) */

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
static int fat_mount_manual(int dev, DISC_INTERFACE *io)
{
	static u8 sec[512] ATTRIBUTE_ALIGN(32);
	sec_t cand[5];
	int n = 0;

	DCInvalidateRange(sec, sizeof(sec));
	if (!io->readSectors(io, 0, 1, sec)) { log_info(devices[dev].folder, "manual: read sector 0 failed"); return 0; }
	if (sec[510] != 0x55 || sec[511] != 0xAA) { log_info(devices[dev].folder, "manual: no boot signature"); return 0; }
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
		DCInvalidateRange(sec, sizeof(sec));
		if (!io->readSectors(io, cand[c], 1, sec) || sec[510] != 0x55 || sec[511] != 0xAA) {
			log_info(devices[dev].folder, "manual: sector %u unreadable or unsigned", (u32)cand[c]);
			continue;
		}
		const char *fstype = !memcmp(sec + 3, "EXFAT   ", 8) ? "exfat" : "vfat";
		DvmDisc *disc = dvmDiscCreate(io);
		if (!disc) { log_info(devices[dev].folder, "manual: could not open the card as a disc"); return 0; }
		DvmDisc *cached = dvmDiscCacheCreate(disc, SD_CACHE_PAGES, sd_page_sectors);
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
#endif

/* Mount an SD card slot if a usable card is in it. Caller holds st_lock. */
static int fat_try_mount(int dev)
{
	fat_unformatted[dev] = 0;
	DISC_INTERFACE *io = devices[dev].iface();
	if (!io) return 0;
	if (dvmProbeMountDiscIface(devices[dev].name, io, SD_CACHE_PAGES, sd_page_sectors)) {
		if (root_opens(dev)) return 1;
		fat_unmount_all(dev);               /* only an odd partition got mounted: not usable */
	}
#ifndef GCREMOTE_HOST
	if (io->startup(io) && io->isInserted(io)) { int r = fat_mount_manual(dev, io); fat_unformatted[dev] = !r; return r; }
#endif
	return 0;
}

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

/* Notice SD cards that were inserted or pulled out since the last look. Caller holds st_lock. */
static void x_rescan(int force)
{
	u64 now = gettime();
	if (!force && diff_msec(last_rescan, now) < RESCAN_MS) return;
	last_rescan = now;
	for (int i = 1; i < NDEV; i++) {
		if (devices[i].kind == DEV_DVD || devices[i].kind == DEV_GBA) continue;   /* the disc is read on listing; the GBA worker looks after the GBA */
		if (devices[i].kind == DEV_MEMCARD) {
			int present = !probe_block(i) && CARD_Probe(i == 4 ? 0 : 1) > 0;
			if (devices[i].mounted && !present) { mc_unmount(i); devices[i].mounted = 0; log_info(devices[i].folder, "removed"); }
			else if (!devices[i].mounted && present && mc_try_mount(i)) { devices[i].mounted = 1; log_info(devices[i].folder, "found"); }
			continue;
		}
		DISC_INTERFACE *io = devices[i].iface();
		if (devices[i].mounted) {
			if (io && !io->isInserted(io)) {
				fat_unmount_all(i);
				devices[i].mounted = 0;
				log_info(devices[i].folder, "removed");
			} else if (fat_sick[i] || (force && !root_opens(i))) {   /* stuck after an error: start the card again */
				fat_unmount_all(i);
#ifndef GCREMOTE_HOST
				if (io) io->shutdown(io);
#endif
				devices[i].mounted = fat_try_mount(i);
				(devices[i].mounted ? log_warn : log_err)(devices[i].folder, "error, %s", devices[i].mounted ? "started again, it works" : "started again, still not readable");
			}
			fat_sick[i] = 0;
		} else if (!probe_block(i)) {
			u8 was = fat_unformatted[i];
			if (fat_try_mount(i)) {
				devices[i].mounted = 1;
				log_info(devices[i].folder, "found");
			} else if (!was && fat_unformatted[i]) log_info(devices[i].folder, "found, not formatted");
		}
	}
}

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
} vfile;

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
	if (vf->mem) { memcpy(p, vf->mem, vf->size); free(vf->mem); }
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
static int mc_delete(int dev, const char *name);
/* save writes in progress (memory cards, GBA and Game Boy cartridges): a stop, restart or update waits for them to end */
#define SAVE_RESULT_STOPPING 99          /* refused: gcremote is stopping or restarting */
static int save_write_begin(void);       /* 0 = go ahead (every success needs one save_write_end), else SAVE_RESULT_STOPPING */
static void save_write_end(void);

/* the disc drive (dvd_impl.h, included after the listing code) */
#define DVD_GC_SIZE   1459978240ULL          /* a full GameCube disc image */
static u64 dvd_size = DVD_GC_SIZE;
static int flippy_open_files;                /* FlippyDrive files open through the x_ layer */
static int dvd_is_image(const char *name);
static int dvd_read(void *buf, u32 len, u64 off);

static int x_isdir(const char *path)
{
	char rest[PATH_MAX_LEN], fp[PATH_MAX_LEN + 8];
	int dev = split_path(path, rest);
	if (dev == -1) return 1;
	if (dev < 0) return 0;
	if (devices[dev].kind == DEV_FLIPPY) {
		if (!strcmp(rest, "/")) return 1;
		if (flippy_opendir(&g_dir, rest) != FLIPPY_RESULT_OK) return 0;
		flippy_closedir(&g_dir);
		return 1;
	}
	if (!strcmp(rest, "/")) return 1;        /* a mounted card's root; FatFs cannot stat it */
	if (devices[dev].kind == DEV_MEMCARD || devices[dev].kind == DEV_DVD || devices[dev].kind == DEV_GBA) return 0;   /* no folders inside */
	fat_path(dev, rest, fp, sizeof(fp));
	struct stat st;
	return stat(fp, &st) == 0 && S_ISDIR(st.st_mode);
}

/* Size of a regular file, or -1 if there is none at that path. */
static s64 x_filesize(const char *path)
{
	char rest[PATH_MAX_LEN], fp[PATH_MAX_LEN + 8];
	int dev = split_path(path, rest);
	if (dev < 0 || !strcmp(rest, "/") || x_isdir(path)) return -1;
	if (devices[dev].kind == DEV_FLIPPY) {
		if (flippy_open(&g_probe, rest, FLIPPY_FLAG_DEFAULT) != FLIPPY_RESULT_OK) return -1;
		s64 size = g_probe.file.size;
		flippy_close(&g_probe);
		return size;
	}
	if (devices[dev].kind == DEV_MEMCARD) return strchr(rest + 1, '/') ? -1 : mc_filesize(dev, rest + 1);
	if (devices[dev].kind == DEV_DVD) return !strchr(rest + 1, '/') && dvd_is_image(rest + 1) ? (s64)dvd_size : -1;
	if (devices[dev].kind == DEV_GBA) return strchr(rest + 1, '/') ? -1 : gba_filesize(rest + 1);
	fat_path(dev, rest, fp, sizeof(fp));
	struct stat st;
	return stat(fp, &st) == 0 ? (s64)st.st_size : -1;
}

static int x_exists(const char *path)
{
	return x_isdir(path) || x_filesize(path) >= 0;
}

/* Error codes reported to the client: flippy result codes, or 100+errno for the SD library. */
static int x_open(const char *path, vfile *vf, flippyfileinfo *fi, int write, u32 offset)
{
	char rest[PATH_MAX_LEN], fp[PATH_MAX_LEN + 8];
	int dev = split_path(path, rest);
	if (dev < 0 || !strcmp(rest, "/")) return FLIPPY_RESULT_NO_FILE;
	/* A folder is never read, replaced or truncated through a file command.
	 * (Without this, an upload named like an empty folder would delete it.) */
	if (x_isdir(path)) return FLIPPY_RESULT_DENIED;
	vf->dev = dev;
	vf->fd = -1;
	vf->fi = fi;
	vf->mem = NULL;
	vf->mwrite = write;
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
		if (strchr(rest + 1, '/') || !dvd_is_image(rest + 1)) return FLIPPY_RESULT_NO_FILE;
		vf->size = dvd_size;
		return 0;
	}
	if (devices[dev].kind == DEV_FLIPPY) {
		if (write && offset == 0) flippy_unlink(rest);   /* no truncate in the API */
		int r = flippy_open(fi, rest, write ? (FLIPPY_FLAG_DEFAULT | FLIPPY_FLAG_WRITE) : FLIPPY_FLAG_DEFAULT);
		if (r != FLIPPY_RESULT_OK) return r;
		vf->size = fi->file.size;
		flippy_open_files++;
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

static int x_last;                         /* the last FlippyDrive result or errno behind a failed read/write */

static int x_read(vfile *vf, void *buf, u32 len, u32 off)
{
	if (devices[vf->dev].kind == DEV_GBA) return gba_read(vf, buf, len, off);
	if (devices[vf->dev].kind == DEV_MEMCARD) {
		if (!vf->mem || (u64)off + len > vf->size) return -1;
		memcpy(buf, vf->mem + off, len);
		return 0;
	}
	if (devices[vf->dev].kind == DEV_DVD) return dvd_read(buf, len, off) ? -1 : 0;
	if (devices[vf->dev].kind == DEV_FLIPPY)
		return (x_last = flippy_pread(vf->fi, buf, len, off)) == FLIPPY_RESULT_OK ? 0 : -1;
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

static int x_write(vfile *vf, const void *buf, u32 len, u32 off)
{
	if (devices[vf->dev].kind == DEV_MEMCARD || devices[vf->dev].kind == DEV_GBA) {
		if (mem_grow(vf, (u64)off + len)) return -1;            /* bigger than any memory card, or no memory */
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

static int x_close(vfile *vf)
{
	if (devices[vf->dev].kind == DEV_GBA) return gba_close(vf);
	if (devices[vf->dev].kind == DEV_MEMCARD) {
		int r = 0;
		if (vf->mwrite && vf->mem) {
			if (!(r = save_write_begin())) { r = mc_close_write(vf->dev, vf); save_write_end(); }
		}
		free(vf->mem);
		vf->mem = NULL;
		return r;                                /* >0: the save was refused, with a reason code */
	}
	if (devices[vf->dev].kind == DEV_DVD) return 0;
	if (devices[vf->dev].kind == DEV_FLIPPY) {
		flippy_open_files--;
		return flippy_close(vf->fi) == FLIPPY_RESULT_OK ? 0 : -1;
	}
	return close(vf->fd);
}

static int x_mkdir(const char *path)
{
	char rest[PATH_MAX_LEN], fp[PATH_MAX_LEN + 8];
	int dev = split_path(path, rest);
	if (dev < 0 || !strcmp(rest, "/")) return FLIPPY_RESULT_DENIED;
	if (devices[dev].kind == DEV_MEMCARD || devices[dev].kind == DEV_DVD || devices[dev].kind == DEV_GBA) return FLIPPY_RESULT_DENIED;
	if (devices[dev].kind == DEV_FLIPPY) return flippy_mkdir(rest);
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
	if (devices[dev].kind == DEV_MEMCARD) {
		int r = save_write_begin();
		if (r) return r;
		r = mc_delete(dev, rest + 1);
		save_write_end();
		return r;
	}
	if (devices[dev].kind == DEV_DVD) return FLIPPY_RESULT_WRITE_PROTECTED;
	if (devices[dev].kind == DEV_GBA) return gba_delete(rest + 1);
	if (devices[dev].kind == DEV_FLIPPY) return flippy_unlink(rest);
	fat_path(dev, rest, fp, sizeof(fp));
	if (unlink(fp) == 0) return 0;
	if (rmdir(fp) == 0) return 0;
	return 100 + errno;
}

/* ---------- directory listing: collected under the lock, sent without it ---------- */

typedef struct {
	char name[256];
	u8 isdir;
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

/* The FlippyDrive and the disc share one bus: while one is in use the other is not shown */
static int dev_shown(int i)
{
	if (!devices[i].mounted) return 0;
	if (devices[i].kind == DEV_FLIPPY) return !disc_has_bus();
	if (devices[i].kind == DEV_DVD) return disc_free();
	return 1;
}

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
	if (devices[dev].kind == DEV_MEMCARD) return strcmp(rest, "/") ? FLIPPY_RESULT_NO_PATH : mc_listdir(dev, dl);
	if (devices[dev].kind == DEV_DVD) return strcmp(rest, "/") ? FLIPPY_RESULT_NO_PATH : dvd_listdir(dl);
	if (devices[dev].kind == DEV_GBA) return strcmp(rest, "/") ? FLIPPY_RESULT_NO_PATH : gba_listdir(dl);

	if (devices[dev].kind == DEV_FLIPPY) {
		int r = flippy_opendir(&g_dir, rest);
		if (r != FLIPPY_RESULT_OK) return r;
		flippyfilestat *res;
		int fail = 0;
		while (!fail && flippy_readdir(&g_dir, &g_ent, &res) == FLIPPY_RESULT_OK && res == &g_ent) {
			if (!g_ent.name[0] || !strcmp(g_ent.name, ".") || !strcmp(g_ent.name, "..") || !strcmp(g_ent.name, "?")) continue;
			int isdir = g_ent.type == FLIPPY_TYPE_DIR || (g_ent.attributes & FLIPPY_ATTRIBUTE_DIRECTORY);
			u32 fd = g_ent.date;
			if (dirlist_add(dl, g_ent.name, isdir, g_ent.size, ((fd >> 9) & 0x7f) + 1980, (fd >> 5) & 0x0f, fd & 0x1f) < 0)
				fail = 1;
		}
		flippy_closedir(&g_dir);
		return fail ? -1 : 0;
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
	return fail ? -1 : 0;
}

/* ---------- locked versions, for everything outside this section ---------- */

static int v_isdir(const char *path) { ST_LOCK(); int r = x_isdir(path); ST_UNLOCK(); return r; }
static int v_exists(const char *path) { ST_LOCK(); int r = x_exists(path); ST_UNLOCK(); return r; }
static s64 v_filesize(const char *path) { ST_LOCK(); s64 r = x_filesize(path); ST_UNLOCK(); return r; }
static int v_mkdir(const char *path) { ST_LOCK(); int r = x_mkdir(path); ST_UNLOCK(); return r; }
static int v_delete(const char *path) { ST_LOCK(); int r = x_delete(path); ST_UNLOCK(); free_dirty(); return r; }
static int v_listdir(const char *path, dirlist *dl) { ST_LOCK(); int r = x_listdir(path, dl); ST_UNLOCK(); return r; }
static int dvd_dead;                         /* the disc drive stopped answering (dvd_impl.h) */
static void v_rescan(void) { ST_LOCK(); dvd_dead = 0; x_rescan(1); ST_UNLOCK(); }
static int v_open(const char *path, vfile *vf, flippyfileinfo *fi, int write, u32 offset)
{
	ST_LOCK(); int r = x_open(path, vf, fi, write, offset); ST_UNLOCK(); return r;
}
static int v_read(vfile *vf, void *buf, u32 len, u32 off) { ST_LOCK(); int r = x_read(vf, buf, len, off); ST_UNLOCK(); return r; }
static int v_write(vfile *vf, const void *buf, u32 len, u32 off) { ST_LOCK(); int r = x_write(vf, buf, len, off); ST_UNLOCK(); return r; }
static int v_close(vfile *vf) { ST_LOCK(); int r = x_close(vf); ST_UNLOCK(); return r; }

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
static atomic_int server_ready;
static const char *status_text = "Starting";

/* What the main thread should do next; set by SITE commands or the START button. */
enum { ACT_NONE, ACT_EXIT, ACT_REBOOT, ACT_RUN };
static atomic_int pending_action;
static atomic_int saves_writing;              /* save writes running right now */
static int save_write_begin(void)
{
	atomic_fetch_add(&saves_writing, 1);
	if (pending_action) { atomic_fetch_sub(&saves_writing, 1); return SAVE_RESULT_STOPPING; }   /* do_action counts after pending_action is set */
	return 0;
}
static void save_write_end(void) { atomic_fetch_sub(&saves_writing, 1); }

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

#include "gba_impl.h"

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
	LWP_SemInit(&r->done, 0, 1);
	LWP_MutexLock(aio_lock);
	if (aio_tail) aio_tail->next = r; else aio_head = r;
	aio_tail = r;
	LWP_MutexUnlock(aio_lock);
	LWP_SemPost(aio_wake);
}

static int aio_finish(aio_req *r)
{
	LWP_SemWait(r->done);
	LWP_SemDestroy(r->done);
	return r->result;
}

/* ---------- move across cards (copy + delete) ---------- */

static int copy_file_run(session *s, const char *from, const char *to, int xf)
{
	vfile in, out;
	char sz[24];
	char fr[PATH_MAX_LEN], tr[PATH_MAX_LEN];
	int fdev = split_path(from, fr), todev = split_path(to, tr);
	int r = v_open(from, &in, s->fi, 0, 0);
	if (r) return r;
	if (fdev >= 0 && todev >= 0 && devices[fdev].kind == DEV_DVD && devices[todev].kind == DEV_FLIPPY) {
		/* the drive is only reachable while no FlippyDrive file is open: write in 1 MB steps */
		u8 *big = memalign(32, 1 << 20);
		if (!big) { v_close(&in); return FLIPPY_RESULT_NOT_ENOUGH_CORE; }
		for (u64 off = 0; !r && off < in.size; off += 1 << 20) {
			u32 n = in.size - off > (1 << 20) ? 1 << 20 : (u32)(in.size - off);
			if (v_read(&in, big, n, (u32)off)) { r = FLIPPY_RESULT_DISK_ERR; break; }
			xfer_touch(xf);
			r = v_open(to, &out, s->fi2, 1, (u32)off);
			if (r) break;
			if (v_write(&out, big, n, (u32)off)) r = FLIPPY_RESULT_DISK_ERR;
			if (v_close(&out) && !r) r = FLIPPY_RESULT_DISK_ERR;
		}
		free(big);
		v_close(&in);
		if (r) v_delete(to);
		return r;
	}
	r = v_open(to, &out, s->fi2, 1, 0);
	if (r) { v_close(&in); return r; }
	u64 off = 0;
	while (!r && off < in.size) {
		u32 n = (in.size - off) > IO_SIZE ? IO_SIZE : (u32)(in.size - off);
		if (v_read(&in, s->buf, n, (u32)off)) {
			log_c_err(s, LV_COPY " %s failed: card error reading it after %s", from, fmt_size(sz, off));
			r = FLIPPY_RESULT_DISK_ERR;
		} else if (v_write(&out, s->buf, n, (u32)off)) {
			log_c_err(s, LV_COPY " %s failed: card error writing it after %s", to, fmt_size(sz, off));
			r = FLIPPY_RESULT_DISK_ERR;
		}
		xfer_touch(xf);
		off += n;
	}
	v_close(&in);
	int cr = v_close(&out);
	if (cr && !r) r = cr > 0 ? cr : FLIPPY_RESULT_DISK_ERR;
	/* do not leave a half-copied file behind; a memory card save is only written when complete,
	 * and deleting there would remove the save that was already on the card */
	char rest[PATH_MAX_LEN];
	int tdev = split_path(to, rest);
	if (r && !(tdev >= 0 && (devices[tdev].kind == DEV_MEMCARD || devices[tdev].kind == DEV_GBA))) v_delete(to);
	return r;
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
	if (v_exists(to) && devices[d2].kind != DEV_MEMCARD && devices[d2].kind != DEV_GBA) return FLIPPY_RESULT_EXIST;
	return copy_tree(s, from, to, 0, 0);
}

static int do_rename(session *s, const char *from, const char *to)
{
	char r1[PATH_MAX_LEN], r2[PATH_MAX_LEN], f1[PATH_MAX_LEN + 8], f2[PATH_MAX_LEN + 8];
	int d1 = split_path(from, r1), d2 = split_path(to, r2);
	if (d1 < 0 || d2 < 0 || !strcmp(r1, "/") || !strcmp(r2, "/")) return FLIPPY_RESULT_DENIED;
	size_t fl = strlen(from);
	if (!strncasecmp(to, from, fl) && to[fl] == '/') return FLIPPY_RESULT_DENIED;   /* folder into itself */
	if (v_exists(to)) return FLIPPY_RESULT_EXIST;    /* a rename or move never overwrites */
	if (devices[d1].kind == DEV_GBA || devices[d2].kind == DEV_GBA) return FLIPPY_RESULT_DENIED;   /* a cartridge is copied, never moved */
	if (d1 != d2) return copy_tree(s, from, to, 0, 1);  /* across cards: copy, then delete */

	int r;
	if (devices[d1].kind == DEV_MEMCARD) return FLIPPY_RESULT_DENIED;   /* saves keep their own names */
	if (devices[d1].kind == DEV_DVD) return FLIPPY_RESULT_WRITE_PROTECTED;
	ST_LOCK();
	if (devices[d1].kind == DEV_FLIPPY) r = flippy_rename(r1, r2);
	else {
		fat_path(d1, r1, f1, sizeof(f1));
		fat_path(d2, r2, f2, sizeof(f2));
		r = rename(f1, f2) == 0 ? 0 : 100 + errno;
	}
	ST_UNLOCK();
	return r;
}

/* ---------- socket helpers ---------- */

static int send_all(s32 sock, const void *data, int len)
{
	const u8 *p = data;
	while (len > 0) {
		int n = net_send(sock, p, len > 32768 ? 32768 : len, 0);
		if (n <= 0) return -1;
		net_count_tx((unsigned)n);
		p += n;
		len -= n;
	}
	return 0;
}

static void term_line(struct term *t, const char *text);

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
		if (n >= 4 && isdigit((unsigned char)p[0]) && isdigit((unsigned char)p[1]) && isdigit((unsigned char)p[2]) && (p[3] == ' ' || p[3] == '-')) p += 4;
		if (*p == ' ') p++;
		term_line(s->t, p);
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
			if (quitting || s->kick) return 0;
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
		u16 port = PASV_BASE + (pasv_next++ % PASV_RANGE);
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

static s32 accept_data(session *s)
{
	if (s->pasv < 0) return -1;
	fd_set rf;
	FD_ZERO(&rf);
	FD_SET(s->pasv, &rf);
	struct timeval tv = {15, 0};
	if (net_select(s->pasv + 1, &rf, NULL, NULL, &tv) <= 0) {
		close_pasv(s);
		return -1;
	}
	struct sockaddr_in c;
	u32 clen = sizeof(c);
	s32 d = net_accept(s->pasv, (struct sockaddr *)&c, &clen);
	close_pasv(s);
	return d;
}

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
	case FLIPPY_RESULT_DISK_ERR: return "card error";
	case FLIPPY_RESULT_NOT_READY: return "card not ready";
	case FLIPPY_RESULT_NO_FILE: return "no such file";
	case FLIPPY_RESULT_NO_PATH: return "no such folder";
	case FLIPPY_RESULT_INVALID_NAME: return "invalid name";
	case FLIPPY_RESULT_DENIED: return "not allowed";
	case FLIPPY_RESULT_EXIST: return "already exists";
	case FLIPPY_RESULT_NOT_ENOUGH_CORE: return "out of memory";
	case FLIPPY_RESULT_TOO_MANY_OPEN_FILES: return "too many open files";
	case FLIPPY_RESULT_LOCKED: return "busy: the FlippyDrive and the disc share one bus, each is free again 20 s after the other was last used";
	case MC_RESULT_NO_BACKUP: return "could not make a backup of the old save, so nothing was changed";
	case GBA_RESULT_INUSE: return "another transfer is changing this save, try again when it is done";
	case GBA_RESULT_BUSY: return "the cartridge is being read, try again when that is done";
	case GBA_RESULT_SIZE: return "wrong size: a save must be exactly as big as the cartridge's save";
	case GBA_RESULT_LINK: return gba_gbp ? "the " LW_GBP " did not answer" : "the " LW_LINK " did not answer";
	case GBA_RESULT_TYPE: return "this " LW_GB_CART " type can only be read: its save sits behind special chip registers";
	case GBA_RESULT_VERIFY: return "the save did not read back right, so the old one was put back";
	case GBA_RESULT_WRITE: return "the save could not be written to the cartridge, the old one was put back and checked";
	case GBA_RESULT_HALF: return "the save could not be written and the old one could not be put back, the cartridge may hold a mix of old and new, the old save is in the " LW_BACKUPS;
	case GBA_RESULT_HALF_LOST: return "the save could not be written and the old one could not be put back, the cartridge may hold a mix of old and new, and no backup of the old save could be made";
	case SAVE_RESULT_STOPPING: return "gcremote is stopping or restarting, nothing was written";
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
	case FLIPPY_RESULT_EXIST: t = "that save is already on the memory card and replacing is off (config.ini): delete it first"; break;
	case FLIPPY_RESULT_INVALID_PARAMETER: t = "not a memory card save (.gci, .gcs, .sav) or card image (.raw)"; break;
	case FLIPPY_RESULT_DENIED: t = "not enough room on the " LW_MEMCARD; break;
	case MC_RESULT_NO_BACKUP: case GBA_RESULT_INUSE: case GBA_RESULT_BUSY: case GBA_RESULT_SIZE: case GBA_RESULT_LINK: case GBA_RESULT_TYPE: case GBA_RESULT_VERIFY:
	case GBA_RESULT_WRITE: case GBA_RESULT_HALF: case GBA_RESULT_HALF_LOST: case SAVE_RESULT_STOPPING: t = reason_text(r); break;
	default: t = "write error on card";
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
	if (fail == 2) log_c_err(s, "%s %s failed: card error after %s", verb, path, fmt_size(sz, bytes));
	else if (fail) log_c(s, "%s %s cancelled by the client after %s", verb, path, fmt_size(sz, bytes));       /* the client dropped its data connection: its own doing, a plain line (no band, no blink, not counted) */
	if (fail == 2) reply(s, "451 %s error on card", what);
	else if (fail) reply(s, "426 Transfer aborted");
	else {
		log_c(s, "%s %s (%s in %s, %s)", verb, path, fmt_size(sz, bytes), fmt_time(tm, ms), fmt_speed(sp, bytes, ms));
		reply(s, "226 Transfer complete: %s in %s (card %s), %s", fmt_size(sz, bytes), tm, fmt_time(cm, card_ms), sp);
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

	{ char sz[24]; reply(s, "150 Sending %s (%s)", path, fmt_size(sz, vf.size)); }
	s32 d = accept_data(s);
	if (d < 0) { v_close(&vf); reply(s, "425 No data connection"); return; }

	int xf = xfer_begin();
	int fail = 0, cur = 0, pending = 0;
	u64 start = off, t0 = gettime();
	u32 card_ms = 0, n = 0;                     /* card_ms: time spent waiting for the card */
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
			aio_start(&rq, &vf, b[cur ^ 1], n, (u32)next, 0);
			pending = 1;
		}
		if (send_all(d, b[cur], got) < 0) { fail = 1; break; }
		xfer_touch(xf);
		off = next;
		cur ^= 1;
	}
	if (pending) aio_finish(&rq);
	v_close(&vf);
	net_close(d);
	xfer_end(xf);
	transfer_done(s, fail, "Read", LV_DOWNLOAD, path, off > start ? off - start : 0, t0, card_ms);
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
		off = size > 0 ? (u32)size : 0;
	}
	if (!r) r = v_open(path, &vf, s->fi, 1, off);
	if (r) { if (r == GBA_RESULT_INUSE) { char rb[200]; reply(s, "550 %s", refusal_text(rb, r)); } else reply(s, "550 Cannot create file: %s", reason_text(r)); close_pasv(s); return; }

	reply(s, "150 Ready to receive %s", path);
	s32 d = accept_data(s);
	if (d < 0) { v_close(&vf); reply(s, "425 No data connection"); return; }

	int xf = xfer_begin();
	int fail = 0, cur = 0, pending = 0;
	u32 fill = 0, start = off, card_ms = 0, done_to = off;
	u64 t0 = gettime(), c0;
	u8 *b[2] = { s->buf, s->buf2 };
	aio_req rq;
	for (;;) {
		int n = net_recv(d, b[cur] + fill, IO_SIZE - fill, 0);
		if (n < 0) { fail = 1; break; }
		if (n == 0) break;
		net_count_rx((unsigned)n);
		xfer_touch(xf);
		fill += n;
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
	int cr = v_close(&vf);
	card_ms += diff_msec(c0, gettime());
	net_close(d);
	xfer_end(xf);
	if (cr > 0 && !fail) { char rb[200]; log_c(s, "%s %s failed: %s", LV_UPLOAD, path, upload_reason(cr)); reply(s, "550 %s", refusal_text(rb, cr)); return; }
	if (cr && !fail) fail = 2;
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

static void site_info(session *s)
{
	char cards[64] = "";
	for (int k = 0; k < NDEV; k++)
		if (devices[dev_order[k]].mounted) { strcat(cards, " "); strcat(cards, devices[dev_order[k]].folder); }
	int n = 0;
	for (int i = 0; i < MAX_SESSIONS; i++) n += sessions[i].active;
	reply(s, "211-gcremote v%s%s (%s)", VERSION, BUILD_MARK, GIT_HASH);
	reply(s, " build " BUILD);
	reply(s, " ip %s", localip);
	reply(s, " uptime %u s", now_ms() / 1000);
	reply(s, " cards%s", cards);
	reply(s, " started from %s", launch_text);
	reply(s, " ssh %s", ssh_ready > 0 ? ssh_fingerprint : "off");
	if (update_offer[0]) reply(s, " update %s is available (this is v%s%s)", update_offer, VERSION, BUILD_MARK);
	reply(s, " sessions %d of %d, you are %d", n, MAX_SESSIONS, s->id);
	{ char sz[24]; reply(s, " free memory %s", fmt_size(sz, (u32)SYS_GetArena1Size())); }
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
	ST_LOCK(); di_to_flippy(); ST_UNLOCK();      /* a restart or new program may come from the FlippyDrive */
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
	if (r) { free(img); return "read error on card"; }
	const char *bad = dol_check(img, len);
	if (bad) { free(img); snprintf(why, sizeof(why), "cannot start it: %s", bad); return why; }
	if (!request_action_f(ACT_RUN, img, len, path, ef)) { free(img); return "already stopping or restarting"; }
	*len_out = len;
	return NULL;
}

/* gcremote's own file, from the name it was started with ("sdb:/apps/gcremote/default.dol") */
static int own_path(char *out)
{
	const char *c = strchr(launch_path, ':');
	if (launch_dev >= 0 && c && devices[launch_dev].mounted)
		return snprintf(out, PATH_MAX_LEN, "/%s%s%s", devices[launch_dev].folder, c[1] == '/' ? "" : "/", c + 1) < PATH_MAX_LEN ? 0 : -1;
	/* started without a name (some loaders pass none): the usual places */
	static const char *const where[] = { "/apps/gcremote/default.dol", "/Apps/gcremote.dol", "/gcremote.dol", "/boot.dol" };
	for (int i = 0; i < NDEV; i++) {
		if (!devices[i].mounted || devices[i].kind > DEV_FAT) continue;
		for (int k = 0; k < 4; k++) {
			snprintf(out, PATH_MAX_LEN, "/%s%s", devices[i].folder, where[k]);
			if (v_exists(out)) return 0;
		}
	}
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


/* SITE CARDS: what each SD slot answers, for finding out why a card is not mounted. */
static void site_cards(session *s)
{
	reply(s, "211-Card slots");
#ifdef GCREMOTE_HOST
	reply(s, " %s: %s", devices[0].folder, devices[0].mounted ? "mounted" : "not found");
#else
	static u8 sec[512] ATTRIBUTE_ALIGN(32);
	for (int k = 0; k < NDEV; k++) {
		int i = dev_order[k];
		if (devices[i].kind == DEV_FLIPPY) { reply(s, " %s: %s", devices[i].folder, devices[i].mounted ? "mounted" : "not found"); continue; }
		if (devices[i].kind == DEV_DVD) { reply(s, " %s (%s): %s", devices[i].folder, devices[i].label, devices[i].mounted ? dvd_state : "not found"); continue; }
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
				DCInvalidateRange(sec, sizeof(sec));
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
			DCInvalidateRange(sec, sizeof(sec));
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
			ST_LOCK();
			for (int n = 2; n <= 64; n *= 2) {
				DCInvalidateRange(big, n * 512);
				int ok = io->readSectors(io, first_start ? first_start : 0, n, big);
				reply(s, "   read %d sectors at once: %s", n, ok ? "ok" : "failed");
			}
			int m = fat_try_mount(i);
			if (m) devices[i].mounted = 1;
			reply(s, "   mount attempt now: %s", m ? "worked, the card is available" : "failed");
			ST_UNLOCK();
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
	char *a = arg, *b = strchr(arg, ' ');
	if (b) { *b++ = 0; while (*b == ' ') b++; } else b = "";
	int dev = -1;
	for (int i = 0; i < NDEV; i++) if (!strcasecmp(a, devices[i].folder)) dev = i;
	if (dev < 0) { reply(s, "501 Usage: SITE FORMAT <card> <card again>, e.g. " DEVN_SDCARD_B " " DEVN_SDCARD_B); return; }
	if (devices[dev].kind == DEV_FLIPPY) { reply(s, "550 The FlippyDrive cannot be formatted from here"); return; }
	if (devices[dev].kind != DEV_FAT) { reply(s, "550 Only SD cards can be formatted (" DEVN_FORMAT_LIST ")"); return; }
	if (dev == launch_dev) { reply(s, "550 gcremote was started from this card (%s)", launch_text); return; }
	if (strcmp(a, b)) { reply(s, "501 Type the slot name twice to confirm: SITE FORMAT %s %s", a, a); return; }
#ifdef GCREMOTE_HOST
	reply(s, "502 Not available in the test build");
#else
	ST_LOCK();
	DISC_INTERFACE *io = devices[dev].iface();
	if (devices[dev].mounted) { fat_unmount_all(dev); devices[dev].mounted = 0; }
	if (!io || !io->startup(io) || !io->isInserted(io)) {
		ST_UNLOCK();
		reply(s, "550 No card in %s", devices[dev].label);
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
	const char *why = fat32_plan(total, &plan);
	if (why) { devices[dev].mounted = fat_try_mount(dev); ST_UNLOCK(); reply(s, "550 %s", why); return; }
	{ char sz[24], cl[24]; log_info(devices[dev].folder, "formatting %s as FAT32, %s clusters", fmt_size(sz, (u64)total * 512), fmt_size(cl, (u64)plan.sec_per_clus * 512)); };
	u8 *buf = memalign(32, 64 * 512);
	fmt_ctx ctx = { io, total, 0, devices[dev].folder };
	fmt_disk disk = { &ctx, fmt_write, fmt_flush, fmt_progress };
	int r = buf ? fat32_format(&disk, total, "GAMECUBE", (u32)gettime(), buf, &why) : -1;
	free(buf);
	devices[dev].mounted = fat_try_mount(dev);
	int mounted = devices[dev].mounted;
	ST_UNLOCK();
	if (r) { log_err(devices[dev].folder, "format failed: %s", why ? why : "out of memory"); reply(s, "451 Format failed: %s", why ? why : "out of memory"); return; }
	(mounted ? log_info : log_warn)(devices[dev].folder, "formatted%s", mounted ? ", mounted again" : ", but it does not mount");
	{ char sz[24], cl[24]; reply(s, "200 %s formatted: FAT32, %s, %s clusters, label GAMECUBE%s", devices[dev].label, fmt_size(sz, (u64)total * 512),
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
	else if (!strcmp(sub, "CARDS")) site_cards(s);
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
	else if (!strcmp(sub, "HELP")) reply(s, "214 SITE LOG | INFO | CARDS | RESCAN | CPFR <from> + CPTO <to> | FORMAT <slot> <slot> | RUN <file.dol> [FORCE] | RESTART [FORCE] | SCREENSHOT [SMALL | TINY] | PAD <key>[:ms] ... | EXIT [FORCE] | REBOOT [FORCE]");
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
		else if (!strcmp(line, "REST")) { s->rest = strtoul(arg, NULL, 10); reply(s, "350 Restarting at %u", s->rest); }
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
			else if (r == MC_RESULT_NO_BACKUP) reply(s, "550 Could not make a backup of the save, so it was not deleted");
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
	int n = cfg.ftp + cfg.ssh + cfg.smb + cfg.netbios + smb_conns;
	for (int i = 0; i < MAX_SESSIONS; i++) n += sessions[i].active ? 2 : 0;
	for (int i = 0; i < MAX_SSH; i++) n += sshs[i].active;
	return n;
}

static void *accept_thread(void *arg)
{
	s32 lsock = net_socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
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
	server_ready = 1;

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

enum { MENU_BOOL, MENU_MARGIN };
typedef struct { const char *label, *short_label, *section, *key; int *val; int kind; const char *help; } menu_item;       /* help: one line for the bottom of the page while the row is highlighted */
static const menu_item menu_items[] = {
	{ "FTP", "FTP", "ftp", "enabled", &cfg.ftp, MENU_BOOL, "FTP server, for file transfer" },
	{ "SSH", "SSH", "ssh", "enabled", &cfg.ssh, MENU_BOOL, "SSH server: shell, SFTP and SCP" },
	{ "SMB (Windows file sharing)", "SMB (Windows sharing)", "smb", "enabled", &cfg.smb, MENU_BOOL, "SMB server: Windows file sharing" },
	{ "SMB guests", "SMB guests", "smb", "guest", &cfg.smb_guest, MENU_BOOL, "let SMB guests in without a password" },
	{ "Network name (NetBIOS)", "NetBIOS name", "netbios", "enabled", &cfg.netbios, MENU_BOOL, "answer to the name on the network" },
	{ "Clock from the internet", "Clock from the internet", "clock", "sync", &cfg.clock_sync, MENU_BOOL, "set the clock from the internet" },
	{ "DHCP (off: address in config.ini)", "DHCP (off: fixed IP)", "network", "dhcp", &cfg.dhcp, MENU_BOOL, "off: use the fixed address of config.ini" },
	{ "Back up saves before a change", "Back up saves first", "backup", "autobackup_saves", &cfg.save_backup, MENU_BOOL, "copy a save aside before a change" },
	{ "Keep cartridge ROMs on the card", "Keep cartridge ROMs", "backup", "cache_roms", &cfg.rom_cache, MENU_BOOL, "keep read cartridge ROMs on the card" },
	{ "Uploads replace saves", "Uploads replace saves", "memcard", "replace", &cfg.mc_replace, MENU_BOOL, "an upload may replace a save on a card" },
	{ "GBA on the link cable", "GBA on the link cable", "gba", "enabled", &cfg.gba, MENU_BOOL, "look for a GBA on the link cable" },
	{ "Screen margin (X: test picture)", "Screen margin (X: test)", "screen", "margin", &cfg.margin, MENU_MARGIN, "auto, or 0 to 15 percent on each side" },
};
#define MENU_N ((int)(sizeof(menu_items) / sizeof(menu_items[0])))
/* menu_pos counts the rows you can stop on: the Install row first while an update is offered, then the items, then "Save and restart" */
static int menu_open, menu_pos, menu_top, menu_val[MENU_N];
static const char *menu_msg = "";
static u32 tv_update_ask_since;                 /* when the first A on the Install row was pressed */
static int menu_had_offer;                      /* whether the Install row was there when menu_key last looked */
static u32 menu_notice_until;                   /* until when the "Transfers running" line (menu_msg) is shown */
/* an install or a restart while a transfer runs would cut it: the same rule as the other exits, here as a line on the settings page for 5 seconds and nothing done */
static const char menu_busy_msg[] = TV_NOTICE_BUSY;
static int tv_refuse_busy(void)
{
	if (xfers_active() <= 0) return 0;
	menu_msg = menu_busy_msg;
	menu_notice_until = now_ms() + TV_NOTICE_MS;
	return 1;
}
static int test_open, test_dirty;               /* the test picture is on the screen / has to be drawn again */
static const char menu_saved_msg[] = "Saved";   /* shown for 3 seconds after a save that did not restart (the margin is live) */
#define MENU_SAVED_MS 3000
/* saving the changes made now restarts gcremote: a changed setting that is not live (the margin works at once) */
static int menu_needs_restart(void)
{
	for (int i = 0; i < MENU_N; i++) if (menu_val[i] != *menu_items[i].val && menu_items[i].kind != MENU_MARGIN) return 1;
	return 0;
}

/* the margin in percent per side: the value being changed while the settings page is open, else the saved one */
static int margin_in_use(void)
{
	int v = cfg.margin;
	if (menu_open) for (int i = 0; i < MENU_N; i++) if (menu_items[i].kind == MENU_MARGIN) v = menu_val[i];
	return v < 0 ? TV_MARGIN_AUTO : v > 15 ? 15 : v;
}

/* `shown`, `total` and `sel0` are what the last drawing said about the page: the rows it showed, the rows it has and the body row of the first selectable row */
static void menu_key(u32 down, int shown, int total, int sel0)
{
	if (!menu_open) {
		if (!(down & PAD_BUTTON_Y)) return;
		for (int i = 0; i < MENU_N; i++) menu_val[i] = *menu_items[i].val;
		menu_open = 1;
		menu_pos = 0;                         /* the Install row when there is one, else the first item */
		menu_had_offer = update_offer[0] != 0;
		menu_top = 0;
		menu_msg = "";
		tv_update_ask = 0;
		return;
	}
	if (test_open) {                                                            /* the test picture: Left and Right change the margin (auto, 0 .. 15), A cycles it, */
		for (int i = 0; i < MENU_N; i++) if (menu_items[i].kind == MENU_MARGIN) {
			int v = menu_val[i];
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
	if (move) {                                                                 /* the cursor stops at the first and the last row; the view follows it */
		if (move > 0 && menu_pos == nrow - 1 && menu_top + shown < total) menu_top++;     /* down on "Save and restart": Version and the SSH key come into view */
		else if (move < 0 && menu_pos == 0 && menu_top > 0) menu_top--;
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
		if (down & PAD_BUTTON_A) menu_val[it] = tv_margin_a(menu_val[it]);        /* A on the margin row: auto, 0, 1, 5, 10, 15 and round */
		if (down & PAD_BUTTON_X) { test_open = 1; test_dirty = 1; return; }       /* X on the margin row: the test picture */
	}
	if ((down & PAD_BUTTON_A) && it >= 0 && it < MENU_N && menu_items[it].kind == MENU_BOOL) {
		if (menu_items[it].val == &cfg.dhcp && menu_val[it] && !conf_ip(cfg.address))
			menu_msg = "Put address, netmask and gateway in config.ini first";
		else menu_val[it] = !menu_val[it];
	}
	if ((down & PAD_BUTTON_START) || ((down & PAD_BUTTON_A) && it == MENU_N)) {
		int restart = menu_needs_restart();
		if (restart && tv_refuse_busy()) return;                            /* the restart would cut a transfer: nothing is saved either */
		restart = 0;
		for (int i = 0; i < MENU_N; i++) {
			if (menu_val[i] == *menu_items[i].val) continue;
			char v[8];
			if (menu_items[i].kind == MENU_MARGIN) tv_margin_text(v, sizeof(v), menu_val[i], 0);
			else { snprintf(v, sizeof(v), "%s", menu_val[i] ? "on" : "off"); restart = 1; }
			if (conf_set(menu_items[i].section, menu_items[i].key, v)) {
				menu_msg = "Could not write config.ini";
				return;
			}
		}
		for (int i = 0; i < MENU_N; i++) if (menu_items[i].kind == MENU_MARGIN) cfg.margin = menu_val[i];     /* the margin works without a restart */
		log_info(LS_SETTINGS, "saved");
		if (!restart) {                                                     /* only live settings (the margin) changed, or none: the page stays, the message row says it is saved */
			menu_msg = menu_saved_msg;
			menu_notice_until = now_ms() + MENU_SAVED_MS;
			return;
		}
		static flippyfileinfo fi ATTRIBUTE_ALIGN(32);
		const char *why = restart_self(&fi, NULL);
		if (why) { log_err(LS_GCREMOTE, "restart failed: %s", why); menu_msg = "Saved. Start gcremote again to use them"; }
		else menu_open = 0;
	}
}
#endif

#ifndef GCREMOTE_HOST
static tv_state tv_st;
static tv_screen tv_cur, tv_old;
static tv_scroll tv_sc;
static tv_leave_ctx lk;                         /* the Leave? overlay: open, A pressed (wait), the opening START let go (armed), when the hold began, until when "Cancelled" shows */
static int tv_page;                             /* TV_PAGE_MAIN, TV_PAGE_STATUS or TV_PAGE_LOG; the settings page is drawn over any of them */
static int status_top;                          /* rows of the status page scrolled off the top */
static unsigned err_seen, warn_seen;            /* the error and warning counts when the status page was last looked at (the blinking box, 5.8) */
static atomic_int dev_free_mb1[NDEV];           /* free megabytes + 1 of each FAT device, 0 = unknown: written by the background thread (status_refresh), read by the drawing */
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
	int other = !!(down & ~(u32)(PAD_BUTTON_START | PAD_BUTTON_A));
	switch (tv_leave_key(&lk, !!(down & PAD_BUTTON_START), !!(down & PAD_BUTTON_A), other, !!(held & PAD_BUTTON_START), now_ms(), xfers_active(), saves_writing)) {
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
			atomic_store(&dev_free_mb1[i], 0); atomic_store(&dev_mc_free[i], 0); atomic_store(&dev_mc_blocks[i], 0);
			have[i] = 0; done_at[i] = 0;
			continue;
		}
		int busy = xfers_active() > 0 || saves_writing > 0;
		if (!tv_free_refresh_due(busy, have[i], gen_done[i] != atomic_load(&free_gen), now, done_at[i], 60000)) continue;
		next = (i + 1) % NDEV;
		last = now;
		if (LWP_MutexTryLock(st_lock) != 0) return;
		unsigned gen = atomic_load(&free_gen);
		if (mc) {
			u32 blocks = mc_card_blocks(i);
			int used = 0;
			card_dir d;
			int r = CARD_FindFirst(mc_chan(i), &d, true);
			while (r == CARD_ERROR_READY) { used += (int)((d.filelen + MC_BLOCK - 1) / MC_BLOCK); r = CARD_FindNext(&d); }
			ST_UNLOCK();
			atomic_store(&dev_mc_blocks[i], (int)blocks);
			if (blocks > 5) atomic_store(&dev_mc_free[i], (int)(blocks - 5 > (u32)used ? blocks - 5 - used : 0) + 1);         /* the first 5 blocks are the card's own */
		} else {
			struct statvfs sv;
			char root[16];
			snprintf(root, sizeof(root), "%s:/", devices[i].name);
			int r = statvfs(root, &sv);
			ST_UNLOCK();
			if (!r) atomic_store(&dev_free_mb1[i], (int)(((long long)sv.f_bfree * (long long)sv.f_frsize) >> 20) + 1);
		}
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
	st->net_ready = server_ready; st->status = status_text; st->net_adapter = net_adapter; st->gateway = net_gateway;
	st->ip = localip; st->host = host_name;
	st->dhcp = cfg.dhcp; st->netbios = tv_netbios_on(cfg.netbios, nbns_state); st->smb = cfg.smb; st->ftp = cfg.ftp; st->ssh = cfg.ssh; st->ssh_state = ssh_ready;
	gba_info_t gba_now;
	memset(&gba_now, 0, sizeof(gba_now));
	if (tv_page == TV_PAGE_STATUS) gba_snapshot(&gba_now);
	for (int k = 0; k < NDEV && st->nfolders < TV_MAX_FOLDERS; k++) {
		int i = dev_order[k];
		int un = devices[i].kind == DEV_FAT && !devices[i].mounted && fat_unformatted[i] && strcmp(devices[i].folder, DEVN_GCLOADER);
		if (!dev_shown(i) && !un) continue;
		tv_folder *f = &st->folders[st->nfolders++];
		f->name = devices[i].folder; f->unformatted = un;
		f->start = launch_dev >= 0 && i == launch_dev && !strcmp(devices[i].folder, conf_card);          /* the card gcremote was started from and keeps its settings on */
		int fmb = atomic_load(&dev_free_mb1[i]);
		f->free_bytes = (devices[i].kind == DEV_FAT && !un && fmb > 0) ? ((long long)(fmb - 1) << 20) : -1;
		f->total_bytes = -1;
		if (devices[i].kind == DEV_FAT && !un && devices[i].mounted && strcmp(devices[i].folder, DEVN_GCLOADER)) {      /* the size from the disc interface, no card access */
			DISC_INTERFACE *io = devices[i].iface();
			if (io && io->numberOfSectors && io->numberOfSectors != ~0u) f->total_bytes = (long long)io->numberOfSectors * (io->bytesPerSector ? io->bytesPerSector : 512);
		}
		if (devices[i].kind == DEV_MEMCARD && devices[i].mounted) {
			f->blocks = atomic_load(&dev_mc_blocks[i]);
			int mf = atomic_load(&dev_mc_free[i]);
			f->free_bytes = mf > 0 ? (long long)(mf - 1) * MC_BLOCK : -1;
		}
		if (devices[i].kind == DEV_GBA && gba_now.cart && gba_now.name[0]) f->note = gba_now.name;
	}
	for (int i = 0; i < MAX_SESSIONS; i++) st->ftp_n += sessions[i].active;
	for (int i = 0; i < MAX_SSH; i++) st->ssh_n += sshs[i].active;
	st->ftp_max = MAX_SESSIONS; st->ssh_max = MAX_SSH; st->smb_n = smb_conns; st->smb_max = SMB_MAX_CLIENTS;
	st->save_note = tv_save_note; st->saves_writing = saves_writing; st->xfers_active = xfers_active();
	st->hold_ms = lk.since ? (int)(now_ms() - lk.since) : 0; st->leave_open = lk.open ? (lk.wait ? 2 : 1) : 0; st->leave_cancelled = lk.cancel_until > now_ms();
	st->err_count = atomic_load(&log_err_count); st->warn_count = atomic_load(&log_warn_count);
	static char last_err[96], last_warn[96];
	LWP_MutexLock(log_lock);
	snprintf(last_err, sizeof(last_err), "%s", log_last_err); snprintf(last_warn, sizeof(last_warn), "%s", log_last_warn);
	st->last_err_s = log_last_err_s; st->last_warn_s = log_last_warn_s;
	LWP_MutexUnlock(log_lock);
	st->last_err = st->err_count ? last_err : NULL; st->last_warn = st->warn_count ? last_warn : NULL;
	st->launch_path = launch_path;
	if (tv_status_visible(tv_page, menu_open, lk.open, tv_g.cols, tv_g.rows)) { err_seen = st->err_count; warn_seen = st->warn_count; }   /* really looking at the status page (not covered by the settings or the full page Leave overlay): nothing is unseen */
	st->err_new = st->err_count > err_seen; st->warn_new = st->warn_count > warn_seen;
	st->blink = tv_blink_phase(now_ms());                                  /* the box behind X:status: half a second on, half a second off */
	st->top = status_top;
	st->uptime_s = (unsigned)(diff_msec(boot_time, gettime()) / 1000);
	st->update_mode = cfg.update_mode; st->update_check = update_checked; st->update_latest = update_latest;
	st->update_newer = update_latest[0] && version_cmp(update_latest, VERSION) > 0;
	st->conf_src = conf_src; st->conf_card = conf_card;
	st->update_tag = update_offer[0] ? update_offer : NULL; st->update_hidden = update_tv_later; st->update_ask = tv_update_ask; st->page = tv_page;
	st->log = copy;
	{                                                                /* the speeds: the average of the last second, worked out once a second (5.3) */
		static u32 net_t0, net_tx0, net_rx0;
		static unsigned up_bps, down_bps;
		u32 t = now_ms(), tx = atomic_load(&net_tx_bytes), rx = atomic_load(&net_rx_bytes);
		if (!net_t0) { net_t0 = t ? t : 1; net_tx0 = tx; net_rx0 = rx; }
		else if (t - net_t0 >= 1000) {
			u32 dt = t - net_t0;
			up_bps = (unsigned)((u64)(tx - net_tx0) * 8000 / dt);
			down_bps = (unsigned)((u64)(rx - net_rx0) * 8000 / dt);
			net_t0 = t; net_tx0 = tx; net_rx0 = rx;
		}
		st->up_bps = up_bps; st->down_bps = down_bps;
	}
	st->menu_restart = menu_open && menu_needs_restart();
	st->menu_open = menu_open; st->menu_sel = menu_pos; st->menu_top = menu_top; st->menu_msg = menu_msg;
	st->menu_n = MENU_N < TV_MENU_MAX ? MENU_N : TV_MENU_MAX;
	static char margin_text[8], menu_key_text[TV_MENU_MAX][32];             /* "auto" or "10%" */
	for (int i = 0; i < st->menu_n; i++) {
		st->menu[i].label = menu_items[i].label;
		st->menu[i].short_label = menu_items[i].short_label;
		snprintf(menu_key_text[i], sizeof(menu_key_text[i]), "%s.%s", menu_items[i].section, menu_items[i].key);       /* `ftp.enabled`: the name in config.ini */
		st->menu[i].key = menu_key_text[i]; st->menu[i].help = menu_items[i].help;
		st->menu[i].on = menu_val[i];
		st->menu[i].changed = menu_val[i] != *menu_items[i].val;
		if (menu_items[i].kind == MENU_MARGIN) { tv_margin_text(margin_text, sizeof(margin_text), menu_val[i], 1); st->menu[i].text = margin_text; }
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

static void init_video(void)
{
	VIDEO_Init();
	PAD_Init();
	rmode = VIDEO_GetPreferredMode(NULL);
	void *fb = xfb = MEM_K0_TO_K1(SYS_AllocateFramebuffer(rmode));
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

/* Stops card activity for good: waits for the operation in progress, then lets
 * the FlippyDrive firmware and the SD library close and flush everything. */
static void stop_cards(void)
{
	ST_LOCK();                                   /* never released */
	di_to_flippy();                              /* the next program finds the FlippyDrive as usual */
	gbpl_stop();
	if (devices[0].mounted) flippy_closefrom(1);
	for (int i = 1; i < NDEV; i++)
		if (devices[i].mounted) { if (devices[i].kind == DEV_MEMCARD) mc_unmount(i); else if (devices[i].kind == DEV_FAT) fat_unmount_all(i); }
}

static void do_action(int act)
{
	if (act == ACT_RUN) log_info(LS_GCREMOTE, "starting %s", run_name);
	else log_info(LS_GCREMOTE, act == ACT_REBOOT ? "resetting the console" : "leaving");

	status_text = act == ACT_RUN ? "Starting another program" : act == ACT_REBOOT ? "Resetting" : "Leaving";
	server_ready = 0;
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
		busy += smb_running;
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
	for (int attempt = 1;; attempt++) {
		s32 r = -1;
		int fresh = 0;
		if (!called && (bba_present() || attempt >= NET_GRACE)) {
			called = 1;
			fresh = 1;
			r = if_config(localip, netmask, gateway, cfg.dhcp);
			if (r >= 0) return;
		}
		snprintf(status, sizeof(status), "%s, try %d%s", r == -2 ? "No answer from the router (cable?)" : "No network adapter found", attempt,
		         called && r != -2 ? " (restart gcremote with it plugged in)" : "");
		status_text = status;
		if (attempt == 1 || attempt % 60 == 0 || fresh) log_warn(LS_NETWORK, "%s", status);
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

/* names (NetBIOS), the clock and copies of save backups to a PC: one thread, as libogc2 has 16 in all */
static void *background_thread(void *arg)
{
	s32 nb = cfg.netbios ? udp_open(NBNS_PORT) : -1;
	if (cfg.netbios && nb < 0) log_warn(LS_NETBIOS, "port 137 not available");
	nbns_state = !cfg.netbios ? 0 : nb < 0 ? -1 : 1;
	u32 next_clock = 0, next_pcb = now_ms() + 600000;
	while (!quitting) {
		if (cfg.clock_sync && (s32)(now_ms() - next_clock) >= 0)
			next_clock = now_ms() + (clock_sync() ? 30 : 6 * 3600) * 1000u;   /* again in 30 s while offline */
		update_poll();
		if (pcb_due || (s32)(now_ms() - next_pcb) >= 0) {
			pcb_due = 0;
			pcb_run();
			next_pcb = now_ms() + 600000;                /* waiting copies are tried every 10 minutes */
		}
#ifndef GCREMOTE_HOST
		status_refresh();                                /* free space for the status page, off the main thread */
#endif
		if (nb >= 0) nbns_poll(nb);
		else usleep(200000);
	}
	return NULL;
}

int main(int argc, char **argv)
{
	dev_order_build();
	LWP_MutexInit(&log_lock, false);
	LWP_MutexInit(&st_lock, true);
	LWP_MutexInit(&sess_lock, false);
	LWP_MutexInit(&aio_lock, false);
	LWP_MutexInit(&web_lock, false);
	LWP_SemInit(&aio_wake, 0, 64);
	{ lwp_t th; start_thread(&th, aio_thread, NULL, 64 * 1024, "the card worker"); }
	init_video();
	log_info(LS_GCREMOTE, "v%s%s (%s) started", VERSION, BUILD_MARK, GIT_HASH);
	boot_time = gettime();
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
	status_text = "Looking for SD cards";
	draw_screen();
	probe_devices();
	{
		int n = 0;
		for (int i = 0; i < NDEV; i++)                            /* what the first look found: one line per device, like a card put in later */
			if (devices[i].mounted && devices[i].kind != DEV_DVD && devices[i].kind != DEV_GBA) { log_info(devices[i].folder, "found"); n++; }
		if (!n) log_info(LS_GCREMOTE, "no storage device found");
	};

	conf_init();
	update_startup();
	for (int i = 1; i < NDEV; i++)                         /* the drive is looked for only when config.ini allows it */
		if (devices[i].kind == DEV_DVD) devices[i].mounted = cfg.disc && !devices[6].mounted && dvd_hw_present();
	if (cfg.sd_sectors != sd_page_sectors) {               /* remount the SD cards with the read size from config.ini */
		sd_page_sectors = cfg.sd_sectors;
		ST_LOCK();
		for (int i = 1; i < NDEV; i++) {
			if (devices[i].kind != DEV_FAT || !devices[i].mounted) continue;
			fat_unmount_all(i);
			devices[i].mounted = fat_try_mount(i);
			if (!devices[i].mounted) {                         /* the adapter does not manage it: back to the safe size */
				log_warn(devices[i].folder, "does not work with %d sectors, using 8", sd_page_sectors);
				sd_page_sectors = 8;
				devices[i].mounted = fat_try_mount(i);
			}
		}
		ST_UNLOCK();
		log_info(LW_SDCARD, "reads %d sectors at a time", sd_page_sectors);
	}

	status_text = cfg.dhcp ? "Starting network adapter (DHCP)" : "Starting network adapter (fixed address)";
	draw_screen();
	char netmask[16] = {0}, gateway[16] = {0};
	if (!cfg.dhcp) {
		snprintf(localip, sizeof(localip), "%s", cfg.address);
		snprintf(netmask, sizeof(netmask), "%s", cfg.netmask);
		snprintf(gateway, sizeof(gateway), "%s", cfg.gateway);
	}
	network_up(netmask, gateway);
	for (unsigned i = 1; i <= 4; i++) {                                        /* the first interface that is not the loopback */
		char nm[8];
		if (if_indextoname(i, nm) && strncmp(nm, "lo", 2)) { snprintf(net_adapter, sizeof(net_adapter), "%s", tv_adapter_name(nm)); break; }
	}
	snprintf(net_gateway, sizeof(net_gateway), "%s", gateway);
	log_info(LS_NETWORK, "up, address %s, gateway %s", localip, gateway);
	log_info(LS_NETWORK, "adapter %s", net_adapter);
	log_info(LS_GCREMOTE, "started from %s", launch_text);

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
	start_thread(&th, background_thread, NULL, 64 * 1024, "the background work");
	if (cfg.gba || cfg.gb_player) gba_start();
	netextra_start(gateway);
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
		int owner = tv_key_owner(lk.open, menu_open, !!(down & PAD_BUTTON_Y));   /* decided before anything runs: the press that closes the overlay or the settings page does nothing else */
		if (owner == TV_OWN_MENU) { menu_key(down, tv_cur.menu_rows, tv_cur.menu_total, tv_cur.menu_sel0); if (down) draw_screen(); }
		else leave_key(down, held);
#else
		if (down & PAD_BUTTON_START) request_action(ACT_EXIT, NULL, 0, NULL);
#endif
#ifndef GCREMOTE_HOST
		if (owner == TV_OWN_PAGE) {                                           /* B hides the update notice on the home page; X and B change the page (5.5, 5.7) */
			int key = (down & PAD_BUTTON_B) ? TV_KEY_B : (down & PAD_BUTTON_A) ? TV_KEY_A : (down & PAD_BUTTON_X) ? TV_KEY_X : (down & PAD_TRIGGER_Z) ? TV_KEY_Z : TV_KEY_OTHER;
			if (tv_clear_key(tv_page, key)) {                                 /* Z on the status page: the counts, the last error and warning and the blinking box are cleared */
				LWP_MutexLock(log_lock);
				log_last_err[0] = log_last_warn[0] = 0; log_last_err_s = log_last_warn_s = 0;
				atomic_store(&log_err_count, 0); atomic_store(&log_warn_count, 0);
				LWP_MutexUnlock(log_lock);
				err_seen = warn_seen = 0;
				draw_screen();
			}
			int r = tv_update_key(&tv_update_ask, &update_tv_later, update_offer[0] != 0, tv_page == TV_PAGE_MAIN ? TV_UPD_MAIN : TV_UPD_OTHER, key);
			if (r == TV_UPD_CONSUMED) draw_screen();
			else if (key == TV_KEY_X || key == TV_KEY_B) {
				int np = tv_page_key(tv_page, key);
				if (np != tv_page) {
					tv_page = np;
					if (np == TV_PAGE_LOG) tv_sc.back = 0;                    /* the log page starts at the newest entries */
					if (np == TV_PAGE_STATUS) { err_seen = atomic_load(&log_err_count); warn_seen = atomic_load(&log_warn_count); status_top = 0; }   /* the user looked: the box stops blinking */
					draw_screen();
				}
			}
		}
		if (owner == TV_OWN_PAGE && tv_page == TV_PAGE_STATUS) {                        /* the status page scrolls when it does not fit: D-pad one row, left and right one page, C-stick one row */
			static u32 stick_was;
			int page = tv_cur.status_rows > 1 ? tv_cur.status_rows - 1 : 1, sy = PAD_SubStickY(0), move = 0;
			if (down & PAD_BUTTON_UP) move -= 1;
			if (down & PAD_BUTTON_DOWN) move += 1;
			if (down & PAD_BUTTON_LEFT) move -= page;
			if (down & PAD_BUTTON_RIGHT) move += page;
			if (sy > 40 || sy < -40) { if (!stick_was || now_ms() - stick_was >= 150) { move += sy > 0 ? -1 : 1; stick_was = now_ms() ? now_ms() : 1; } }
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
			tv_input in = { !!(held & PAD_BUTTON_UP), !!(held & PAD_BUTTON_DOWN), !!(held & PAD_BUTTON_LEFT),
			                !!(held & PAD_BUTTON_RIGHT), PAD_SubStickY(0) };
			if (tv_scroll_keys(&tv_sc, &in, now_ms(), tv_cur.log_rows > 1 ? tv_cur.log_rows - 1 : 1)) draw_screen();
		}
		if (tv_status_visible(tv_page, menu_open, lk.open, tv_g.cols, tv_g.rows)) atomic_store(&status_seen_ms, now_ms() ? now_ms() : 1);   /* the background thread reads free space while this is fresh */
#endif
#ifndef GCREMOTE_HOST
		if (lk.open) {                                                        /* the overlay: redraw ten times a second while START is held, when a count changes, and while "Cancelled" is shown */
			static u32 leave_drawn;
			static int last_x = -1, last_s = -1;
			if (xfers_active() != last_x || saves_writing != last_s || (lk.since && now_ms() - leave_drawn >= 100) || (lk.cancel_until && now_ms() - leave_drawn >= 250)) {
				last_x = xfers_active(); last_s = saves_writing; leave_drawn = now_ms();
				draw_screen();
			}
		}
		if (menu_notice_until && (s32)(now_ms() - menu_notice_until) >= 0) {      /* the "Transfers running" line has been shown for 5 seconds */
			menu_notice_until = 0;
			if (menu_msg == menu_busy_msg || menu_msg == menu_saved_msg) { menu_msg = ""; draw_screen(); }
		}
		if (tv_update_ask && now_ms() - tv_update_ask_since >= 10000) { tv_update_ask = 0; draw_screen(); }      /* 10 seconds without the second A cancel the ask */
#endif
		update_tick();
		di_idle_tick();
		if (diff_msec(last_rescan, gettime()) >= RESCAN_MS && LWP_MutexTryLock(st_lock) == 0) {
			x_rescan(0);                         /* swapped cards show up without anyone listing / */
			ST_UNLOCK();
		}
		if (pending_action) do_action(pending_action);
	}
	return 0;
}
