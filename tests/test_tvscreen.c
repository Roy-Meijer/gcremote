/* Golden-text and scroll tests for tvscreen.c. usage: test_tvscreen <output dir> (writes tv-<case>.txt there) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "tvscreen.h"
#include "devnames.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static const struct { const char *colour, *tag; } tags[] = {
	{ C_TITLE, "{T}" }, { C_LABEL, "{L}" }, { C_VALUE, "{V}" }, { C_GOOD, "{G}" }, { C_WARN, "{W}" }, { C_DIM, "{D}" },
};

/* One row as text: colour macros become tags. Returns the visible length, or -1 on a stray escape. */
static int tagged(const char *row, char *out)
{
	int vis = 0;
	out[0] = 0;
	for (const char *p = row; *p;) {
		if (*p == 0x1b) {
			int hit = 0;
			for (unsigned i = 0; i < sizeof(tags) / sizeof(tags[0]); i++) {
				size_t l = strlen(tags[i].colour);
				if (!strncmp(p, tags[i].colour, l)) { strcat(out, tags[i].tag); p += l; hit = 1; break; }
			}
			if (!hit) return -1;
			continue;
		}
		strncat(out, p, 1);
		p++; vis++;
	}
	return vis;
}

static void dump(FILE *f, const char *name, const tv_state *st, const tv_screen *o)
{
	fprintf(f, "# %s %dx%d\n", name, st->cols, st->rows);
	for (int i = 0; i < o->n; i++) {
		char t[2048];
		int vis = tagged(o->row[i], t);
		CHECK(vis >= 0, "%s row %d has an unknown escape", name, i);
		CHECK(vis <= st->cols - 1, "%s row %d is %d wide (cols %d)", name, i, vis, st->cols);
		fprintf(f, "%s|\n", t);
	}
	CHECK(o->n <= st->rows - 1 || st->rows < 1, "%s used the last row", name);
	fprintf(f, "# rows=%d log_rows=%d back=%d\n", o->n, o->log_rows, o->back);
}

static char *mklog(int n, int width)
{
	char *s = calloc(1, (size_t)n * (width + 40) + 8), line[1024];
	for (int i = 0; i < n; i++) {
		int l = snprintf(line, sizeof(line), "%s: line %d ", i % 3 == 0 ? "FTP" : i % 3 == 1 ? "SMB" : "Shell", i + 1);
		while (l < width && l < (int)sizeof(line) - 1) { line[l] = 'a' + (l % 26); l++; }
		line[l] = 0;
		strcat(s, line);
		strcat(s, "\n");
	}
	return s;
}

static tv_state base(int rows)
{
	tv_state st;
	memset(&st, 0, sizeof(st));
	st.cols = 72; st.rows = rows; st.version = "0.1"; st.build = "2026-12-04a";
	st.net_ready = 1; st.status = "";
	st.ip = "192.168.1.23"; st.host = "gamecube"; st.dhcp = 1; st.netbios = 1; st.smb = st.ftp = st.ssh = 1; st.ssh_state = 1;
	st.ftp_max = 3; st.ssh_max = 2;
	st.log = "";
	st.ssh_key = "SHA256:abcdef0123456789abcdef0123456789abcdef01234";
	return st;
}

static void folders(tv_state *st, int n, const char *const *names)
{
	st->nfolders = n;
	for (int i = 0; i < n; i++) { st->folders[i].name = names[i]; st->folders[i].busy = 0; }
}

static const char *idle_log =
	"gcremote 0.1 (build 2026-12-04a)\nCards checked\nNetwork up: 192.168.1.23, gateway 192.168.1.1\n"
	"Started from: flippy:/Apps/gcremote.dol\nSSH ready\nServices: FTP on, SSH on, SMB on\n"
	"Name: gamecube (Windows: \\\\gamecube)\nGame Boy Player: waiting for a Game Boy cartridge\n";

static void run(const char *dir, const char *name, const tv_state *st)
{
	static tv_screen o;
	tv_layout(st, &o);
	char path[512];
	snprintf(path, sizeof(path), "%s/tv-%s.txt", dir, name);
	FILE *f = fopen(path, "w");
	if (!f) { fails++; printf("cannot write %s\n", path); return; }
	dump(f, name, st, &o);
	fclose(f);
}

int main(int argc, char **argv)
{
	if (argc < 2) return 2;
	const char *dir = argv[1];
	const char *four[] = { DEVN_FLIPPY, DEVN_MEMCARD_A, DEVN_SDCARD_B, DEVN_GBPLAYER };
	tv_state st;

	st = base(27); st.net_ready = 0; st.status = "Looking for SD cards"; st.log = "gcremote 0.1 (build 2026-12-04a)\nLooking for cards\n";
	run(dir, "starting", &st);

	st = base(27); st.net_ready = 0; st.status = "No answer from the router (cable?), try 12";
	folders(&st, 2, four); st.log = "Cards checked\nNetwork: No answer from the router (cable?), try 1\n";
	run(dir, "nonet", &st);

	st = base(27); folders(&st, 4, four); st.log = idle_log;
	run(dir, "idle", &st);

	st = base(27); folders(&st, 4, four);                           /* a user name with escape sequences must not reach the console */
	st.log = "SMB: login \x1b[2J\x1b[1;1Hfake line\x07\tx\x7f from PC\r\nSMB: login ok\n";
	run(dir, "escape", &st);
	{
		static tv_screen e;
		tv_layout(&st, &e);
		int stray = 0;
		for (int i = 0; i < e.n; i++) {
			const char *r = e.row[i];
			if (strstr(r, "login ")) for (const char *q = strstr(r, "login ") + 6; *q; q++) if ((unsigned char)*q < 0x20 && *q != 0x1b) stray++;
		}
		CHECK(!stray, "control bytes left in a log row: %d", stray);
	}

	const char *nine[] = { DEVN_DISC, DEVN_GCLOADER, DEVN_FLIPPY, DEVN_MEMCARD_A, DEVN_SDCARD_A, DEVN_SDCARD_B, DEVN_MEMCARD_B, DEVN_SDCARD_SP2, DEVN_GBPLAYER };
	char *log200 = mklog(200, 60);
	st = base(27); folders(&st, 9, nine); st.folders[5].busy = 1;                  /* sdcard-b */
	st.save_note = "POKEMON RED.sav on " DEVN_GBPLAYER; st.update_tag = "v0.9.1"; st.ssh_state = -1;
	st.ftp_n = 3; st.smb_n = 1; st.log = log200; st.back = 12;
	run(dir, "busy", &st);

	const char *many[16];
	char names[16][40];
	for (int i = 0; i < 16; i++) { snprintf(names[i], sizeof(names[i]), "a-rather-long-folder-name-%02d", i + 1); many[i] = names[i]; }
	st = base(27); folders(&st, 16, many); st.log = idle_log;
	run(dir, "manyfolders", &st);

	{   /* four sub-cases in one file */
		char path[512];
		snprintf(path, sizeof(path), "%s/tv-services.txt", dir);
		FILE *f = fopen(path, "w");
		static tv_screen o;
		for (int k = 0; k < 4; k++) {
			st = base(27); folders(&st, 2, four); st.log = "x\n";
			if (k == 0) { st.ftp = st.ssh = 0; st.netbios = 0; }
			if (k == 1) { st.smb = 0; }
			if (k == 2) { st.smb = st.ftp = st.ssh = 0; }
			if (k == 3) { st.dhcp = 0; }
			static const char *const nm[] = { "smb-only-no-netbios", "ftp-ssh-only", "all-off", "fixed-address" };
			tv_layout(&st, &o);
			dump(f, nm[k], &st, &o);
		}
		fclose(f);
	}

	char *longlog = mklog(40, 300);
	st = base(27); folders(&st, 4, four); st.log = longlog;
	run(dir, "longlines", &st);

	{
		tv_menu_item items[13];
		static const char *labels[13] = { "FTP", "SSH and SFTP", "SMB (Windows file sharing)", "SMB guests", "Network name (NetBIOS)",
			"Clock from the internet", "DHCP (off: address in config.ini)", "Back up saves before a change",
			"Keep cartridge ROMs on the card", "Uploads replace saves", "GBA on the link cable", "Update check",
			"Progress saving" };
		for (int i = 0; i < 13; i++) { items[i].label = labels[i]; items[i].on = i % 2 == 0; items[i].changed = i == 2; }
		st = base(27); st.menu_open = 1; st.menu_pos = 3; st.menu_n = 13; memcpy(st.menu, items, sizeof(items));
		st.menu_msg = "Put address, netmask and gateway in config.ini first"; st.log = idle_log;
		run(dir, "menu", &st);
	}

	st = base(33); folders(&st, 4, four); st.log = idle_log;
	run(dir, "pal", &st);

	st = base(12); folders(&st, 9, nine); st.folders[5].busy = 1; st.save_note = "a.sav on " DEVN_GBPLAYER; st.update_tag = "v0.9.1";
	st.ssh_state = -1; st.log = log200;
	run(dir, "tiny", &st);
	for (int r = 0; r <= 3; r++) { st.rows = r; st.menu_open = r & 1; st.menu_n = 0; run(dir, "tiny0", &st); }
	st.cols = 5; st.rows = 27; st.menu_open = 0; run(dir, "tiny0", &st);

	/* ---- scrolling ---- */
	{
		tv_scroll sc; tv_input in; unsigned t;
		memset(&sc, 0, sizeof(sc)); memset(&in, 0, sizeof(in));
		in.up = 1;
		for (t = 1000; t <= 2000; t += 10) tv_scroll_keys(&sc, &in, t, 10);
		CHECK(sc.back == 9, "hold up 1000 ms: %d lines", sc.back);
		memset(&in, 0, sizeof(in)); tv_scroll_keys(&sc, &in, 2010, 10);
		in.down = 1;
		for (t = 3000; t <= 3300; t += 10) tv_scroll_keys(&sc, &in, t, 10);
		memset(&in, 0, sizeof(in)); tv_scroll_keys(&sc, &in, 3310, 10);
		CHECK(sc.back == 9 - 1 - 0, "hold down 300 ms: %d", sc.back);       /* press, repeat only after 400 ms */
		for (t = 4000; t < 5000; t += 10) { in.down = 1; tv_scroll_keys(&sc, &in, t, 10); }
		CHECK(sc.back == 0, "back never below 0: %d", sc.back);

		memset(&sc, 0, sizeof(sc)); memset(&in, 0, sizeof(in));
		in.left = 1;
		for (t = 100; t <= 600; t += 10) tv_scroll_keys(&sc, &in, t, 12);
		CHECK(sc.back == 12, "left held: one page, got %d", sc.back);
		memset(&in, 0, sizeof(in)); tv_scroll_keys(&sc, &in, 700, 12);
		in.right = 1; tv_scroll_keys(&sc, &in, 710, 12);
		CHECK(sc.back == 0, "right: one page newer, got %d", sc.back);
		memset(&in, 0, sizeof(in)); tv_scroll_keys(&sc, &in, 720, 0);
		in.left = 1; tv_scroll_keys(&sc, &in, 730, 0);
		CHECK(sc.back == 1, "page of at least 1, got %d", sc.back);

		memset(&sc, 0, sizeof(sc)); memset(&in, 0, sizeof(in));
		in.stick_y = 60;
		for (t = 1000; t <= 1300; t += 10) tv_scroll_keys(&sc, &in, t, 10);
		CHECK(sc.back == 2 || sc.back == 3, "stick 60 for 300 ms: %d", sc.back);
		memset(&sc, 0, sizeof(sc)); in.stick_y = 120;
		for (t = 1000; t <= 1300; t += 10) tv_scroll_keys(&sc, &in, t, 10);
		CHECK(sc.back >= 7 && sc.back <= 9, "stick 120 for 300 ms: %d", sc.back);
		in.stick_y = -120;
		for (t = 2000; t <= 2300; t += 10) tv_scroll_keys(&sc, &in, t, 10);
		CHECK(sc.back == 0, "stick down goes newer: %d", sc.back);
		in.stick_y = 30; tv_scroll_keys(&sc, &in, 3000, 10);
		CHECK(sc.back == 0, "stick dead zone: %d", sc.back);

		memset(&sc, 0, sizeof(sc));
		sc.back = 10; sc.seen = 100; sc.last_key = 1000;
		tv_scroll_follow(&sc, 105, 2000);
		CHECK(sc.back == 15 && sc.seen == 105, "follow: back %d seen %u", sc.back, sc.seen);
		tv_scroll_follow(&sc, 105, 1000 + 60001);
		CHECK(sc.back == 0, "back to newest after a minute: %d", sc.back);
		sc.back = 4; sc.seen = 50; tv_scroll_follow(&sc, 40, 1000 + 60000);
		CHECK(sc.back == 4 && sc.seen == 40, "log shrank: back %d", sc.back);

		/* a full ring: the lines kept stay at 100, a running counter still goes up: the scrolled view stays on the same text */
		memset(&sc, 0, sizeof(sc));
		sc.back = 10; sc.seen = 1000; sc.last_key = 5000;
		for (unsigned said = 1001; said <= 1005; said++) tv_scroll_follow(&sc, said, 5100);
		CHECK(sc.back == 15 && sc.seen == 1005, "full ring, running counter: back %d seen %u", sc.back, sc.seen);
		tv_scroll sc2; memset(&sc2, 0, sizeof(sc2));
		sc2.back = 10; sc2.seen = 100; sc2.last_key = 5000;
		for (int k = 0; k < 5; k++) tv_scroll_follow(&sc2, 100, 5100);        /* what a flat line count gives: the view drifts */
		CHECK(sc2.back == 10, "flat count does not follow (the bug this replaces): back %d", sc2.back);

		st = base(27); st.log = log200; st.back = 500;
		static tv_screen o;
		tv_layout(&st, &o);
		CHECK(o.back == 200 - o.log_rows, "clamp: back %d log_rows %d", o.back, o.log_rows);
		st.back = -5; tv_layout(&st, &o);
		CHECK(o.back == 0, "negative back: %d", o.back);
		CHECK(tv_count_lines("") == 0 && tv_count_lines("a\n") == 1 && tv_count_lines("a\nb") == 2 && tv_count_lines("a\n\nb\n\n") == 3,
		      "tv_count_lines");
	}
	free(log200); free(longlog);
	if (fails) { printf("%d tvscreen checks failed\n", fails); return 1; }
	printf("tvscreen: ok\n");
	return 0;
}
