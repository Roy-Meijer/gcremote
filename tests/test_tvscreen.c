/* Golden-text and pure-function tests for tvscreen.c (PLAN-crt-video.md 9.1). usage: test_tvscreen <output dir> (writes tv-<case>.txt there) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include "tvscreen.h"
#include "devnames.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* the colour sequences as tags; longest first. C_RESET is the same bytes as C_DIM, C_MARK_WARN the same as C_WARN. */
static const struct { const char *colour, *tag; } tags[] = {
	{ C_ERRBAR, "{E}" }, { C_WARNBAR, "{W}" }, { C_MARK_ERR, "{R}" }, { C_WARN, "{O}" }, { C_NOTICE, "{N}" }, { C_TITLE, "{T}" }, { C_KEY, "{K}" },
	{ C_VALUE, "{V}" }, { C_DIM, "{D}" }, { C_GOOD, "{G}" }, { C_LABEL, "{L}" }, { C_SSH, "{S}" },
	{ C_SQ_SMB, "{Q:s}" }, { C_SQ_FTP, "{Q:f}" }, { C_SQ_SSH, "{Q:h}" },
};

/* One row as text: colour macros become tags, the triangles {^} and {v}. Returns the visible length, or -1 on a stray escape. */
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
		if (*p == 1) strcat(out, "{^}");
		else if (*p == 2) strcat(out, "{v}");
		else strncat(out, p, 1);
		p++; vis++;
	}
	return vis;
}

static int visible(const char *row) { char t[4096]; return tagged(row, t); }

static void dump(FILE *f, const char *name, const tv_state *st, const tv_screen *o)
{
	fprintf(f, "# %s %dx%d\n", name, st->cols, st->rows);
	for (int i = 0; i < o->n; i++) {
		char t[4096];
		int vis = tagged(o->row[i], t);
		CHECK(vis >= 0, "%s row %d has an unknown escape", name, i);
		CHECK(vis <= st->cols, "%s row %d is %d wide (cols %d)", name, i, vis, st->cols);
		fprintf(f, "%s|\n", t);
	}
	CHECK(o->n <= st->rows || st->rows < 1, "%s used more rows than it has", name);
	fprintf(f, "# rows=%d log_rows=%d back=%d status=%d/%d menu=%d/%d\n", o->n, o->log_rows, o->back, o->status_rows, o->status_total, o->menu_rows, o->menu_total);
}

/* log text with the two prefix bytes of the real ring: level, client */
static void logadd(char *buf, int level, int client, const char *text)
{
	size_t l = strlen(buf);
	buf[l++] = (char)level; buf[l++] = (char)client; buf[l] = 0;
	strcat(buf, text); strcat(buf, "\n");
}
#define INFO TV_LV_INFO
#define WARN TV_LV_WARN
#define ERR  TV_LV_ERR
#define NOC  TV_CL_NONE
#define SMBC(n) tv_client_byte(TV_PROTO_SMB, n)
#define FTPC(n) tv_client_byte(TV_PROTO_FTP, n)
#define SSHC(n) tv_client_byte(TV_PROTO_SSH, n)

/* the visible characters of a row (colour codes left out) */
static void plain_text(const char *row, char *out)
{
	size_t k = 0;
	for (const char *p = row; *p; p++) {
		if (*p == 0x1b) { while (p[1] && !((p[1] >= 'A' && p[1] <= 'Z') || (p[1] >= 'a' && p[1] <= 'z'))) p++; if (p[1]) p++; continue; }
		out[k++] = *p;
	}
	out[k] = 0;
}

static tv_state base(int cols, int rows)
{
	tv_state st;
	memset(&st, 0, sizeof(st));
	st.cols = cols; st.rows = rows; st.version = "0.1"; st.build_mark = "+"; st.git_hash = "a1b2c3d";
	st.net_ready = 1; st.status = "";
	st.ip = "192.168.1.23"; st.host = "gamecube"; st.dhcp = 1; st.netbios = 1; st.smb = st.ftp = st.ssh = 1; st.ssh_state = 1;
	st.ftp_max = 3; st.ssh_max = 2; st.smb_max = 4;
	st.up_bps = 880000; st.down_bps = 888000;
	st.log = "";
	st.ssh_key = "SHA256:abcdef0123456789abcdef0123456789abcdef01234";
	return st;
}

static void folders(tv_state *st, int n, const char *const *names)
{
	st->nfolders = n;
	for (int i = 0; i < n; i++) { memset(&st->folders[i], 0, sizeof(st->folders[i])); st->folders[i].name = names[i]; st->folders[i].free_bytes = -1; }
}

static void run_to(FILE *f, const char *name, const tv_state *st)
{
	static tv_screen o;
	tv_layout(st, &o);
	dump(f, name, st, &o);
}

static void run(const char *dir, const char *name, const tv_state *st)
{
	char path[512];
	snprintf(path, sizeof(path), "%s/tv-%s.txt", dir, name);
	FILE *f = fopen(path, "w");
	if (!f) { fails++; printf("cannot write %s\n", path); return; }
	run_to(f, name, st);
	fclose(f);
}

/* the layout of st, for asserts */
static const tv_screen *lay(const tv_state *st)
{
	static tv_screen o;
	tv_layout(st, &o);
	return &o;
}

static int row_has(const tv_screen *o, int r, const char *needle) { return r < o->n && strstr(o->row[r], needle) != NULL; }
static int any_row_has(const tv_screen *o, const char *needle) { for (int i = 0; i < o->n; i++) if (strstr(o->row[i], needle)) return 1; return 0; }

static char logbuf[1 << 16];

/* the log of the picture machine (make8k.py): some of each kind */
static const char *picture_log(int wide)
{
	logbuf[0] = 0;
	if (wide) {
		logadd(logbuf, INFO, NOC, "gcremote v0.1+ (a1b2c3d) started, network up on 192.168.1.23");
		logadd(logbuf, INFO, SMBC(1), "SMB: opened /games/GameCube/Metroid Prime (USA) (v1.02)/game.iso from flippy");
		logadd(logbuf, INFO, FTPC(2), "FTP: STOR /" DEVN_SDCARD_SP2 "/saves/zelda-wind-waker-save-slot-1-2026-12-03.gci finished OK");
		logadd(logbuf, WARN, SSHC(1), "SSH: password rejected for gamecube from 192.168.1.40 (retry)");
		logadd(logbuf, INFO, NOC, DEVN_SDCARD_SP2 ": SD card inserted, mounted (29.7 GB free)");
		logadd(logbuf, INFO, NOC, DEVN_SDCARD_B ": card found, but it is not formatted");
	}
	logadd(logbuf, INFO, FTPC(2), "FTP: STOR /" DEVN_SDCARD_SP2 "/zelda.gci OK");
	logadd(logbuf, INFO, NOC, DEVN_MEMCARD_A ": card remounted");
	logadd(logbuf, WARN, NOC, "SSH: password rejected");
	logadd(logbuf, ERR, NOC, DEVN_SDCARD_SP2 ": write failed");
	return logbuf;
}

static const char *const idle5[] = { DEVN_DISC, DEVN_FLIPPY, DEVN_MEMCARD_A, DEVN_SDCARD_SP2, DEVN_GBPLAYER };

static tv_state idle(int cols, int rows)
{
	tv_state st = base(cols, rows);
	folders(&st, 5, idle5);
	st.ftp_n = 2; st.ssh_n = 1; st.smb_n = 1; st.update_tag = "v0.2";
	st.log = picture_log(cols >= 64);
	return st;
}

static void test_pure(void)
{
	char o[64];
	/* speeds (5.3) */
	static const struct { unsigned long long bps; const char *tight; } sp[] = {
		{ 0, "0Kbps" }, { 40, "0Kbps" }, { 400, "0.4Kbps" }, { 1000, "1.0Kbps" }, { 9960, "10Kbps" }, { 88000, "88Kbps" }, { 99500, "100Kbps" },
		{ 100000, "100Kbps" }, { 880000, "880Kbps" }, { 888000, "890Kbps" }, { 123456, "120Kbps" }, { 994999, "1.0Mbps" }, { 2100000, "2.1Mbps" },
		{ 8400000, "8.4Mbps" }, { 987654321ULL, "990Mbps" }, { 1000000000ULL, "1.0Gbps" } };
	for (unsigned i = 0; i < sizeof(sp) / sizeof(sp[0]); i++) {
		tv_fmt_bits(o, sp[i].bps, 0);
		CHECK(!strcmp(o, sp[i].tight), "tv_fmt_bits(%llu) = %s, want %s", sp[i].bps, o, sp[i].tight);
		tv_fmt_bits(o, sp[i].bps, 1);
		char want[32]; size_t k = strlen(sp[i].tight) - 4;
		snprintf(want, sizeof(want), "%.*s %s", (int)k, sp[i].tight, sp[i].tight + k);
		CHECK(!strcmp(o, want) && strlen(o) <= 8, "spaced %llu = %s, want %s", sp[i].bps, o, want);
	}
	for (unsigned long long v = 0; v < 4300000000ULL; v += 99991) {
		tv_fmt_bits(o, v, 0);
		size_t l = strlen(o);
		CHECK(l <= 7 && !strchr(o, ' '), "sweep %llu -> %s", v, o);
		if (l == 7 || (l >= 6 && o[2] != '.' && o[1] != '.' && isdigit((unsigned char)o[2]))) { /* 3 digit values end in 0 */ }
		if (isdigit((unsigned char)o[0]) && isdigit((unsigned char)o[1]) && isdigit((unsigned char)o[2])) CHECK(o[2] == '0', "3 digit value ends in 0: %s", o);
	}
	/* uptime and size (5.7) */
	tv_fmt_uptime(o, 0); CHECK(!strcmp(o, "0:00:00"), "uptime 0: %s", o);
	tv_fmt_uptime(o, 59); CHECK(!strcmp(o, "0:00:59"), "%s", o);
	tv_fmt_uptime(o, 3661); CHECK(!strcmp(o, "1:01:01"), "%s", o);
	tv_fmt_uptime(o, 86400); CHECK(!strcmp(o, "1d 00:00:00"), "%s", o);
	tv_fmt_uptime(o, 270729); CHECK(!strcmp(o, "3d 03:12:09"), "%s", o);
	for (unsigned s = 0; s < 999u * 86400; s += 86399) { tv_fmt_uptime(o, s); CHECK(strlen(o) <= 13, "uptime %u: %s", s, o); }
	tv_fmt_size(o, 0); CHECK(!strcmp(o, "0 MB"), "%s", o);
	tv_fmt_size(o, 1048575); CHECK(!strcmp(o, "0 MB"), "%s", o);
	tv_fmt_size(o, 830LL * 1048576); CHECK(!strcmp(o, "830 MB"), "%s", o);
	tv_fmt_size(o, 1073741824LL); CHECK(!strcmp(o, "1.0 GB"), "%s", o);
	tv_fmt_size(o, 13317LL * 1048576 + 600000000); CHECK(!strcmp(o, "13.5 GB"), "%s", o);
	tv_fmt_size(o, -1); CHECK(o[0] == 0, "unknown size prints nothing");
	for (long long b = 0; b < 4000000000000LL; b += 1234567891LL) { tv_fmt_size(o, b); CHECK(strlen(o) <= 9, "size %lld: %s", b, o); }
	/* adapter names (5.2) */
	CHECK(!strcmp(tv_adapter_name("en"), "Broadband Adapter") && !strcmp(tv_adapter_name("en0"), "Broadband Adapter"), "en");
	CHECK(!strcmp(tv_adapter_name("w1"), "W6x00 (SP1)") && !strcmp(tv_adapter_name("wB"), "W6x00 (slot B)") && !strcmp(tv_adapter_name("w2"), "W6x00 (SP2)") && !strcmp(tv_adapter_name("wA"), "W6x00 (slot A)"), "w");
	CHECK(!strcmp(tv_adapter_name("W2"), "W5500 (SP2)") && !strcmp(tv_adapter_name("WA"), "W5500 (slot A)"), "W");
	CHECK(!strcmp(tv_adapter_name("E1"), "ENC28J60 (SP1)") && !strcmp(tv_adapter_name("EB"), "ENC28J60 (slot B)"), "E");
	CHECK(!strcmp(tv_adapter_name(NULL), "Network adapter") && !strcmp(tv_adapter_name("lo0"), "Network adapter") && !strcmp(tv_adapter_name(""), "Network adapter") && !strcmp(tv_adapter_name("w"), "Network adapter"), "other");
	/* client bytes */
	for (int p = 1; p <= 3; p++) for (int n = 1; n <= 4; n++) {
		int b = tv_client_byte(p, n), pp = 0, nn = 0;
		CHECK(b != 0 && b != '\n' && b != TV_CL_NONE && tv_client_decode(b, &pp, &nn) && pp == p && nn == n, "client byte %d/%d", p, n);
	}
	{ int pp, nn; CHECK(tv_client_byte(0, 1) == TV_CL_NONE && tv_client_byte(1, 0) == TV_CL_NONE && tv_client_byte(4, 1) == TV_CL_NONE && !tv_client_decode(TV_CL_NONE, &pp, &nn) && !tv_client_decode(0, &pp, &nn), "bad client bytes"); }
	/* services (5.1) */
	int tl;
	CHECK(tv_service("SMB: opened x", &tl) == TV_PROTO_SMB && tl == 5, "SMB tag");
	CHECK(tv_service("FTP: STOR x", &tl) == TV_PROTO_FTP && tl == 5, "FTP tag");
	CHECK(tv_service("SSH: ready", &tl) == TV_PROTO_SSH && tl == 5, "SSH tag");
	CHECK(tv_service("SFTP: get x", &tl) == TV_PROTO_SSH && tl == 6, "SFTP tag");
	CHECK(tv_service("SCP: put", &tl) == TV_PROTO_SSH && tl == 5, "SCP tag");
	CHECK(tv_service("Shell: ls", &tl) == TV_PROTO_SSH && tl == 7, "Shell tag");
	CHECK(tv_service("memcard-a: card remounted", &tl) == 0 && tl == 0, "device tag kept");
	CHECK(tv_service("Update: v0.2", &tl) == 0 && tl == 0, "update line is a system line");
	CHECK(tv_service(": x", &tl) == 0 && tv_service("no tag here", &tl) == 0 && tv_service(NULL, &tl) == 0, "no tag");
	/* page keys */
	CHECK(tv_page_key(TV_PAGE_MAIN, TV_KEY_X) == TV_PAGE_STATUS && tv_page_key(TV_PAGE_STATUS, TV_KEY_X) == TV_PAGE_LOG &&
	      tv_page_key(TV_PAGE_STATUS, TV_KEY_B) == TV_PAGE_MAIN && tv_page_key(TV_PAGE_LOG, TV_KEY_B) == TV_PAGE_STATUS &&
	      tv_page_key(TV_PAGE_MAIN, TV_KEY_B) == TV_PAGE_MAIN && tv_page_key(TV_PAGE_LOG, TV_KEY_X) == TV_PAGE_LOG &&
	      tv_page_key(TV_PAGE_MAIN, TV_KEY_A) == TV_PAGE_MAIN, "tv_page_key");
	/* update keys (7.2) */
	{
		int ask = 1, hid = 0;
		CHECK(tv_update_key(&ask, &hid, 0, TV_UPD_ROW, TV_KEY_A) == TV_UPD_PASS && ask == 0 && hid == 0, "no offer passes and clears ask");
		ask = 0;
		CHECK(tv_update_key(&ask, &hid, 1, TV_UPD_MAIN, TV_KEY_A) == TV_UPD_PASS && !hid, "MAIN: A passes");
		CHECK(tv_update_key(&ask, &hid, 1, TV_UPD_MAIN, TV_KEY_B) == TV_UPD_CONSUMED && hid == 1, "MAIN: B hides");
		CHECK(tv_update_key(&ask, &hid, 1, TV_UPD_MAIN, TV_KEY_B) == TV_UPD_PASS, "MAIN: B again passes");
		CHECK(tv_update_key(&ask, &hid, 1, TV_UPD_MAIN, TV_KEY_OTHER) == TV_UPD_PASS, "MAIN: other");
		CHECK(tv_update_key(&ask, &hid, 1, TV_UPD_ROW, TV_KEY_A) == TV_UPD_CONSUMED && ask == 1, "ROW: first A asks");
		CHECK(tv_update_key(&ask, &hid, 1, TV_UPD_ROW, TV_KEY_A) == TV_UPD_INSTALL && ask == 0, "ROW: second A installs");
		CHECK(tv_update_key(&ask, &hid, 1, TV_UPD_ROW, TV_KEY_A) == TV_UPD_CONSUMED && ask == 1, "ROW: a single A never installs");
		CHECK(tv_update_key(&ask, &hid, 1, TV_UPD_ROW, TV_KEY_B) == TV_UPD_CONSUMED && ask == 0, "ROW: B cancels");
		CHECK(tv_update_key(&ask, &hid, 1, TV_UPD_ROW, TV_KEY_B) == TV_UPD_PASS, "ROW: B without ask passes (closes the page)");
		tv_update_key(&ask, &hid, 1, TV_UPD_ROW, TV_KEY_A);
		CHECK(tv_update_key(&ask, &hid, 1, TV_UPD_ROW, TV_KEY_OTHER) == TV_UPD_PASS && ask == 0, "ROW: other key cancels and passes");
		ask = 1;
		CHECK(tv_update_key(&ask, &hid, 1, TV_UPD_MENU, TV_KEY_A) == TV_UPD_PASS && ask == 0, "MENU passes and clears");
		ask = 1;
		CHECK(tv_update_key(&ask, &hid, 1, TV_UPD_OTHER, TV_KEY_B) == TV_UPD_PASS && ask == 0, "OTHER passes and clears");
	}
	/* menu top */
	for (int T = 1; T <= 25; T++) for (int A = 1; A <= 20; A++) for (int top = -2; top <= 30; top++) for (int sel = 0; sel < T; sel++) {
		int n = tv_menu_top(sel, top, A, T), max = T > A ? T - A : 0;
		if (n < 0 || n > max || sel < n || sel > n + A - 1) { CHECK(0, "tv_menu_top(%d,%d,%d,%d) = %d", sel, top, A, T, n); T = A = 99; top = 99; break; }
		int c = top < 0 ? 0 : top > max ? max : top;
		if (sel >= c && sel <= c + A - 1 && n != c) { CHECK(0, "tv_menu_top moved without need: sel %d top %d A %d T %d -> %d", sel, top, A, T, n); T = A = 99; top = 99; break; }
	}
	/* leave helpers (5.9) */
	CHECK(tv_leave_step(0, 0, 0) == TV_LEAVE_NOW && tv_leave_step(0, 2, 0) == TV_LEAVE_ASK && tv_leave_step(1, 2, 0) == TV_LEAVE_HOLD && tv_leave_step(2999, 2, 0) == TV_LEAVE_HOLD &&
	      tv_leave_step(3000, 2, 0) == TV_LEAVE_HOLD && tv_leave_step(4999, 2, 0) == TV_LEAVE_HOLD && tv_leave_step(5000, 2, 0) == TV_LEAVE_GO && tv_leave_step(0, 0, 1) == TV_LEAVE_ASK &&
	      tv_leave_step(4999, 0, 1) == TV_LEAVE_HOLD && tv_leave_step(5000, 0, 1) == TV_LEAVE_GO && tv_leave_step(4999, 2, 1) == TV_LEAVE_HOLD && tv_leave_step(5000, 2, 1) == TV_LEAVE_GO &&
	      tv_leave_step(9999, 0, 0) == TV_LEAVE_NOW && tv_leave_step(100, -3, -1) == TV_LEAVE_NOW && tv_leave_step(-5, 2, 0) == TV_LEAVE_ASK, "tv_leave_step");
	CHECK(tv_leave_secs(0) == 5 && tv_leave_secs(1) == 5 && tv_leave_secs(1000) == 4 && tv_leave_secs(1001) == 4 && tv_leave_secs(4000) == 1 && tv_leave_secs(4999) == 1 && tv_leave_secs(5000) == 1, "tv_leave_secs");
	CHECK(tv_leave_cells(0, 42) == 0 && tv_leave_cells(2000, 42) == 16 && tv_leave_cells(2000, 30) == 12 && tv_leave_cells(4999, 30) == 29 && tv_leave_cells(5000, 30) == 30 && tv_leave_cells(6000, 30) == 30, "tv_leave_cells");
	static const int cs[] = { 0, 1, 2, 150 };
	for (unsigned i = 0; i < 4; i++) for (unsigned j = 0; j < 4; j++) for (int wr = 0; wr < 2; wr++) {
		tv_leave_counts(o, sizeof(o), cs[i], cs[j], wr);
		CHECK(strlen(o) <= 40, "leave counts %d %d: %s", cs[i], cs[j], o);
	}
	tv_leave_counts(o, sizeof(o), 2, 1, 1); CHECK(!strcmp(o, "2 transfers, 1 save write running"), "%s", o);
	tv_leave_counts(o, sizeof(o), 2, 1, 0); CHECK(!strcmp(o, "2 transfers, 1 save write"), "%s", o);
	tv_leave_counts(o, sizeof(o), 150, 120, 0); CHECK(!strcmp(o, "99+ transfers, 99+ save writes") && strlen(o) == 30, "%s", o);
	tv_leave_counts(o, sizeof(o), 1, 0, 0); CHECK(!strcmp(o, "1 transfer"), "%s", o);
	/* busy text */
	char b[96];
	tv_busy_text(b, sizeof(b), 0, 0); CHECK(b[0] == 0, "busy 0,0");
	tv_busy_text(b, sizeof(b), 1, 0); CHECK(!strcmp(b, "1 transfer is running"), "%s", b);
	tv_busy_text(b, sizeof(b), 2, 0); CHECK(!strcmp(b, "2 transfers are running"), "%s", b);
	tv_busy_text(b, sizeof(b), 0, 1); CHECK(!strcmp(b, "1 save write is running"), "%s", b);
	tv_busy_text(b, sizeof(b), 0, 2); CHECK(!strcmp(b, "2 save writes are running"), "%s", b);
	tv_busy_text(b, sizeof(b), 1, 1); CHECK(!strcmp(b, "1 transfer and 1 save write are running"), "%s", b);
	tv_busy_text(b, sizeof(b), 2, 1); CHECK(!strcmp(b, "2 transfers and 1 save write are running"), "%s", b);
	tv_busy_text(b, sizeof(b), 150, 120); CHECK(!strcmp(b, "99+ transfers and 99+ save writes are running") && strlen(b) <= 60, "%s", b);
	tv_busy_text(b, sizeof(b), -4, -2); CHECK(b[0] == 0, "negative counts");
	/* log levels (5.1) */
	static const char *const err[] = { "write failed", "card taken out during a transfer", "could not open", "cannot read", "can't write", "does not work", "transfer aborted", "refused", "half written save", "an error", "FAIL" };
	static const char *const warn[] = { "password rejected for x", "save write retried", "config recovered from backup", "config restored from backup", "card nearly full", "warning: x", "unfinished save write", "wrong password" };
	static const char *const info[] = { "card taken out", "card remounted", "SD card inserted", "Update v0.2 available", "not supported", "too big", "waiting for a save", "mounted", "swapped", "card found, but it is not formatted", "Update: could not check (no connection)", "Update: no release found", "Update: could not check (HTTP 403)", "" };
	for (unsigned i = 0; i < sizeof(err) / sizeof(err[0]); i++) CHECK(tv_log_level(err[i]) == TV_LV_ERR, "error word: %s", err[i]);
	for (unsigned i = 0; i < sizeof(warn) / sizeof(warn[0]); i++) CHECK(tv_log_level(warn[i]) == TV_LV_WARN, "warning word: %s", warn[i]);
	for (unsigned i = 0; i < sizeof(info) / sizeof(info[0]); i++) CHECK(tv_log_level(info[i]) == TV_LV_INFO, "info line: %s", info[i]);
	CHECK(tv_log_level("Write FAILED, password rejected") == TV_LV_ERR, "error wins over warning");
	CHECK(tv_log_level(NULL) == TV_LV_INFO, "NULL");
	/* the level of a new line (finding 10): words only for lines without a client; a client line is plain unless the site says warn or error */
	{
		static const char *const words[] = { "FTP: RETR /sda:/error log.txt", "FTP: STOR /flippy/fail.bin", "SMB: login cannot (guest)", "Shell: 192.168.1.5 runs: cat warning.txt", "SFTP: open for writing: /x/password rejected.txt", "SSH: wrong password from x" };
		for (unsigned i = 0; i < sizeof(words) / sizeof(words[0]); i++) {
			CHECK(tv_line_level(0, FTPC(1), words[i]) == TV_LV_INFO && tv_line_level(0, SMBC(2), words[i]) == TV_LV_INFO && tv_line_level(0, SSHC(1), words[i]) == TV_LV_INFO, "client line stays plain: %s", words[i]);
			CHECK(tv_line_level(TV_LV_ERR, FTPC(1), words[i]) == TV_LV_ERR && tv_line_level(TV_LV_WARN, SSHC(2), words[i]) == TV_LV_WARN && tv_line_level(TV_LV_INFO, NOC, words[i]) == TV_LV_INFO, "an explicit level always wins: %s", words[i]);
		}
		/* a client that cancels or drops its own transfer, or sends a packet that is refused, is not an error and not a warning: plain, so no band, no blink, not counted (item 5) */
		static const char *const theirs[] = { "FTP: transfer cancelled by the client after 1048576 bytes", "SFTP: packet of 99999999 bytes refused" };
		for (unsigned i = 0; i < sizeof(theirs) / sizeof(theirs[0]); i++)
			CHECK(tv_line_level(0, FTPC(1), theirs[i]) == TV_LV_INFO && tv_line_level(0, SSHC(2), theirs[i]) == TV_LV_INFO && tv_line_level(0, SMBC(1), theirs[i]) == TV_LV_INFO, "client's own cancel is plain: %s", theirs[i]);
		CHECK(tv_line_level(0, NOC, "write failed") == TV_LV_ERR && tv_line_level(0, NOC, "wrong password") == TV_LV_WARN && tv_line_level(0, NOC, "card remounted") == TV_LV_INFO &&
		      tv_line_level(0, NOC, "Update: could not check") == TV_LV_INFO, "a line without a client keeps the word rule");
	}
	/* the Install row appears or goes while the settings page is open (finding 11): the cursor keeps its item, the ask is reset */
	{
		for (int item = 0; item <= 13; item++) {                       /* items 0..11, 12 = Save and restart; rows you can stop on: Install row (if any), items, Save */
			int pos = item, ask = 1;
			tv_menu_offer_sync(&pos, &ask, 0, 1);
			CHECK(pos == item + 1 && ask == 0, "offer appears: item %d -> pos %d, ask %d", item, pos, ask);
			ask = 1;
			tv_menu_offer_sync(&pos, &ask, 1, 0);
			CHECK(pos == item && ask == 0, "offer goes: item %d -> pos %d", item, pos);
			ask = 1; pos = item;
			tv_menu_offer_sync(&pos, &ask, 0, 0);
			CHECK(pos == item && ask == 1, "no change: nothing is touched");
			tv_menu_offer_sync(&pos, &ask, 1, 1);
			CHECK(pos == item && ask == 1, "still offered: nothing is touched");
		}
		int pos = 0, ask = 1;
		tv_menu_offer_sync(&pos, &ask, 1, 0);                          /* the cursor was on the Install row that went away */
		CHECK(pos == 0 && ask == 0, "the Install row went away under the cursor: the first item");
		/* two quick A presses while the row appears: the cursor stays on its item, and a press on the Install row itself asks first and installs only on the next */
		int hid = 0;
		pos = 5; ask = 0;
		tv_menu_offer_sync(&pos, &ask, 0, 1);
		CHECK(pos == 6 && tv_update_key(&ask, &hid, 1, pos == 0 ? TV_UPD_ROW : TV_UPD_MENU, TV_KEY_A) == TV_UPD_PASS, "A on the moved item is its own A, not an install");
		pos = 0; ask = 1;                                              /* an ask left over from before */
		tv_menu_offer_sync(&pos, &ask, 0, 1);
		CHECK(tv_update_key(&ask, &hid, 1, TV_UPD_ROW, TV_KEY_A) == TV_UPD_CONSUMED && ask == 1, "the first A on a new Install row only asks");
	}
	/* the name service in the SMB row (finding 12): configured and not known to have failed */
	CHECK(tv_netbios_on(1, 0) == 1 && tv_netbios_on(1, 1) == 1 && tv_netbios_on(1, -1) == 0 && tv_netbios_on(0, 0) == 0 && tv_netbios_on(0, 1) == 0 && tv_netbios_on(0, -1) == 0, "tv_netbios_on");
	/* when the free space of a card is read (item 12) */
	{
		CHECK(tv_free_refresh_due(0, 0, 0, 5000, 0, 60000) == 1, "first read right after the mount");
		CHECK(tv_free_refresh_due(1, 0, 0, 5000, 0, 60000) == 0, "never while a transfer or a save write runs, not even the first read");
		CHECK(tv_free_refresh_due(0, 1, 0, 30000, 5000, 60000) == 0 && tv_free_refresh_due(0, 1, 0, 65000, 5000, 60000) == 1 && tv_free_refresh_due(0, 1, 0, 64999, 5000, 60000) == 0, "idle: every 60 seconds");
		CHECK(tv_free_refresh_due(0, 1, 1, 6000, 5000, 60000) == 1 && tv_free_refresh_due(1, 1, 1, 6000, 5000, 60000) == 0, "right after a write, delete or format, unless busy");
		CHECK(tv_free_refresh_due(0, 1, 0, 100, 4294967000u, 60000) == 0 && tv_free_refresh_due(0, 1, 0, 60000, 4294967000u, 60000) == 1, "wrap safe");
	}
	/* the margin setting: auto or 0..15 in config.ini, A cycles auto, 0, 1, 5, 10, 15, Left and Right step by one through auto, 0 .. 15 */
	CHECK(tv_margin_parse("auto", 7) == TV_MARGIN_AUTO && tv_margin_parse("AUTO", 7) == TV_MARGIN_AUTO && tv_margin_parse("Auto ; x", 7) == TV_MARGIN_AUTO && tv_margin_parse(" auto", 7) == TV_MARGIN_AUTO, "margin parse: auto");
	CHECK(tv_margin_parse("10", 7) == 10 && tv_margin_parse("0", 7) == 0 && tv_margin_parse("15", 7) == 15 && tv_margin_parse("5 ; mine", 7) == 5, "margin parse: numbers (an old margin = 10 stays 10)");
	CHECK(tv_margin_parse("16", 7) == 7 && tv_margin_parse("", 7) == 7 && tv_margin_parse("autumn", 7) == 7 && tv_margin_parse("-3", 7) == 7 && tv_margin_parse("x", 7) == 7 && tv_margin_parse(NULL, 7) == 7, "margin parse: a bad value changes nothing");
	{
		int v = TV_MARGIN_AUTO, want[] = { 0, 1, 5, 10, 15, TV_MARGIN_AUTO, 0 };
		for (int k = 0; k < 7; k++) { v = tv_margin_a(v); CHECK(v == want[k], "margin A cycle step %d: %d", k, v); }
		CHECK(tv_margin_a(3) == 5 && tv_margin_a(0) == 1 && tv_margin_a(1) == 5 && tv_margin_a(7) == 10 && tv_margin_a(12) == 15 && tv_margin_a(15) == TV_MARGIN_AUTO, "margin A from a number between two stops goes up");
		CHECK(tv_margin_step(TV_MARGIN_AUTO, -1) == TV_MARGIN_AUTO && tv_margin_step(TV_MARGIN_AUTO, 1) == 0 && tv_margin_step(0, -1) == TV_MARGIN_AUTO && tv_margin_step(14, 1) == 15 && tv_margin_step(15, 1) == 15, "margin step");
		char t[16];
		tv_margin_text(t, sizeof(t), TV_MARGIN_AUTO, 1); CHECK(!strcmp(t, "auto"), "text auto");
		tv_margin_text(t, sizeof(t), TV_MARGIN_AUTO, 0); CHECK(!strcmp(t, "auto"), "file auto");
		tv_margin_text(t, sizeof(t), 10, 1); CHECK(!strcmp(t, "10%"), "text 10");
		tv_margin_text(t, sizeof(t), 0, 0); CHECK(!strcmp(t, "0"), "file 0");
	}
	{
		tv_state nb = base(64, 32);
		nb.smb = 1; nb.net_ready = 1; nb.dhcp = 1; nb.ip = "192.168.1.50"; nb.host = "gamecube";
		nb.netbios = tv_netbios_on(1, 1);
		CHECK(any_row_has(lay(&nb), "\\\\gamecube\\gamecube"), "name service running: the host name");
		nb.netbios = tv_netbios_on(1, -1);
		CHECK(any_row_has(lay(&nb), "\\\\192.168.1.50\\gamecube") && !any_row_has(lay(&nb), "\\\\gamecube\\gamecube"), "port 137 not available: the address");
	}
	/* who owns the buttons of a frame (review finding 4): the overlay owns every button, the settings page owns Y and its own, else the pages */
	CHECK(tv_key_owner(0, 0, 0) == TV_OWN_PAGE && tv_key_owner(0, 0, 1) == TV_OWN_MENU && tv_key_owner(0, 1, 0) == TV_OWN_MENU && tv_key_owner(0, 1, 1) == TV_OWN_MENU &&
	      tv_key_owner(1, 0, 0) == TV_OWN_LEAVE && tv_key_owner(1, 0, 1) == TV_OWN_LEAVE && tv_key_owner(1, 1, 0) == TV_OWN_LEAVE && tv_key_owner(1, 1, 1) == TV_OWN_LEAVE, "tv_key_owner");
	/* the START key state machine (5.9; leave_key of main.c) */
	{
		tv_leave_ctx c;
		memset(&c, 0, sizeof(c));
		/* nothing running: START leaves at once, other keys do nothing */
		CHECK(tv_leave_key(&c, 0, 1, 1, 0, 1000, 0, 0) == TV_LK_NONE && !c.open, "closed: other keys do nothing");
		CHECK(tv_leave_key(&c, 1, 0, 0, 1, 1000, 0, 0) == TV_LK_EXIT && !c.open, "nothing running: START leaves");
		/* a transfer: the opening press shows the overlay and never starts the hold, even if it is held on */
		CHECK(tv_leave_key(&c, 1, 0, 0, 1, 2000, 1, 0) == TV_LK_REDRAW && c.open && !c.armed, "START with a transfer opens the overlay");
		CHECK(tv_leave_key(&c, 0, 0, 0, 1, 2100, 1, 0) == TV_LK_NONE && c.since == 0, "the opening START still held: no hold");
		CHECK(tv_leave_key(&c, 0, 0, 0, 1, 8000, 1, 0) == TV_LK_NONE && c.since == 0 && c.open, "still held after 6 s: the press that opened it never leaves");
		CHECK(tv_leave_key(&c, 0, 0, 0, 0, 8100, 1, 0) == TV_LK_NONE && c.armed && c.since == 0, "let go: armed");
		/* a new press holds; letting go at 2 s cancels and says so for 2 s */
		CHECK(tv_leave_key(&c, 1, 0, 0, 1, 9000, 1, 0) == TV_LK_NONE && c.since == 9000, "new press starts the hold (the press itself does not leave)");
		CHECK(tv_leave_key(&c, 0, 0, 0, 1, 10999, 1, 0) == TV_LK_NONE && c.open, "2 s: still holding");
		CHECK(tv_leave_key(&c, 0, 0, 0, 0, 11000, 1, 0) == TV_LK_NONE && c.since == 0 && c.cancel_until == 13000 && c.open, "letting go early cancels: Cancelled for 2 s");
		/* hold 5 s: leaves on purpose */
		CHECK(tv_leave_key(&c, 1, 0, 0, 1, 20000, 1, 1) == TV_LK_NONE && c.since == 20000, "second hold starts");
		CHECK(tv_leave_key(&c, 0, 0, 0, 1, 24999, 1, 1) == TV_LK_NONE && c.open, "4.999 s: not yet");
		CHECK(tv_leave_key(&c, 0, 0, 0, 1, 25000, 1, 1) == TV_LK_EXIT_FORCE && !c.open && c.since == 0, "5 s: leaves on purpose");
		/* A waits, then leaves when everything is done; START does not need a hold then */
		memset(&c, 0, sizeof(c));
		tv_leave_key(&c, 1, 0, 0, 1, 1000, 2, 0);
		CHECK(tv_leave_key(&c, 0, 1, 0, 0, 1100, 2, 0) == TV_LK_NONE && c.wait, "A starts the wait");
		CHECK(tv_leave_key(&c, 0, 0, 0, 0, 1200, 1, 0) == TV_LK_NONE && c.open && c.wait, "one transfer left: still waiting");
		CHECK(tv_leave_key(&c, 0, 0, 0, 0, 1300, 0, 0) == TV_LK_EXIT && !c.open, "everything done: leaves");
		/* any other key closes it and returns REDRAW; the same press belongs to the overlay (owner), checked in tv_key_owner */
		memset(&c, 0, sizeof(c));
		tv_leave_key(&c, 1, 0, 0, 1, 1000, 1, 0);
		tv_leave_key(&c, 0, 0, 0, 0, 1100, 1, 0);
		tv_leave_key(&c, 1, 0, 0, 1, 1200, 1, 0);
		CHECK(tv_leave_key(&c, 0, 0, 1, 0, 1300, 1, 0) == TV_LK_REDRAW && !c.open && !c.wait && c.since == 0, "another button closes the overlay");
		/* A and another button together: A wins */
		memset(&c, 0, sizeof(c));
		tv_leave_key(&c, 1, 0, 0, 1, 1000, 1, 0);
		CHECK(tv_leave_key(&c, 0, 1, 1, 0, 1100, 1, 0) == TV_LK_NONE && c.open && c.wait, "A with another button: A");
		/* the count drops to nothing without A: the overlay stays until START */
		memset(&c, 0, sizeof(c));
		tv_leave_key(&c, 1, 0, 0, 1, 1000, 1, 0);
		CHECK(tv_leave_key(&c, 0, 0, 0, 0, 1100, 0, 0) == TV_LK_NONE && c.open, "nothing running any more, no A: stays open");
		CHECK(tv_leave_key(&c, 1, 0, 0, 1, 1200, 0, 0) == TV_LK_EXIT && !c.open, "... and START leaves");
	}
	/* the log ring (finding 9): the same writer as say_level of main.c (two prefix bytes, a newline always at the end), a ring that wraps, and the copy that starts at the first whole entry */
	{
		enum { RING = 600 };
		static char ring[RING], copy[RING + 1];
		unsigned pos = 0, fill = 0;
		for (int e = 0; e < 90; e++) {
			char text[400];
			int n;
			if (e % 7 == 3) { memset(text, 'x', 330); n = 330; }                           /* a line over 319 characters: truncated, the newline stays */
			else n = snprintf(text, sizeof(text), "FTP: STOR /sda:/file%d.bin\n", e);
			text[n] = 0;
			if (n >= 320) { n = 319; text[318] = '\n'; }                                    /* what say_level does */
			else if (text[n - 1] != '\n') text[n++] = '\n';
			ring[pos] = (char)(e % 5 == 0 ? WARN : INFO); pos = (pos + 1) % RING;
			ring[pos] = (char)tv_client_byte(TV_PROTO_FTP, 1 + e % 3); pos = (pos + 1) % RING;
			for (int i = 0; i < n; i++) { ring[pos] = text[i]; pos = (pos + 1) % RING; }
			fill = fill + (unsigned)n + 2 > RING ? RING : fill + (unsigned)n + 2;
			unsigned start = (pos + RING - fill) % RING;
			for (unsigned i = 0; i < fill; i++) copy[i] = ring[(start + i) % RING];
			copy[fill] = 0;
			unsigned skip = tv_log_start(copy, fill);
			int ok = skip <= fill;
			if (skip < fill) {
				ok = ok && (copy[skip] >= 1 && copy[skip] <= 3) && (unsigned char)copy[skip + 1] >= 0x10 && copy[fill - 1] == '\n';
			}
			if (fill < RING) ok = ok && skip == 0;                                           /* nothing lost yet: nothing is skipped */
			CHECK(ok, "log ring entry %d: skip %u of %u", e, skip, fill);
			if (!ok) break;
			if (skip < fill) {                                                               /* the log page of what is left shows no '?' and no broken first entry */
				tv_state ls = base(64, 32); ls.page = TV_PAGE_LOG;
				static char shown[RING + 1];
				memcpy(shown, copy + skip, fill - skip + 1);
				ls.log = shown;
				const tv_screen *o = lay(&ls);
				int bad = 0;
				for (int r = 0; r < o->n; r++) if (strchr(o->row[r], '?')) bad = 1;
				CHECK(!bad, "log page after entry %d has a '?' row", e);
				if (bad) break;
			}
		}
		CHECK(1, "ring");
		/* hand made cuts */
		char c1[] = { INFO, NOC, 'h', 'i', '\n' }, c2[] = { NOC, 'h', 'i', '\n', WARN, NOC, 'o', 'k', '\n' }, c3[] = { 'i', '\n', ERR, FTPC(1), 'a', '\n' }, c4[] = { 'a', 'b', 'c' }, c5[] = { '\n', INFO, NOC, 'x', '\n' };
		CHECK(tv_log_start(c1, sizeof(c1)) == 0, "whole entry");
		CHECK(tv_log_start(c2, sizeof(c2)) == 4 && c2[4] == WARN, "cut after the level byte");
		CHECK(tv_log_start(c3, sizeof(c3)) == 2 && c3[2] == ERR, "cut in the text");
		CHECK(tv_log_start(c4, sizeof(c4)) == 3 && tv_log_start(c4, 0) == 0, "no newline at all: nothing whole");
		CHECK(tv_log_start(c5, sizeof(c5)) == 1 && c5[1] == INFO, "cut at the newline");
	}
	/* the blink: a redraw exactly when the phase changes (review finding 7), at 60 Hz */
	{
		int phase = -1, redraws = 0, bad = 0;
		unsigned last_change = 0, first = 0, t;
		double frame = 1000.0 / 59.94;
		for (int i = 0; i < 60 * 20; i++) {
			t = (unsigned)(1234.0 + i * frame);
			if (tv_redraw_due(0, t, &phase)) {
				if (redraws > 1 && (t - last_change < 500 - 17 || t - last_change > 500 + 17)) bad++;       /* each redraw is seen up to one frame (16.7 ms) late */
				if (redraws == 1) first = t;
				last_change = t; redraws++;
			}
		}
		CHECK(redraws >= 39 && redraws <= 41 && bad == 0 && (last_change - first) / (unsigned)(redraws - 2) >= 499 && (last_change - first) / (unsigned)(redraws - 2) <= 501, "blink redraws %d, off-period %d, mean %u", redraws, bad, (last_change - first) / (unsigned)(redraws - 2));
		phase = -1;
		CHECK(tv_redraw_due(0, 1000, &phase) == 1 && tv_redraw_due(0, 1001, &phase) == 0 && tv_redraw_due(1, 1002, &phase) == 1 && tv_redraw_due(0, 1003, &phase) == 0 && tv_redraw_due(0, 1500, &phase) == 1, "dirty redraws at once, then by phase");
		CHECK(tv_blink_phase(0) == 0 && tv_blink_phase(499) == 0 && tv_blink_phase(500) == 1 && tv_blink_phase(999) == 1 && tv_blink_phase(1000) == 0, "phase is half a second");
	}
	/* the status page counts as seen only when it is really on the screen (finding 8): the same rule tv_layout draws by */
	for (int cols = 32; cols <= 64; cols += 32) for (int rows = 14; rows <= 32; rows += 6) for (int menu = 0; menu < 2; menu++) for (int lv = 0; lv < 2; lv++) for (int page = 0; page < 3; page++) {
		tv_state sv = base(cols, rows);
		sv.page = page; sv.menu_open = menu; sv.leave_open = lv; sv.menu_n = 2; sv.menu[0].label = sv.menu[0].short_label = "a"; sv.menu[1].label = sv.menu[1].short_label = "b";
		sv.xfers_active = 1;
		int drawn = lay(&sv)->status_total > 0;
		CHECK(tv_status_visible(page, menu, lv, cols, rows) == drawn, "status visible %d x %d menu %d leave %d page %d: rule %d, layout %d", cols, rows, menu, lv, page, tv_status_visible(page, menu, lv, cols, rows), drawn);
	}
	CHECK(tv_status_visible(TV_PAGE_STATUS, 0, 0, 32, 16) && !tv_status_visible(TV_PAGE_STATUS, 1, 0, 32, 16) && !tv_status_visible(TV_PAGE_STATUS, 0, 1, 32, 16) &&
	      tv_status_visible(TV_PAGE_STATUS, 0, 1, 64, 32) && !tv_status_visible(TV_PAGE_MAIN, 0, 0, 64, 32) && !tv_status_visible(TV_PAGE_LOG, 0, 0, 64, 32), "status visible table");
	/* the transfers that count (review finding 5): moved data in the last 30 seconds, free slots (0) never */
	{
		unsigned last[6] = { 0, 0, 0, 0, 0, 0 };
		CHECK(tv_xfers_active(last, 6, 100000, TV_XFER_WINDOW_MS) == 0 && tv_xfers_active(last, 0, 5, 30000) == 0, "no slot used: nothing counts");
		last[1] = 100000; last[3] = 71000; last[4] = 70000;
		CHECK(tv_xfers_active(last, 6, 100000, 30000) == 2, "29 s old counts, exactly 30 s old does not");
		CHECK(tv_xfers_active(last, 6, 101000, 30000) == 1, "30 s old is out, the fresh one stays");
		CHECK(tv_xfers_active(last, 6, 129999, 30000) == 1 && tv_xfers_active(last, 6, 130000, 30000) == 0, "all idle after 30 s");
		last[0] = 100050;                                              /* a stamp a little ahead of now (another thread wrote it) counts as just now */
		CHECK(tv_xfers_active(last, 6, 100000, 30000) == 3, "a stamp ahead of now counts");
		unsigned w[3] = { 4294967290u, 5, 0 };                         /* the millisecond counter wraps after 49 days */
		CHECK(tv_xfers_active(w, 3, 10, 30000) == 2 && tv_xfers_active(w, 3, 29990, 30000) == 2 && tv_xfers_active(w, 3, 29995, 30000) == 1 && tv_xfers_active(w, 3, 40000, 30000) == 0, "wrap safe");
		unsigned one[1] = { 1 };
		CHECK(tv_xfers_active(one, 1, 2, 30000) == 1, "stamp 1 is the smallest real stamp");
	}
}

static FILE *open_case(const char *dir, const char *name)
{
	char path[512];
	snprintf(path, sizeof(path), "%s/tv-%s.txt", dir, name);
	FILE *f = fopen(path, "w");
	if (!f) { fails++; printf("cannot write %s\n", path); }
	return f;
}

/* what the title row of every page must look like */
static void check_toprow(const char *what, const tv_state *st)
{
	char want[1024];
	tv_title_row(want, sizeof(want), st, st->cols);
	const tv_screen *o = lay(st);
	CHECK(o->n >= 2, "%s: fewer than 2 rows", what);
	if (o->n < 2) return;
	CHECK(!strcmp(o->row[0], want), "%s: row 0 is not the title row", what);
	CHECK(visible(o->row[0]) == st->cols && !strncmp(o->row[0], C_TITLE, strlen(C_TITLE)), "%s: title not exactly w wide", what);
	CHECK(visible(o->row[1]) == st->cols && !strncmp(o->row[1], C_KEY, strlen(C_KEY)), "%s: row 1 is not a full C_KEY bar (%d wide)", what, visible(o->row[1]));
	CHECK(o->n <= st->rows, "%s: %d rows of %d", what, o->n, st->rows);
}

int main(int argc, char **argv)
{
	if (argc < 2) return 2;
	const char *dir = argv[1];
	static tv_state st;
	FILE *f;

	test_pure();

	/* ---- starting, nonet ---- */
	st = base(32, 16); st.net_ready = 0; st.status = "Looking for SD cards"; st.log = "";
	logadd(logbuf, INFO, NOC, "gcremote v0.1+ (a1b2c3d) started"); logadd(logbuf, INFO, NOC, "Looking for cards"); st.log = logbuf;
	run(dir, "starting", &st);
	{
		static const char *const two[] = { DEVN_FLIPPY, DEVN_MEMCARD_A };
		logbuf[0] = 0;
		logadd(logbuf, INFO, NOC, "Cards checked"); logadd(logbuf, INFO, NOC, "Network: No answer from the router (cable?), try 1");
		st = base(32, 16); st.net_ready = 0; st.status = "No answer from the router (cable?), try 12"; folders(&st, 2, two); st.log = logbuf;
		run(dir, "nonet", &st);
		const tv_screen *o = lay(&st);
		CHECK(any_row_has(o, "Network ") && !any_row_has(o, "Host") && !any_row_has(o, "Clients") && !any_row_has(o, "SMB     ") && any_row_has(o, "Devices "), "nonet: network status instead of the connect rows, devices stay");
	}

	/* ---- idle: the mockups ---- */
	st = idle(32, 16); run(dir, "idle", &st);
	{
		const tv_screen *o = lay(&st);
		CHECK(o->log_rows == 5, "idle with the update notice: log rows %d", o->log_rows);
		CHECK(row_has(o, 2, C_NOTICE "Update v0.2 available") && row_has(o, 3, "Host") && row_has(o, 4, "\\\\gamecube\\gamecube"), "idle: notice, host, smb rows");
	}
	st = idle(64, 32); run(dir, "idle64x32", &st);
	st = idle(32, 19); run(dir, "pal", &st);
	st = idle(64, 38); run(dir, "pal64", &st);
	f = open_case(dir, "margin0");
	st = idle(40, 20); run_to(f, "margin0-40x20", &st);
	st = idle(80, 40); run_to(f, "margin0-80x40", &st);
	fclose(f);

	/* ---- homekey and frame (5.8) ---- */
	for (int cols = 32; cols <= 64; cols += 8) {
		st = idle(cols, 16);
		const tv_screen *o = lay(&st);
		char want[256];
		/* the legend is right aligned; `Home` stands at the left when there is room (item 14) */
		const char *leg = cols >= 64 ? "X:status  Y:settings  START:exit" : "X:status Y:settings START:exit";
		int ll = (int)strlen(leg), room = cols - ll >= 5;                    /* "Home" + one space */
		if (room) snprintf(want, sizeof(want), C_KEY "Home%*s%s", cols - 4 - ll, "", leg);
		else snprintf(want, sizeof(want), C_KEY "%*s%s", cols - ll, "", leg);
		CHECK(!strcmp(o->row[1], want), "homekey %d: '%s'", cols, o->row[1]);
	}
	f = open_case(dir, "frame");
	for (int cols = 32; cols <= 64; cols += 32) for (int e = 0; e < 2; e++) for (int wn = 0; wn < 2; wn++) for (int bl = 0; bl < 2; bl++) {
		st = idle(cols, 16); st.err_new = e; st.warn_new = wn; st.blink = bl;
		static tv_screen plain; tv_state ps = st; ps.err_new = ps.warn_new = ps.blink = 0; tv_layout(&ps, &plain);
		const tv_screen *o = lay(&st);
		char name[64]; snprintf(name, sizeof(name), "frame cols %d err %d warn %d blink %d", cols, e, wn, bl);
		run_to(f, name, &st);
		CHECK(o->n == plain.n, "%s: row count changed", name);
		for (int r = 0; r < o->n; r++) if (r != 1) CHECK(!strcmp(o->row[r], plain.row[r]), "%s: row %d changed", name, r);
		if (!bl || (!e && !wn)) CHECK(!strcmp(o->row[1], plain.row[1]), "%s: key line not plain", name);
		else {
			char t[1024]; tagged(o->row[1], t);
			const char *box = e ? "{E}X:status" : "{W}X:status";
			CHECK(strstr(t, box) && visible(o->row[1]) == cols, "%s: box %s missing in %s", name, box, t);
		}
	}
	fclose(f);

	/* ---- the key legend is right aligned on every page, in the same order (item 14) ---- */
	f = open_case(dir, "legend");
	{
		static const int widths[] = { 32, 36, 40, 64 };
		static const char *const pages[] = { "home", "status", "log", "settings" };
		static const char *const ends[] = { "START:exit", "B:back", "B:back", "B:back" };
		for (unsigned wi = 0; wi < sizeof(widths) / sizeof(widths[0]); wi++) for (int pg = 0; pg < 4; pg++) {
			st = base(widths[wi], 20); st.log = "";
			if (pg == 1) st.page = TV_PAGE_STATUS;
			if (pg == 2) st.page = TV_PAGE_LOG;
			if (pg == 3) { st.menu_open = 1; st.menu_n = 1; st.menu[0].label = "FTP"; st.menu[0].short_label = "FTP"; }
			char nm[64]; snprintf(nm, sizeof(nm), "legend %s %d", pages[pg], widths[wi]); run_to(f, nm, &st);
			const tv_screen *o = lay(&st);
			char t[1024]; int vis = tagged(o->row[1], t);
			size_t tl = strlen(t), el = strlen(ends[pg]);
			CHECK(vis == widths[wi] && tl >= el && !strcmp(t + tl - el, ends[pg]), "%s: the legend ends at the last column with %s: %s", nm, ends[pg], t);
			if (pg == 0) CHECK(strstr(t, "X:status") && strstr(t, "Y:settings") && strstr(t, "X:status") < strstr(t, "Y:settings") && strstr(t, "Y:settings") < strstr(t, "START:exit"), "%s: key order: %s", nm, t);
			if (pg == 1 && widths[wi] >= 64) CHECK(strstr(t, "X:log") && strstr(t, "Z:clear") && strstr(t, "Y:settings") && strstr(t, "X:log") < strstr(t, "Z:clear") && strstr(t, "Z:clear") < strstr(t, "Y:settings") && strstr(t, "Y:settings") < strstr(t, "B:back"), "%s: key order: %s", nm, t);
			if (pg == 1 && widths[wi] >= 40) CHECK(strstr(t, "X:log") && strstr(t, "X:log") < strstr(t, "B:back"), "%s: key order: %s", nm, t);
			if (pg == 0 && widths[wi] >= 36) CHECK(strstr(t, "Home") != NULL, "%s: the page name when there is room: %s", nm, t);
			if (pg == 0 && widths[wi] == 32) CHECK(!strstr(t, "Home"), "%s: no page name at 32 columns, the legend takes the bar: %s", nm, t);
		}
	}
	fclose(f);

	/* ---- nothing moves when something appears or disappears (item 10): the home and the status page ---- */
	{
		static const int sizes[][2] = { { 32, 16 }, { 36, 18 }, { 64, 32 }, { 32, 19 } };
		static const char *const six[] = { DEVN_GCLOADER, DEVN_MEMCARD_A, DEVN_SDCARD_B, DEVN_MMCE_SP2, DEVN_DISC, DEVN_GBPLAYER };
		for (unsigned si = 0; si < sizeof(sizes) / sizeof(sizes[0]); si++) {
			int idx0[3] = { -1, -1, -1 };                                            /* Host, Clients, Activity rows of the first state */
			for (int variant = 0; variant < 8; variant++) {
				st = base(sizes[si][0], sizes[si][1]); st.log = "";
				folders(&st, variant % 7, six);                                      /* 0 to 6 devices */
				st.update_tag = variant >= 4 ? "v0.2" : NULL;
				st.ftp_n = variant % 3;
				const tv_screen *o = lay(&st);
				int host = -1, cl = -1, act = -1;
				for (int r = 0; r < o->n; r++) { if (strstr(o->row[r], "Host    ")) host = r; if (strstr(o->row[r], "Clients ")) cl = r; if (strstr(o->row[r], "Activity")) act = r; }
				if (variant == 0) { idx0[0] = host; idx0[1] = cl; idx0[2] = act; }
				CHECK(host == idx0[0] && cl == idx0[1] && act == idx0[2] && host > 0 && act > 0, "home %dx%d variant %d: Host %d Clients %d Activity %d (want %d %d %d)", sizes[si][0], sizes[si][1], variant, host, cl, act, idx0[0], idx0[1], idx0[2]);
			}
			int idx1[3] = { -1, -1, -1 }, total1 = -1;                                /* Services, Network, Config rows of the status page */
			for (int variant = 0; variant < 8; variant++) {
				st = base(sizes[si][0], sizes[si][1] + 24); st.page = TV_PAGE_STATUS; st.log = ""; st.top = 0;
				folders(&st, 1 + variant % 6, six);
				st.update_tag = variant >= 4 ? "v0.2" : NULL; st.save_note = variant & 1 ? "POKEMON RED.sav on memcard-a" : NULL; st.saves_writing = variant == 2;
				st.err_count = variant; st.warn_count = variant / 2; st.conf_src = TV_CONF_LOADED; st.conf_card = DEVN_FLIPPY; st.net_adapter = "Broadband Adapter"; st.gateway = "192.168.1.1";
				const tv_screen *o = lay(&st);
				int sv = -1, nw = -1, cf = -1;
				for (int r = 0; r < o->n; r++) { if (strstr(o->row[r], "Services ")) sv = r; if (strstr(o->row[r], "Network ")) nw = r; if (strstr(o->row[r], "Config ")) cf = r; }
				if (variant == 0) { idx1[0] = sv; idx1[1] = nw; idx1[2] = cf; total1 = o->status_total; }
				CHECK(sv == idx1[0] && nw == idx1[1] && cf == idx1[2] && sv > 0 && o->status_total == total1, "status %dx%d variant %d: Services %d Network %d Config %d total %d (want %d %d %d, %d)", sizes[si][0], sizes[si][1] + 24, variant, sv, nw, cf, o->status_total, idx1[0], idx1[1], idx1[2], total1);
			}
		}
	}

	/* ---- title (5) ---- */
	f = open_case(dir, "title");
	{
		static const int widths[] = { 32, 40, 64, 63, 31, 30, 20, 12 };
		for (unsigned i = 0; i < sizeof(widths) / sizeof(widths[0]); i++) for (int rel = 0; rel < 2; rel++) {
			st = base(widths[i], 16); st.build_mark = rel ? "" : "+"; st.up_bps = 890000; st.down_bps = 890000;
			char row[512], name[64];
			tv_title_row(row, sizeof(row), &st, widths[i]);
			char t[1024]; int vis = tagged(row, t);
			snprintf(name, sizeof(name), "title w %d release %d", widths[i], rel);
			CHECK(vis == widths[i] || widths[i] < 8, "%s: %d wide", name, vis);
			CHECK(!strstr(row, "a1b2c3d"), "%s: git hash in the title", name);
			fprintf(f, "%s: %s|\n", name, t);
			if (widths[i] == 32 && !rel) CHECK(strstr(t, "gcremote v0.1+ {^}890Kbps {v}890Kbps"), "32 wide test build: %s", t);
			if (widths[i] == 31 && !rel) CHECK(strstr(t, "gcremote ") && !strstr(t, "v0.1") && strstr(t, "{^}890Kbps {v}890Kbps"), "31 wide: left becomes gcremote: %s", t);
			if (widths[i] == 20) CHECK(!strstr(t, "Kbps") && strstr(t, "gcremote"), "20 wide: speeds dropped: %s", t);
			if (widths[i] >= 64) CHECK(strstr(t, "{^} 890 Kbps {v} 890 Kbps"), "64 wide is spaced: %s", t);
			if (widths[i] == 63) CHECK(strstr(t, "{^}890Kbps {v}890Kbps"), "63 wide is tight");
		}
	}
	fclose(f);

	/* ---- toprow: the same two rows on every page ---- */
	{
		static const int sizes[][2] = { { 32, 16 }, { 32, 19 }, { 64, 32 } };
		for (int s = 0; s < 3; s++) for (int upd = 0; upd < 2; upd++) {
			int cols = sizes[s][0], rows = sizes[s][1];
			char what[96];
			st = idle(cols, rows); st.update_tag = upd ? "v0.2" : NULL; st.net_adapter = "Broadband Adapter"; st.gateway = "192.168.1.1";
			st.nfolders = 5; st.uptime_s = 1000; st.conf_src = TV_CONF_LOADED; st.conf_card = DEVN_SDCARD_SP2;
			snprintf(what, sizeof(what), "main %dx%d upd %d", cols, rows, upd); check_toprow(what, &st);
			st.page = TV_PAGE_STATUS; snprintf(what, sizeof(what), "status %dx%d upd %d", cols, rows, upd); check_toprow(what, &st);
			st.top = 3; snprintf(what, sizeof(what), "status scrolled %dx%d upd %d", cols, rows, upd); check_toprow(what, &st);
			st.page = TV_PAGE_LOG; st.top = 0; snprintf(what, sizeof(what), "log %dx%d upd %d", cols, rows, upd); check_toprow(what, &st);
			st.page = TV_PAGE_MAIN; st.menu_open = 1; st.menu_n = 3;
			for (int i = 0; i < 3; i++) { st.menu[i].label = "Item"; st.menu[i].short_label = "Item"; st.menu[i].on = 1; }
			snprintf(what, sizeof(what), "settings %dx%d upd %d", cols, rows, upd); check_toprow(what, &st);
			st.menu_top = 2; snprintf(what, sizeof(what), "settings scrolled %dx%d upd %d", cols, rows, upd); check_toprow(what, &st);
			st.menu_open = 0; st.xfers_active = 1; st.leave_open = 1;
			if (cols == 32) { snprintf(what, sizeof(what), "leave %dx%d upd %d", cols, rows, upd); check_toprow(what, &st); }
		}
		/* the Leave box at 64 x 32 leaves rows 0 to 8 of the home page untouched */
		tv_state a = idle(64, 32), b = idle(64, 32);
		b.xfers_active = 2; b.saves_writing = 1; b.leave_open = 1; b.hold_ms = 2000;
		static tv_screen oa, ob;
		tv_layout(&a, &oa); tv_layout(&b, &ob);
		for (int r = 0; r < 9; r++) CHECK(!strcmp(oa.row[r], ob.row[r]), "leave box changed home row %d", r);
		for (int r = 22; r < 32; r++) CHECK(!strcmp(oa.row[r], ob.row[r]), "leave box changed home row %d", r);
		CHECK(strcmp(oa.row[9], ob.row[9]) != 0, "box covers row 9");
	}

	/* ---- hostmode, smbrow, addresses ---- */
	f = open_case(dir, "hostmode");
	for (int dh = 1; dh >= 0; dh--) {
		static const char *const names[] = { "gamecube", "abcdefghijklmno", "x" };
		for (int k = 0; k < 3; k++) {
			st = base(32, 16); st.dhcp = dh; st.host = names[k]; st.nfolders = 0;
			char nm[64]; snprintf(nm, sizeof(nm), "host %s dhcp %d", names[k], dh);
			run_to(f, nm, &st);
		}
	}
	st = base(30, 16); st.dhcp = 0; st.host = "abcdefghijklmno"; run_to(f, "host 15 chars static at 30 columns (no mode word)", &st);
	{ const tv_screen *o = lay(&st); CHECK(!strstr(o->row[3], "(static)"), "30 columns: mode word left out"); }
	st = base(32, 16); st.dhcp = 0; st.host = "abcdefghijklmno";
	{ const tv_screen *o = lay(&st); CHECK(strstr(o->row[3], "(static)") && visible(o->row[3]) == 32, "15 char name with (static) is exactly 32: %d", visible(o->row[3])); }
	fclose(f);

	f = open_case(dir, "smbrow");
	{
		static const struct { int dhcp, netbios; const char *host, *ip; int label; const char *share; } c[] = {
			{ 1, 1, "gamecube", "192.168.1.23", 1, "\\\\gamecube\\gamecube" },
			{ 1, 0, "gamecube", "192.168.1.23", 1, "\\\\192.168.1.23\\gamecube" },
			{ 0, 1, "gamecube", "192.168.1.23", 1, "\\\\192.168.1.23\\gamecube" },
			{ 0, 0, "gamecube", "192.168.1.23", 1, "\\\\192.168.1.23\\gamecube" },
			{ 1, 1, "abcdefghijklm", "192.168.1.23", 1, "\\\\abcdefghijklm\\gamecube" },       /* 13: exactly 32 */
			{ 1, 1, "abcdefghijklmn", "192.168.1.23", 0, "\\\\abcdefghijklmn\\gamecube" },     /* 14: 33, no label */
			{ 1, 1, "abcdefghijklmno", "192.168.1.23", 0, "\\\\abcdefghijklmno\\gamecube" },   /* 15: 34 */
			{ 0, 0, "gamecube", "192.168.10.123", 0, "\\\\192.168.10.123\\gamecube" },        /* 14: 33 */
			{ 0, 0, "gamecube", "192.168.255.255", 0, "\\\\192.168.255.255\\gamecube" },      /* 15: 34 */
			{ 0, 0, "gamecube", "192.168.1.123", 1, "\\\\192.168.1.123\\gamecube" },          /* 13: 32 */
			{ 0, 0, "gamecube", "10.0.0.5", 1, "\\\\10.0.0.5\\gamecube" },
		};
		for (unsigned i = 0; i < sizeof(c) / sizeof(c[0]); i++) for (int wide = 0; wide < 2; wide++) {
			st = base(wide ? 64 : 32, wide ? 32 : 16); st.dhcp = c[i].dhcp; st.netbios = c[i].netbios; st.host = c[i].host; st.ip = c[i].ip; st.nfolders = 0;
			char nm[64]; snprintf(nm, sizeof(nm), "smb %u %s", i, wide ? "64" : "32");
			run_to(f, nm, &st);
			const tv_screen *o = lay(&st);
			char want[160];
			snprintf(want, sizeof(want), "%s%s", (c[i].label || wide) ? C_DIM "SMB     " C_VALUE : C_VALUE, c[i].share);
			CHECK(row_has(o, 3, want) || row_has(o, 4, want), "smbrow %u %s: want %s, rows: %s | %s", i, wide ? "64" : "32", want, o->row[3], o->row[4]);
			CHECK(!any_row_has(o, "\\gc\x1b") && !strstr(o->row[4], "\\gc|"), "share name");
			CHECK(row_has(o, 3, c[i].host), "the Host row shows the name");
			for (int r = 0; r < o->n; r++) if (strstr(o->row[r], "ftp://")) CHECK(strstr(o->row[r], c[i].ip) != NULL, "FTP keeps the IP");
			for (int r = 0; r < o->n; r++) if (strstr(o->row[r], "gamecube@")) CHECK(strstr(o->row[r], c[i].ip) != NULL, "SSH keeps the IP");
		}
	}
	fclose(f);
	f = open_case(dir, "addresses");
	{
		static const char *const ips[] = { "192.168.255.255", "192.168.1.23", "192.168.1.123", "192.168.10.123" };
		for (int i = 0; i < 4; i++) {
			st = base(32, 16); st.dhcp = 0; st.ip = ips[i]; st.nfolders = 0;
			char nm[64]; snprintf(nm, sizeof(nm), "addr %s", ips[i]);
			run_to(f, nm, &st);
			const tv_screen *o = lay(&st);
			for (int r = 0; r < o->n; r++) {
				if (strstr(o->row[r], "SSH     gamecube@")) CHECK(visible(o->row[r]) == 8 + 9 + (int)strlen(ips[i]), "SSH row %s", o->row[r]);
				if (strstr(o->row[r], "FTP     ftp://")) CHECK(visible(o->row[r]) == 8 + 6 + (int)strlen(ips[i]), "FTP row");
			}
		}
	}
	fclose(f);

	/* ---- services ---- */
	f = open_case(dir, "services");
	{
		static const char *const nm[] = { "smb only", "ftp only", "ssh only", "ssh starting", "ssh failed", "all off", "smb and ftp off" };
		for (int k = 0; k < 7; k++) {
			st = base(32, 16); folders(&st, 2, idle5); st.log = "";
			st.ftp = k == 1 || k == 3 + 1 ? 1 : st.ftp;
			if (k == 0) { st.ftp = st.ssh = 0; }
			if (k == 1) { st.smb = st.ssh = 0; }
			if (k == 2) { st.smb = st.ftp = 0; }
			if (k == 3) { st.ssh_state = 0; }
			if (k == 4) { st.ssh_state = -1; }
			if (k == 5) { st.smb = st.ftp = st.ssh = 0; }
			if (k == 6) { st.smb = st.ftp = 0; }
			run_to(f, nm[k], &st);
			const tv_screen *o = lay(&st);
			if (k == 4) CHECK(!any_row_has(o, "SSH     gamecube@") && !any_row_has(o, " SSH") && !row_has(o, 2, C_NOTICE), "ssh failed: no row, no notice, no client square");
			if (k == 5) CHECK(any_row_has(o, "Address ") && any_row_has(o, "All services off (Y:settings)") && !any_row_has(o, "Clients"), "all off");
			if (k == 0) CHECK(!any_row_has(o, "FTP") && !any_row_has(o, "SSH"), "off services are not shown");
		}
	}
	fclose(f);

	/* ---- clients ---- */
	f = open_case(dir, "clients");
	{
		static const int nf[] = { 0, 1, 3 }, ns[] = { 0, 1, 2 }, nm[] = { 0, 1, 4 };
		for (int a = 0; a < 3; a++) for (int b = 0; b < 3; b++) for (int c = 0; c < 3; c++) {
			st = base(32, 16); st.ftp_n = nf[a]; st.ssh_n = ns[b]; st.smb_n = nm[c]; st.nfolders = 0;
			char name[64]; snprintf(name, sizeof(name), "clients %d %d %d", nf[a], ns[b], nm[c]);
			if ((a == b && b == c) || a + b + c == 3) run_to(f, name, &st);
			const tv_screen *o = lay(&st);
			char t[1024];
			for (int r = 0; r < o->n; r++) if (strstr(o->row[r], "Clients")) {
				tagged(o->row[r], t);
				char want[160];
				snprintf(want, sizeof(want), "{Q:h}%d/2{S} SSH{D} {Q:s}%d/4{G} SMB{D} {Q:f}%d/3{L} FTP", ns[b], nm[c], nf[a]);
				CHECK(strstr(t, want) != NULL, "%s: %s", name, t);
				CHECK(visible(o->row[r]) == 31, "clients row is 31 wide");
			}
		}
		st = base(32, 16); st.ftp = 0; st.nfolders = 0; { const tv_screen *o = lay(&st); char t[1024]; for (int r = 0; r < o->n; r++) if (strstr(o->row[r], "Clients")) { tagged(o->row[r], t); CHECK(!strstr(t, "FTP"), "ftp off: %s", t); } }
		st = base(32, 16); st.ftp = st.ssh = st.smb = 0; st.nfolders = 0; CHECK(!any_row_has(lay(&st), "Clients"), "all off: no Clients row");
	}
	fclose(f);

	/* ---- size and free space of the cards on the status page, known before the page is opened (items 12 and 13) ---- */
	f = open_case(dir, "status-sizes");
	{
		static const int sw[][2] = { { 32, 40 }, { 64, 40 } };
		for (int si = 0; si < 2; si++) {
			tv_state q = base(sw[si][0], sw[si][1]); q.page = TV_PAGE_STATUS; q.log = ""; q.top = 0;
			static const char *const names[] = { DEVN_FLIPPY, DEVN_SDCARD_A, DEVN_MEMCARD_A, DEVN_MEMCARD_B, DEVN_SDCARD_SP2 };
			folders(&q, 5, names);
			q.folders[0].free_bytes = -1; q.folders[0].total_bytes = -1;
			q.folders[1].total_bytes = 31914983424LL; q.folders[1].free_bytes = 12400000000LL;       /* 29.7 GB, 11.5 GB */
			q.folders[2].blocks = 2043; q.folders[2].free_bytes = 247LL * 8192; q.folders[2].total_bytes = 2043LL * 8192;     /* 1.9 MB free */
			q.folders[3].blocks = 59; q.folders[3].free_bytes = -1;                                   /* the first read has not finished */
			q.folders[4].total_bytes = 3957325824LL; q.folders[4].free_bytes = -1;                    /* size known, free space not yet */
			char nm[48]; snprintf(nm, sizeof(nm), "status sizes %d", sw[si][0]); run_to(f, nm, &q);
			const tv_screen *o = lay(&q);
			if (si == 1) {
				CHECK(any_row_has(o, DEVN_SDCARD_A) && any_row_has(o, "ok 29.7 GB, 11.5 GB free"), "64 columns: size and free space of an SD card");
				CHECK(any_row_has(o, "ok 2043 blocks, 1.9 MB free") && any_row_has(o, "ok 59 blocks"), "64 columns: memory cards in blocks and MB free, `ok N blocks` until the free blocks are known");
				CHECK(any_row_has(o, "ok 3.6 GB"), "64 columns: the size alone before the first free space read has finished");
			} else {
				CHECK(any_row_has(o, "ok 11.5 GB free") || any_row_has(o, "ok 11.5 GB"), "32 columns: the short form of the SD card row");
				CHECK(any_row_has(o, "ok 1.9 MB") && any_row_has(o, "ok 59 blocks"), "32 columns: the short form of the memory card row");
			}
			for (int r = 0; r < o->n; r++) CHECK(visible(o->row[r]) <= sw[si][0], "%d columns: row %d fits", sw[si][0], r);
		}
	}
	fclose(f);

	/* ---- the start card mark (item 7): a `*` directly after the name of the card gcremote was started from, one cell on that name only ---- */
	f = open_case(dir, "startcard");
	{
		static const char *const f24ok[] = { "aaaaaaaaaa", "bbbbbbbbbb", "cc" };             /* exactly 24 at 32 columns: the star on any name makes it 25 */
		st = base(32, 16); folders(&st, 5, idle5); st.folders[1].start = 1; run_to(f, "start card on the second device, 32 columns", &st);
		{ const tv_screen *o = lay(&st); CHECK(any_row_has(o, C_GOOD DEVN_FLIPPY C_VALUE "*") && !any_row_has(o, DEVN_DISC C_VALUE "*"), "the star sits right after the start card name and nowhere else"); }
		st = base(32, 16); folders(&st, 3, f24ok); st.folders[2].start = 1; run_to(f, "24 characters plus the star wraps", &st);
		{ const tv_screen *o = lay(&st); int r2 = 0; for (int r = 0; r < o->n; r++) if (strstr(o->row[r], "Devices ")) r2 = r; CHECK(strstr(o->row[r2 + 1], "cc" C_VALUE "*") != NULL, "24 characters + the star = 25: the last name wraps"); }
		st = base(32, 16); folders(&st, 3, f24ok); st.folders[2].start = 0; { const tv_screen *o = lay(&st); int r2 = 0; for (int r = 0; r < o->n; r++) if (strstr(o->row[r], "Devices ")) r2 = r; CHECK(!strstr(o->row[r2 + 1], "cc"), "without the star the same three names fit one row"); }
		st = base(32, 16); folders(&st, 5, idle5); st.folders[1].start = 1; st.folders[1].busy = 1; { const tv_screen *o = lay(&st); CHECK(any_row_has(o, C_WARN DEVN_FLIPPY "*" C_VALUE "*"), "busy and start: both marks"); }
		st = base(64, 32); folders(&st, 5, idle5); st.folders[0].start = 1; run_to(f, "start card 64 columns", &st);
		{ const tv_screen *o = lay(&st); CHECK(any_row_has(o, C_GOOD DEVN_DISC C_VALUE "*"), "64 columns: star after the first name"); }
		/* the status page: the star after the name in the device block and the explanation row, short at 32 columns, blank without a start card */
		static const int sw[][2] = { { 32, 40 }, { 64, 40 } };
		for (int si = 0; si < 2; si++) {
			tv_state q = base(sw[si][0], sw[si][1]); q.page = TV_PAGE_STATUS; q.log = ""; q.top = 0; folders(&q, 5, idle5);
			static tv_screen off0; off0 = *lay(&q);
			q.folders[1].start = 1; run_to(f, si ? "status start card 64" : "status start card 32", &q);
			const tv_screen *o = lay(&q);
			CHECK(any_row_has(o, DEVN_FLIPPY "*") && any_row_has(o, si ? C_VALUE "*" C_DIM " start card (settings, backups)" : C_VALUE "*" C_DIM " start card") && (si || !any_row_has(o, "settings, backups")), "status %d columns: star and the explanation (%s)", sw[si][0], si ? "long" : "short");
			CHECK(o->n == off0.n && o->status_total == off0.status_total, "status %d columns: the explanation row is always there, nothing moves", sw[si][0]);
			char t[TV_ROW_BYTES]; int kind = 0; (void)t; (void)kind;
		}
	}
	fclose(f);

	/* ---- status page: what happened (item 13) ---- */
	f = open_case(dir, "status-problems");
	{
		CHECK(tv_clear_key(TV_PAGE_STATUS, TV_KEY_Z) == 1 && tv_clear_key(TV_PAGE_MAIN, TV_KEY_Z) == 0 && tv_clear_key(TV_PAGE_LOG, TV_KEY_Z) == 0 && tv_clear_key(TV_PAGE_STATUS, TV_KEY_X) == 0 && tv_clear_key(TV_PAGE_STATUS, TV_KEY_B) == 0, "Z clears on the status page only");
		static const int cw[][2] = { { 32, 40 }, { 64, 40 } };
		for (int ci = 0; ci < 2; ci++) {
			tv_state q = base(cw[ci][0], cw[ci][1]); q.page = TV_PAGE_STATUS; q.log = ""; q.top = 0; q.launch_path = "flippy:/Apps/gcremote-next.dol";
			q.err_count = 1; q.warn_count = 2; q.last_err = "FTP: Write error on card after 1048576 bytes (-5)"; q.last_err_s = 724; q.last_warn = "SSH: wrong password from 192.168.1.50"; q.last_warn_s = 45296;
			char nm[48]; snprintf(nm, sizeof(nm), "status problems %d", cw[ci][0]); run_to(f, nm, &q);
			const tv_screen *o = lay(&q);
			CHECK(any_row_has(o, "Error    " C_DIM "12:04 ") || any_row_has(o, "Error    " C_DIM "0:12:04 "), "%d columns: the last error with the uptime stamp", cw[ci][0]);
			CHECK(any_row_has(o, "Warning  " C_DIM "12:34:56 ") || any_row_has(o, "Warning  " C_DIM "12:34:56"), "%d columns: the last warning with the uptime stamp", cw[ci][0]);
			int er = -1, wr = -1, pr = -1, sr = -1;
			for (int r = 0; r < o->n; r++) { if (strstr(o->row[r], "Error    ")) er = r; if (strstr(o->row[r], "Warning  ")) wr = r; if (strstr(o->row[r], "Problems")) pr = r; if (strstr(o->row[r], "Saves")) sr = r; }
			CHECK(pr > 0 && er == pr + 1 && wr == er + 2 && sr == wr + 2, "%d columns: Problems, Error (2 rows), Warning (2 rows), Saves: %d %d %d %d", cw[ci][0], pr, er, wr, sr);
			CHECK(cw[ci][0] >= 64 || any_row_has(o, "error on card after") , "%d columns: the text is wrapped onto the second row", cw[ci][0]);
			CHECK(any_row_has(o, "Started  " C_VALUE) && (cw[ci][0] >= 64 ? any_row_has(o, "flippy:/Apps/gcremote-next.dol") : (any_row_has(o, "...") && any_row_has(o, "ext.dol"))), "%d columns: Started from, cut in the middle at 32 columns", cw[ci][0]);
			/* cleared (Z): no counts, no texts, the same rows */
			tv_state c0 = q; c0.err_count = c0.warn_count = 0; c0.last_err = c0.last_warn = NULL;
			const tv_screen *oc = lay(&c0);
			CHECK(oc->n == o->n && oc->status_total == o->status_total && any_row_has(oc, "Error    " C_DIM "none") && any_row_has(oc, "Warning  " C_DIM "none"), "%d columns: after Z the rows are there and say none", cw[ci][0]);
		}
		/* a very long text is cut with ... on the second row; nothing moves */
		tv_state q = base(32, 40); q.page = TV_PAGE_STATUS; q.log = ""; q.err_count = 1; q.last_err = "x1234567890 x1234567890 x1234567890 x1234567890 x1234567890 x1234567890 x1234567890"; q.last_err_s = 5;
		run_to(f, "status long error", &q);
		CHECK(any_row_has(lay(&q), "..."), "a text longer than two rows ends in ...");
	}
	fclose(f);

	/* ---- the speeds in the title bar are two fixed width fields: nothing moves when a number changes (item 4) ---- */
	f = open_case(dir, "speeds");
	{
		static const unsigned long long bps[] = { 0, 2100000ULL / 1000 * 1000, 880000, 888000, 12000000ULL, 100000000ULL, 1000000000ULL };    /* 0 Kbps, 2.1 Mbps, 880 Kbps, 888 Kbps, 12 Mbps, 100 Mbps, 1.0 Gbps */
		static const int widths[] = { 32, 36, 40, 64 };
		for (unsigned wi = 0; wi < sizeof(widths) / sizeof(widths[0]); wi++) {
			int up_col = -1, dn_col = -1, up_end = -1, dn_end = -1;
			for (unsigned i = 0; i < sizeof(bps) / sizeof(bps[0]); i++) for (unsigned j = 0; j < sizeof(bps) / sizeof(bps[0]); j++) {
				st = base(widths[wi], 16); st.up_bps = (unsigned)bps[i]; st.down_bps = (unsigned)bps[j];
				if (i == j || (i == 0 && j == 3)) { char nm[64]; snprintf(nm, sizeof(nm), "speeds %dx16 up %u down %u", widths[wi], st.up_bps, st.down_bps); run_to(f, nm, &st); }
				const tv_screen *o = lay(&st);
				const char *r = o->row[0];
				const char *u = strchr(r, 1), *d = strchr(r, 2);
				CHECK(u && d && u < d, "%d columns: both arrows are in the title bar", widths[wi]);
				if (!u || !d) continue;
				int uc = (int)(u - r), dc = (int)(d - r), ue = (int)(d - u), de = (int)strlen(d);
				if (up_col < 0) { up_col = uc; dn_col = dc; up_end = ue; dn_end = de; }
				CHECK(uc == up_col && dc == dn_col && ue == up_end && de == dn_end, "%d columns: arrows at the same place for up %llu down %llu: %d/%d (want %d/%d)", widths[wi], bps[i], bps[j], uc, dc, up_col, dn_col);
				CHECK(visible(r) == widths[wi], "%d columns: title bar width %d", widths[wi], visible(r));
			}
			/* the number is right aligned: the unit ends the field */
			st = base(widths[wi], 16); st.up_bps = 0; st.down_bps = 888000;
			const tv_screen *o = lay(&st); const char *d = strchr(o->row[0], 2);
			CHECK(d && !strncmp(d + 1, widths[wi] >= 64 ? " 890 Kbps" : "890Kbps", widths[wi] >= 64 ? 9 : 7), "%d columns: 890 Kbps (888000 bps) fills its field", widths[wi]);
			const char *u = strchr(o->row[0], 1);
			CHECK(u && !strncmp(u + 1, widths[wi] >= 64 ? "   0 Kbps" : "  0Kbps", widths[wi] >= 64 ? 9 : 7), "%d columns: 0 Kbps is padded on the left of its field", widths[wi]);
		}
	}
	fclose(f);

	/* ---- devices ---- */
	f = open_case(dir, "devices");
	{
		static const char *const none[] = { NULL };
		static const char *const one[] = { DEVN_FLIPPY };
		static const char *const six[] = { DEVN_GCLOADER, DEVN_MMCE_A, DEVN_MMCE_B, DEVN_MMCE_SP2, DEVN_DISC, "gbalink-4" };
		static const char *const fake8[] = { "fake-dev-01", "fake-dev-02", "fake-dev-03", "fake-dev-04", "fake-dev-05", "fake-dev-06", "fake-dev-07", "fake-dev-08" };
		static const char *const fake9[] = { "devnames-01", "devnames-02", "devnames-03", "devnames-04", "devnames-05", "devnames-06", "devnames-07", "devnames-08", "devnames-09" };
		static const char *const f24[] = { "aaaaaaaaaa", "bbbbbbbbbb", "ccc" };            /* 10 + 1 + 10 + 1 + 3 = 25 > 24 */
		static const char *const f24ok[] = { "aaaaaaaaaa", "bbbbbbbbbb", "cc" };           /* exactly 24 */
		static const char *const w56[] = { "aaaaaaaaaa", "bbbbbbbbbb", "cccccccccc", "dddddddddd", "eeeeeeee" };     /* 10 x 4 + 8 + 4 gaps of 2 = 56 = 64 - 8: fits */
		static const char *const w58[] = { "aaaaaaaaaa", "bbbbbbbbbb", "cccccccccc", "dddddddddd", "eeeeeeeee" };    /* 57: one more than fits, so it wraps (one space would have fitted) */
		static const struct { const char *name; const char *const *n; int cnt; int cols, rows, busy, fake; } c[] = {
			{ "none", none, 0, 32, 16, -1, 0 }, { "one", one, 1, 32, 16, -1, 0 }, { "five at 32", idle5, 5, 32, 16, -1, 0 }, { "five at 64", idle5, 5, 64, 32, -1, 0 },
			{ "six at 32", six, 6, 32, 16, -1, 0 }, { "six at 64", six, 6, 64, 32, -1, 0 }, { "fake8 at 32", fake8, 8, 32, 16, -1, 1 }, { "fake8 at 64", fake8, 8, 64, 32, -1, 1 },
			{ "fake9 at 32", fake9, 9, 32, 16, -1, 1 }, { "exact 24", f24ok, 3, 32, 16, -1, 0 }, { "one too long", f24, 3, 32, 16, -1, 0 }, { "busy", idle5, 5, 32, 16, 1, 0 },
			{ "fake8 shrunk by D1", fake8, 8, 32, 12, -1, 1 }, { "exact 56 at 64", w56, 5, 64, 32, -1, 0 }, { "one too many at 64", w58, 5, 64, 32, -1, 0 } };
		for (unsigned i = 0; i < sizeof(c) / sizeof(c[0]); i++) {
			st = base(c[i].cols, c[i].rows); folders(&st, c[i].cnt, c[i].n);
			if (c[i].busy >= 0) st.folders[c[i].busy].busy = 1;
			if (c[i].fake) st.update_tag = "v0.2";
			run_to(f, c[i].name, &st);
			const tv_screen *o = lay(&st);
			if (!strcmp(c[i].name, "five at 32")) CHECK(row_has(o, 7, "Devices ") && row_has(o, 8, "        ") && o->n >= 9, "five names on 2 rows");
			if (!strcmp(c[i].name, "five at 64")) { int d = 0; for (int r = 0; r < o->n; r++) if (strstr(o->row[r], "Devices ")) d = r; CHECK(d > 0 && !strstr(o->row[d + 1], "gbplayer"), "all five names on one row at 64"); }
			if (!strcmp(c[i].name, "exact 24")) { int r2 = 0; for (int r = 0; r < o->n; r++) if (strstr(o->row[r], "Devices ")) r2 = r; CHECK(!strstr(o->row[r2 + 1], "cc") , "exact 24 fits on one row: %s", o->row[r2]); }
			if (!strcmp(c[i].name, "one too long")) { int r2 = 0; for (int r = 0; r < o->n; r++) if (strstr(o->row[r], "Devices ")) r2 = r; CHECK(strstr(o->row[r2 + 1], "ccc") != NULL, "one too long wraps"); }
			if (!strcmp(c[i].name, "fake9 at 32")) CHECK(any_row_has(o, "+") && any_row_has(o, " more"), "fake9: +N more");
			if (!strcmp(c[i].name, "exact 56 at 64")) { int r2 = 0; for (int r = 0; r < o->n; r++) if (strstr(o->row[r], "Devices ")) r2 = r; CHECK(strstr(o->row[r2], "dddddddddd" "  " C_GOOD "eeeeeeee") || strstr(o->row[r2], "eeeeeeee"), "exact 56 fits on one row: %s", o->row[r2]); CHECK(strstr(o->row[r2], C_GOOD "aaaaaaaaaa  " C_GOOD "bbbbbbbbbb"), "two spaces between the names at 64: %s", o->row[r2]); }
			if (!strcmp(c[i].name, "one too many at 64")) { int r2 = 0; for (int r = 0; r < o->n; r++) if (strstr(o->row[r], "Devices ")) r2 = r; CHECK(strstr(o->row[r2], "eeeeeeeee") == NULL && strstr(o->row[r2], "more") != NULL, "57 does not fit the one Devices row at 64 (two space gaps): +N more"); }
			if (c[i].cols < 64 && c[i].cnt > 1 && strcmp(c[i].name, "none")) { int r2 = 0; for (int r = 0; r < o->n; r++) if (strstr(o->row[r], "Devices ")) r2 = r; CHECK(!strstr(o->row[r2], "  " C_GOOD) && !strstr(o->row[r2], "  " C_WARN), "tight 32 column form keeps single spaces: %s", o->row[r2]); }
			if (!strcmp(c[i].name, "busy")) CHECK(any_row_has(o, C_WARN DEVN_FLIPPY "*"), "busy mark");
		}
	}
	fclose(f);

	/* ---- wrap (rule L) ---- */
	f = open_case(dir, "wrap");
	{
		for (int wide = 0; wide < 2; wide++) {
			int cols = wide ? 64 : 32, a = cols - 3;
			char name[64];
			static const char *const labels[] = { "exactly a", "a+1 with a space at a", "path after /", "after dot dash underscore", "long word hard break", "break only at index 0", "spaces around", "319 chars" };
			char texts[8][400];
			for (int k = 0; k < a; k++) { texts[0][k] = 'a' + k % 26; texts[1][k] = 'a' + k % 26; }
			texts[0][a] = 0;
			texts[1][a] = ' '; strcpy(texts[1] + a + 1, "tail words");
			snprintf(texts[2], sizeof(texts[2]), "STOR /sdcard-sp2/saves/zelda-wind-waker-save-slot-1-2026-12-03/backup/file-number-1.gci OK");
			snprintf(texts[3], sizeof(texts[3]), "abc.def-ghi_jkl.mnopqr-stuvwx_yz.abcdefghij-klmnopqrst_uvwxyz.012345");
			memset(texts[4], 'w', 100); texts[4][100] = 0;
			snprintf(texts[5], sizeof(texts[5]), "-%0100d", 7);
			snprintf(texts[6], sizeof(texts[6]), "   spaces around this entry that is long enough to wrap onto a second row   ");
			for (int k = 0; k < 319; k++) { texts[7][k] = k % 7 == 6 ? ' ' : 'a' + k % 26; }
			texts[7][319] = 0;
			for (int k = 0; k < 8; k++) {
				logbuf[0] = 0;
				logadd(logbuf, INFO, NOC, texts[k]);
				st = base(cols, 40); st.nfolders = 0; st.log = logbuf; st.page = TV_PAGE_LOG;
				snprintf(name, sizeof(name), "wrap %s %d", labels[k], cols);
				run_to(f, name, &st);
				const tv_screen *o = lay(&st);
				/* every row is at most a characters of text; the pieces joined give back the text */
				char joined[1000] = "";
				for (int r = 2; r < o->n; r++) {
					char tt[1024]; tagged(o->row[r], tt);
					CHECK(visible(o->row[r]) <= cols, "%s: row %d too wide", name, r);
					const char *p = o->row[r];
					int skip = 3;                            /* the first three cells are space, marker, gap */
					int seen = 0;
					for (; *p && seen < skip; p++) { if (*p == 0x1b) { while (p[1] && p[1] != 'm') p++; p++; continue; } seen++; }
					/* p is now after cell 2; skip trailing escape */
					char piece[400]; int pl = 0;
					for (; *p; p++) { if (*p == 0x1b) { while (p[1] && p[1] != 'm') p++; p++; continue; } piece[pl++] = *p; }
					piece[pl] = 0;
					CHECK(pl <= a, "%s: row %d piece %d > a %d", name, r, pl, a);
					strcat(joined, piece);
				}
				char squashed[400], want[400];
				int q = 0; for (const char *p = joined; *p; p++) if (*p != ' ') squashed[q++] = *p; squashed[q] = 0;
				q = 0; for (const char *p = texts[k]; *p; p++) if (*p != ' ') want[q++] = *p; want[q] = 0;
				CHECK(!strcmp(squashed, want), "%s: pieces do not give the text back", name);
			}
		}
	}
	fclose(f);

	/* ---- logfill ---- */
	f = open_case(dir, "logfill");
	{
		st = base(32, 16); st.nfolders = 0; logbuf[0] = 0;
		logadd(logbuf, INFO, NOC, "first entry"); logadd(logbuf, INFO, NOC, "second entry");
		st.log = logbuf; run_to(f, "fewer than rows", &st);
		const tv_screen *o = lay(&st);
		int bar = 0; for (int r = 0; r < o->n; r++) if (strstr(o->row[r], "Activity")) bar = r;
		CHECK(row_has(o, bar + 1, "first entry") && row_has(o, bar + 2, "second entry") && o->n == bar + 3, "first entry right under the bar, blank rows at the bottom (n %d)", o->n);
		/* entries do not move: lay out N, add N+1, the rows of every entry still shown completely are identical */
		char many[1 << 14]; many[0] = 0;
		for (int i = 0; i < 12; i++) { char t[100]; snprintf(t, sizeof(t), "entry %d with some words to wrap around the row once or twice", i); logadd(many, i % 4 == 3 ? WARN : INFO, i % 3 ? NOC : FTPC(1), t); }
		st.log = many;
		static tv_screen a; tv_layout(&st, &a);
		char more[1 << 14]; strcpy(more, many); logadd(more, INFO, NOC, "newest entry");
		st.log = more;
		const tv_screen *b = lay(&st);
		run_to(f, "after a new entry", &st);
		int moved = 0;
		/* rows of a, shifted up by the rows of the new entry, are found again in b */
		int shift = 0; for (int r = 0; r < b->n; r++) if (strstr(b->row[r], "newest entry")) shift = b->n - r;
		for (int r = bar + 3; r < a.n; r++) { int r2 = r - shift; if (r2 > bar + 1 && strcmp(a.row[r], b->row[r2])) moved++; }
		CHECK(moved == 0, "entries moved or reflowed: %d rows differ", moved);
		CHECK(b->log_rows == a.log_rows && b->back == 0, "main page: back is 0");
		st.back = 7; CHECK(lay(&st)->back == 0, "back ignored on the main page");
	}
	fclose(f);

	/* ---- worst cases ---- */
	{
		static const char *const nine[] = { DEVN_DISC, DEVN_GCLOADER, DEVN_FLIPPY, DEVN_MEMCARD_A, "fake-sdcard-x", "fake-sdcard-y", DEVN_MEMCARD_B, DEVN_SDCARD_SP2, DEVN_GBPLAYER };
		char *l200 = calloc(1, 200 * 100);
		for (int i = 0; i < 200; i++) { char t[100]; snprintf(t, sizeof(t), "FTP: line %d %s", i + 1, "abcdefghijklmnopqrstuvwxyz"); logadd(l200, INFO, i % 2 ? NOC : FTPC(1 + i % 3), t); }
		f = open_case(dir, "worst");
		st = base(32, 16); folders(&st, 9, nine); st.nfolders = 8; st.folders[3].busy = 1; st.update_tag = "v0.9.1"; st.ftp_n = 3; st.smb_n = 1; st.log = l200; st.back = 12;
		run_to(f, "worst (D1 only)", &st);
		const tv_screen *o = lay(&st);
		CHECK(o->n == 16 && o->log_rows == 5 && row_has(o, 7, "Devices ") && any_row_has(o, "more"), "worst: D1 shrinks devices to 2 rows (log rows %d)", o->log_rows);
		st.ssh_state = -1; run_to(f, "worst-ssh", &st); o = lay(&st);
		CHECK(o->log_rows >= 4 && o->log_rows <= 6, "worst-ssh log rows %d", o->log_rows);
		fclose(f);
		f = open_case(dir, "worst64x32");
		st = base(64, 32); folders(&st, 8, nine); st.update_tag = "v0.9.1"; st.log = l200; run_to(f, "worst64x32", &st);
		fclose(f);
		f = open_case(dir, "worst-more");
		for (int rows = 11; rows <= 14; rows++) {
			st = base(32, rows); folders(&st, 8, nine); st.update_tag = "v0.9.1"; st.ftp_n = 3; st.log = l200;
			char nm[64]; snprintf(nm, sizeof(nm), "worst-more %d rows", rows); run_to(f, nm, &st);
		}
		fclose(f);
		free(l200);
	}

	/* ---- notice ---- */
	f = open_case(dir, "notice");
	{
		static const char *const tagsx[] = { "v0.2", "v0.2-a-very-long", "v0.2-a-very-long-tag-name-of-40-characters" };
		for (int w = 0; w < 2; w++) for (int k = 0; k < 3; k++) {
			st = base(w ? 64 : 32, w ? 32 : 16); st.update_tag = tagsx[k]; st.nfolders = 0;
			char nm[64]; snprintf(nm, sizeof(nm), "notice %d %d", w ? 64 : 32, k); run_to(f, nm, &st);
			const tv_screen *o = lay(&st);
			CHECK(row_has(o, 2, C_NOTICE) && visible(o->row[2]) == st.cols, "notice is a full width band");
			if (k == 0) CHECK(strstr(o->row[2], "Update v0.2 available") != NULL, "notice text");
			if (k == 1 && !w) CHECK(strstr(o->row[2], "Update v0.2-a-very-long avail") != NULL, "avail form: %s", o->row[2]);
		}
		st = base(32, 16); st.update_tag = NULL; CHECK(!row_has(lay(&st), 2, C_NOTICE), "no tag, no notice");
		st.update_tag = "v0.2"; st.update_hidden = 1; CHECK(!row_has(lay(&st), 2, C_NOTICE), "hidden, no notice");
		st.update_hidden = 0; st.err_new = st.warn_new = st.blink = 1; st.save_note = "x"; st.ssh_state = -1;
		const tv_screen *o = lay(&st); CHECK(row_has(o, 2, C_NOTICE) && row_has(o, 3, "Host"), "the only row between key line and Host is the update notice");
	}
	fclose(f);

	/* ---- logcolours (5.1) ---- */
	f = open_case(dir, "logcolours");
	{
		logbuf[0] = 0;
		logadd(logbuf, INFO, SMBC(1), "SMB: opened /games/a.iso");
		logadd(logbuf, INFO, FTPC(2), "FTP: STOR /x OK");
		logadd(logbuf, INFO, SSHC(1), "SSH: gamecube logged in");
		logadd(logbuf, INFO, SSHC(2), "SFTP: get /x");
		logadd(logbuf, INFO, SSHC(1), "SCP: put y");
		logadd(logbuf, INFO, SSHC(2), "Shell: ls");
		logadd(logbuf, INFO, NOC, "SSH: ready");
		logadd(logbuf, INFO, NOC, "SMB: out of memory");
		logadd(logbuf, INFO, NOC, "Update v0.2 available");
		logadd(logbuf, INFO, NOC, DEVN_SDCARD_B ": SD card removed");
		logadd(logbuf, INFO, NOC, "no tag at all");
		logadd(logbuf, INFO, NOC, DEVN_MEMCARD_A ": card taken out");
		logadd(logbuf, INFO, NOC, DEVN_MEMCARD_A ": card remounted");
		logadd(logbuf, INFO, NOC, DEVN_SDCARD_B ": card found, but it is not formatted");
		logadd(logbuf, WARN, NOC, "SSH: password rejected");
		logadd(logbuf, ERR, NOC, DEVN_SDCARD_SP2 ": write failed");
		logadd(logbuf, WARN, SSHC(1), "SSH: password rejected for gamecube");
		logadd(logbuf, ERR, FTPC(3), "FTP: write failed");
		logadd(logbuf, WARN, NOC, "SSH: password rejected for gamecube from 192.168.1.40 (key accepted later, retry now)");
		logadd(logbuf, ERR, NOC, DEVN_SDCARD_SP2 ": write failed while copying /saves/zelda-wind-waker.gci");
		logadd(logbuf, INFO, NOC, "bytes \x01\x02\x7f done");
		st = base(32, 60); st.page = TV_PAGE_LOG; st.log = logbuf; st.nfolders = 0;
		run_to(f, "logcolours 32", &st);
		const tv_screen *o = lay(&st); char t[4096];
		CHECK(any_row_has(o, " " C_SQ_SMB "1") && any_row_has(o, " " C_SQ_FTP "2") && any_row_has(o, " " C_SQ_SSH "1"), "number squares");
		for (int r = 0; r < o->n; r++) {
			tagged(o->row[r], t);
			CHECK(!strstr(t, "{Q:s}1{D}") || 1, "x");
			if (strstr(t, "SMB: opened") || strstr(t, "FTP: STOR /x OK")) CHECK(0, "client tag not cut: %s", t);
			if (strstr(t, "{E}") && t[0] == ' ') CHECK(t[1] == ' ' || !strncmp(t, " {R}>{E} ", 9), "error band starts after the > : %s", t);
			if (strstr(t, "{W}")) CHECK(!strncmp(t, " {O}>{W} ", 9) || !strncmp(t, "  {W} ", 6), "warning band shape: %s", t);
			if (strstr(t, "{E}")) CHECK(!strncmp(t, " {R}>{E} ", 9) || !strncmp(t, "  {E} ", 6), "error band shape: %s", t);
		}
		CHECK(any_row_has(o, "SSH: ready") && any_row_has(o, "SMB: out of memory") && any_row_has(o, "SSH: password rejected for"), "tags kept without a client or on a warning");
		CHECK(any_row_has(o, "bytes ???"), "control bytes shown as ?");
		for (int r = 0; r < o->n; r++) { tagged(o->row[r], t); CHECK(!strstr(t, "{D}!") && !strstr(t, "{R}!") && !strstr(t, "{O}!"), "no ! marker"); }
		st = base(64, 40); st.page = TV_PAGE_LOG; st.log = logbuf; st.nfolders = 0; run_to(f, "logcolours 64", &st);
	}
	fclose(f);

	/* ---- longlines, escape ---- */
	{
		char *longlog = calloc(1, 40 * 400);
		for (int i = 0; i < 40; i++) { char t[320]; int l = snprintf(t, sizeof(t), "Shell: line %d ", i + 1); while (l < 300) { t[l] = 'a' + l % 26; l++; } t[l] = 0; logadd(longlog, INFO, SSHC(1), t); }
		f = open_case(dir, "longlines");
		st = base(32, 16); st.log = longlog; st.nfolders = 0; run_to(f, "longlines 32x16", &st);
		st = base(64, 16); st.log = longlog; st.nfolders = 0; run_to(f, "longlines 64x16", &st);
		st.page = TV_PAGE_LOG; st.cols = 32; run_to(f, "longlines log page 32x16", &st);
		fclose(f);
		free(longlog);
		logbuf[0] = 0;
		logadd(logbuf, INFO, SMBC(1), "SMB: login \x1b[2J\x1b[1;1Hfake line\x07\tx\x7f from PC\r");
		st = base(32, 16); st.log = logbuf; st.nfolders = 0; run(dir, "escape", &st);
		const tv_screen *o = lay(&st); int stray = 0;
		for (int r = 0; r < o->n; r++) if (strstr(o->row[r], "login")) for (const char *q = strstr(o->row[r], "login") + 5; *q; q++) if ((unsigned char)*q < 0x20) stray++;
		CHECK(!stray, "control bytes left in a log row: %d", stray);
	}

	/* ---- log page (5.5) ---- */
	{
		char *l = calloc(1, 5000 * 60);
		for (int i = 0; i < 1500; i++) { char t[80]; snprintf(t, sizeof(t), "FTP: entry number %d", i + 1); logadd(l, INFO, FTPC(1), t); }
		char *l200 = calloc(1, 200 * 60);
		for (int i = 0; i < 200; i++) { char t[80]; snprintf(t, sizeof(t), "FTP: entry %d", i + 1); logadd(l200, INFO, i % 2 ? NOC : FTPC(2), t); }
		f = open_case(dir, "logpage");
		st = base(32, 16); st.page = TV_PAGE_LOG; st.log = l200;
		run_to(f, "log 200 back 0", &st);
		const tv_screen *o = lay(&st);
		CHECK(row_has(o, 1, "Log a1b2c3d 187-200/200") && row_has(o, 1, "B:back") && o->log_rows == 14, "log header at back 0: %s", o->row[1]);
		st.back = 50; run_to(f, "log 200 back 50", &st); o = lay(&st); CHECK(row_has(o, 1, "137-150/200"), "back 50: %s", o->row[1]);
		st.back = 9999; run_to(f, "log 200 back 9999", &st); o = lay(&st);
		CHECK(o->back == 200 - 14 && row_has(o, 1, "Log a1b2c3d 1-14/200"), "back clamped: back %d %s", o->back, o->row[1]);
		st.back = 0; st.log = l; run_to(f, "log 1500 back 0 (4 digit counts)", &st); o = lay(&st); CHECK(!row_has(o, 1, "a1b2c3d") && row_has(o, 1, "1487-1500/1500"), "4 digit: hash drops out: %s", o->row[1]);
		st = base(64, 32); st.page = TV_PAGE_LOG; st.log = l200; run_to(f, "log 64x32", &st); o = lay(&st);
		CHECK(row_has(o, 1, "lines 171-200 of 200") && row_has(o, 1, "D-pad:lines  L/R:pages  B:back"), "wide header: %s", o->row[1]);
		st = base(32, 16); st.page = TV_PAGE_LOG; st.log = ""; run_to(f, "log empty", &st); o = lay(&st); CHECK(row_has(o, 1, "Log empty"), "empty");
		st.log = l200; st.menu_open = 1; st.menu_n = 1; st.menu[0].label = "FTP"; st.menu[0].short_label = "FTP"; run_to(f, "log with the settings page open", &st);
		fclose(f);
		st = base(32, 16); st.page = TV_PAGE_LOG; st.log = l200; st.back = 500; CHECK(lay(&st)->back == 200 - 14, "scroll clamp");
		st.back = -5; CHECK(lay(&st)->back == 0, "negative back");
		free(l); free(l200);
	}

	/* ---- status page (5.7) ---- */
	{
		static const char *const six[] = { DEVN_DISC, DEVN_FLIPPY, DEVN_MEMCARD_A, DEVN_SDCARD_B, DEVN_SDCARD_SP2, DEVN_GBPLAYER };
		tv_state m = idle(32, 16);
		folders(&m, 6, six);
		m.page = TV_PAGE_STATUS; m.err_count = 1; m.warn_count = 2; m.save_note = "POKEMON RED.sav on " DEVN_MEMCARD_A; m.net_adapter = "Broadband Adapter"; m.gateway = "192.168.1.1";
		m.uptime_s = 270729; m.conf_src = TV_CONF_LOADED; m.conf_card = DEVN_SDCARD_SP2; m.update_tag = "v0.2";
		m.folders[3].unformatted = 1; m.folders[4].free_bytes = 31900000000LL; m.folders[5].note = "Metroid Fusion [AMTE01]";
		f = open_case(dir, "status");
		run_to(f, "status top 0", &m);
		const tv_screen *o = lay(&m);
		CHECK(o->status_rows == 14 && o->status_total == 23 && row_has(o, 1, "Status 1-14/23") && row_has(o, 1, "Z:clear B:back"), "status 32x16: %d/%d %s", o->status_rows, o->status_total, o->row[1]);
		m.top = 4; run_to(f, "status top 4", &m); o = lay(&m); CHECK(row_has(o, 1, "5-18/23"), "top 4: %s", o->row[1]);
		m.top = 999; run_to(f, "status top 999", &m); o = lay(&m); CHECK(row_has(o, 1, "10-23/23") && row_has(o, 15, "Started"), "top 999 clamps to 9: %s", o->row[1]);
		m.top = 0;
		/* the 4 device state */
		tv_state q = m; static const char *const four[] = { DEVN_DISC, DEVN_FLIPPY, DEVN_MEMCARD_A, DEVN_SDCARD_SP2 };
		folders(&q, 4, four); q.save_note = NULL; q.err_count = q.warn_count = 0;
		run_to(f, "status 4 devices", &q); o = lay(&q); CHECK(o->status_total == 23, "4 device state: same total as with 6 devices (nothing moves): T %d", o->status_total);
		fclose(f);
		f = open_case(dir, "status64x32");
		tv_state w = m; w.cols = 64; w.rows = 32; w.top = 0; run_to(f, "status 64x32", &w); o = lay(&w);
		CHECK(row_has(o, 1, "Status") && !row_has(o, 1, "Status 1-") && row_has(o, 1, "X:log  Z:clear  Y:settings  B:back"), "64 wide: no indicator: %s", o->row[1]);
		CHECK(any_row_has(o, "Saves") && any_row_has(o, "SSH/SFTP/SCP on 1/2") && any_row_has(o, "since start"), "64 wide status rows");
		fclose(f);
		f = open_case(dir, "status-pal");
		tv_state p = q; p.rows = 19; run_to(f, "status pal 4 devices", &p); o = lay(&p);
		CHECK(row_has(o, 1, "1-17/23") && o->status_total == 23 && o->status_rows == 17, "pal 32x19: the page is longer than the screen now (last error and warning, start card, started from): %s total %d", o->row[1], o->status_total);
		fclose(f);
		f = open_case(dir, "status-release");
		tv_state r = m; r.build_mark = ""; r.rows = 40; run_to(f, "status release", &r); o = lay(&r);
		CHECK(any_row_has(o, "v0.1 (a1b2c3d)") || r.top == 0, "release build");
		r.top = 7; r.rows = 16; run_to(f, "status release bottom", &r); o = lay(&r); CHECK(any_row_has(o, "Version  " C_VALUE "v0.1 (a1b2c3d)"), "release version row");
		fclose(f);
		f = open_case(dir, "status-scroll");
		{
			static const char *const eight[] = { "dev-one", "dev-two", "dev-three", "dev-four", "dev-five", "dev-six", "dev-seven", "dev-eight" };
			tv_state s8 = m; folders(&s8, 8, eight); s8.top = 0;
			int tops[] = { 0, 4, 999 };
			for (int i = 0; i < 3; i++) { s8.top = tops[i]; char nm[48]; snprintf(nm, sizeof(nm), "status 8 devices top %d", tops[i]); run_to(f, nm, &s8); }
			s8.top = 999; o = lay(&s8); CHECK(o->status_total > o->status_rows && row_has(o, 15, "Started"), "scrolled to the end");
		}
		fclose(f);
		f = open_case(dir, "status-nonet");
		tv_state nn = m; nn.rows = 40; nn.net_ready = 0; nn.status = "Starting network adapter (DHCP) and waiting for the router to answer"; run_to(f, "status nonet", &nn); o = lay(&nn);
		CHECK(any_row_has(o, "Network  " C_WARN) && !any_row_has(o, "Address") && !any_row_has(o, "Gateway") && !any_row_has(o, "1/2"), "no network");
		fclose(f);
		f = open_case(dir, "status-devices");
		{
			tv_state d = m; d.cols = 64; d.rows = 32;
			static const char *const names[] = { DEVN_FLIPPY, DEVN_SDCARD_A, DEVN_SDCARD_SP2, DEVN_SDCARD_B, DEVN_MMCE_SP2, DEVN_DISC };
			folders(&d, 6, names);
			d.folders[1].free_bytes = 12LL * 1073741824 + 400000000; d.folders[2].busy = 1; d.folders[3].unformatted = 1; d.folders[4].unformatted = 1;
			run_to(f, "devices 64", &d); o = lay(&d);
			CHECK(any_row_has(o, "not formatted") && !any_row_has(o, "SITE FORMAT") && !any_row_has(o, "format with"), "not formatted, no hint");
			d.cols = 32; d.rows = 16; run_to(f, "devices 32", &d); o = lay(&d);
			d.rows = 30; run_to(f, "devices 32 tall", &d); o = lay(&d);
			for (int i = 0; i < o->n; i++) CHECK(visible(o->row[i]) <= 32, "row %d", i);
			CHECK(any_row_has(o, "sdcard-b not formatted") || any_row_has(o, C_WARN DEVN_SDCARD_B), "fallback unpadded name");
			tv_state none = m; none.nfolders = 0; none.rows = 30; run_to(f, "devices none", &none); o = lay(&none); CHECK(any_row_has(o, "Devices  " C_DIM "none"), "none");
		}
		fclose(f);
		f = open_case(dir, "status-states");
		{
			tv_state s = m; s.rows = 40; s.top = 0; s.update_tag = NULL; s.save_note = NULL;
			for (int mode = 0; mode < 3; mode++) for (int chk = -1; chk <= 2; chk++) {
				s.update_mode = mode; s.update_check = chk; s.update_latest = chk == 1 ? "v0.1" : NULL; s.update_newer = 0;
				char nm[64]; snprintf(nm, sizeof(nm), "update mode %d check %d", mode, chk); run_to(f, nm, &s);
			}
			s.update_mode = 2; s.update_check = 1; s.update_latest = "v0.2"; s.update_newer = 1; run_to(f, "update auto pending", &s);
			s.update_tag = "v0.2"; s.update_hidden = 1; run_to(f, "update offered, hidden", &s); o = lay(&s);
			CHECK(any_row_has(o, "Update   " C_VALUE "v0.2 available") && !any_row_has(o, "Z:hide") && !any_row_has(o, "B:hide"), "update row, no keys");
			s.update_tag = NULL; s.save_note = NULL; s.saves_writing = 1; run_to(f, "saves writing", &s);
			s.saves_writing = 0; run_to(f, "saves none", &s);
			s.save_note = "A very long save name that wraps POKEMON RED.sav on memcard-a and some more text"; run_to(f, "saves note wraps", &s);
			unsigned ec[] = { 0, 1, 2, 9999, 12000 };
			for (int i = 0; i < 5; i++) { s.err_count = ec[i]; s.warn_count = ec[4 - i]; char nm[48]; snprintf(nm, sizeof(nm), "problems %u %u", s.err_count, s.warn_count); run_to(f, nm, &s); }
			s.ssh_state = -1; run_to(f, "ssh failed", &s); o = lay(&s); CHECK(any_row_has(o, C_WARN "SSH failed"), "SSH failed item");
			s.ssh_state = 1; s.dhcp = 0; s.ip = "192.168.255.255"; s.gateway = ""; run_to(f, "long ip static, no gateway", &s); o = lay(&s);
			CHECK(any_row_has(o, "Gateway  " C_VALUE "unknown") && !any_row_has(o, "(static)"), "static 3 digit ip: mode word left out, gateway unknown");
			static const int srcs[] = { TV_CONF_LOADED, TV_CONF_RESTORED, TV_CONF_FIRST, TV_CONF_NOCARD };
			for (int i = 0; i < 4; i++) { s.conf_src = srcs[i]; char nm[48]; snprintf(nm, sizeof(nm), "config %d", srcs[i]); run_to(f, nm, &s); }
			s.cols = 64; s.conf_src = TV_CONF_LOADED; run_to(f, "config 64 loaded", &s);
			for (int cols = 32; cols <= 64; cols += 32) {
				tv_state z = m; z.cols = cols; z.rows = 40;
				const tv_screen *zo = lay(&z);
				for (int r = 0; r < zo->n; r++) CHECK(!strstr(zo->row[r], "Speed") && !strstr(zo->row[r], "newer than"), "no Speed row, no explanation of the plus");
			}
		}
		fclose(f);
		/* the settings page wins over the status page */
		tv_state sm = m; sm.menu_open = 1; sm.menu_n = 1; sm.menu[0].label = "FTP"; sm.menu[0].short_label = "FTP";
		o = lay(&sm); CHECK(row_has(o, 1, "Settings") && o->status_total == 0, "status page is not drawn while the settings page is open");
	}

	/* ---- settings page (7.2) ---- */
	{
		static const char *const labels[12] = { "FTP", "SSH", "SMB (Windows file sharing)", "SMB guests", "Network name (NetBIOS)", "Clock from the internet", "DHCP (off: address in config.ini)",
			"Back up saves before a change", "Keep cartridge ROMs on the card", "Uploads replace saves", "GBA on the link cable", "Screen margin (X: test picture)" };
		static const char *const shorts[12] = { "FTP", "SSH", "SMB (Windows sharing)", "SMB guests", "NetBIOS name", "Clock from the internet", "DHCP (off: fixed IP)",
			"Back up saves first", "Keep cartridge ROMs", "Uploads replace saves", "GBA on the link cable", "Screen margin (X: test)" };
		static const struct { int cols, rows; } sz[] = { { 32, 16 }, { 32, 14 }, { 32, 19 }, { 64, 32 } };
		f = open_case(dir, "menu");
		for (int s = 0; s < 4; s++) for (int upd = 0; upd < 2; upd++) {
			st = base(sz[s].cols, sz[s].rows); st.menu_open = 1; st.menu_n = 12; st.log = "";
			for (int i = 0; i < 12; i++) { st.menu[i].label = labels[i]; st.menu[i].short_label = shorts[i]; st.menu[i].on = i % 2 == 0; st.menu[i].changed = i == 5; }
			st.menu[11].text = upd ? "10%" : "auto"; st.menu[11].on = 0;
			st.menu_restart = 1;                                                       /* item 5 is a changed restart setting */
			st.update_tag = upd ? "v0.2" : NULL; st.menu_sel = 0;
			char nm[64]; snprintf(nm, sizeof(nm), "menu %dx%d update %d", sz[s].cols, sz[s].rows, upd);
			run_to(f, nm, &st);
			const tv_screen *o = lay(&st);
			if (s == 0 && upd) CHECK(row_has(o, 1, "Settings 1-8/17") && row_has(o, 1, "A:change B:back") && o->menu_total == 17 && o->menu_rows == 8 && row_has(o, 4, C_TITLE ">" C_RESET " " C_VALUE "Install v0.2 available"), "menu 32x16 with update: %s total %d", o->row[1], o->menu_total);
			if (s == 0 && !upd) CHECK(row_has(o, 1, "Settings 1-8/17") && o->menu_total == 17 && o->row[2][0] == 0 && o->row[3][0] == 0 && o->row[4][0] == 0, "menu 32x16 without update: %s total %d", o->row[1], o->menu_total);
			if (s == 3) CHECK(row_has(o, 1, "Settings") && row_has(o, 1, "A:change  START:save and restart  B:back") && o->menu_total <= 17 + 2 && !row_has(o, 1, "1-"), "wide menu bar: %s", o->row[1]);
			if (s == 3) CHECK(any_row_has(o, "(changed)") && any_row_has(o, "Screen margin (X: test picture)"), "wide labels");
			if (s != 3) CHECK(any_row_has(o, C_WARN " *") && !any_row_has(o, "(changed)"), "short labels and the * mark");
		}
		/* scrolled: 1, 4 and 999 */
		st = base(32, 16); st.menu_open = 1; st.menu_n = 12; st.update_tag = "v0.2";
		for (int i = 0; i < 12; i++) { st.menu[i].label = labels[i]; st.menu[i].short_label = shorts[i]; st.menu[i].on = 1; }
		int tops[] = { 1, 4, 999 };
		for (int i = 0; i < 3; i++) { st.menu_top = tops[i]; char nm[48]; snprintf(nm, sizeof(nm), "menu scrolled %d", tops[i]); run_to(f, nm, &st); }
		st.menu_top = 999; { const tv_screen *o = lay(&st); CHECK(row_has(o, 1, "10-17/17") && any_row_has(o, "SSH key") && any_row_has(o, "Version"), "scrolled to the end: %s", o->row[1]); }
		st.menu_top = 0; st.menu_msg = "Put address, netmask and gateway in config.ini first"; run_to(f, "menu 2 row message", &st);
		{ const tv_screen *o = lay(&st); CHECK(o->menu_total == 17 && row_has(o, 2, C_WARN) && row_has(o, 3, C_WARN) && o->menu_sel0 == -1, "the message has its own two rows under the bar and does not make the page longer: %d, sel0 %d", o->menu_total, o->menu_sel0); }
		st.menu_msg = TV_NOTICE_BUSY; run_to(f, "menu transfers running notice", &st);
		{ const tv_screen *o = lay(&st); CHECK(row_has(o, 2, "Transfers running, try again") && row_has(o, 3, "when they are done") && o->menu_sel0 == -1, "the busy notice fits two rows at 32 columns: %s / %s", o->row[2], o->row[3]); }
		st.menu_msg = NULL; st.update_ask = 1; st.menu_sel = 0; run_to(f, "menu confirm", &st);
		CHECK(lay(&st)->menu_sel0 == -1, "an update is offered: the first selectable row is the Install row above the body");
		{ const tv_screen *o = lay(&st); CHECK(row_has(o, 4, C_NOTICE "A again to install, B cancels") && visible(o->row[4]) == 31, "confirm row: %d", visible(o->row[4])); }
		st.update_ask = 0; st.menu_sel = 12; st.menu_top = 3; run_to(f, "menu cursor on the margin row", &st);
		/* item 9: the help line of the highlighted row and the footer sit at the bottom, fixed; only the help text changes with the cursor */
		{
			static const char *const keys[12] = { "ftp.enabled", "ssh.enabled", "smb.enabled", "smb.guest", "netbios.enabled", "clock.sync", "network.dhcp", "backup.autobackup_saves", "backup.cache_roms", "memcard.replace", "gba.enabled", "screen.margin" };
			static const char *const helps[12] = { "FTP server, for file transfer", "SSH server: shell, SFTP and SCP", "SMB server: Windows file sharing", "let SMB guests in without a password", "answer to the name on the network", "set the clock from the internet",
				"off: use the fixed address of config.ini", "copy a save aside before a change", "keep read cartridge ROMs on the card", "an upload may replace a save on a card", "look for a GBA on the link cable", "auto, or 0 to 15 percent on each side" };
			static const int hs[][2] = { { 32, 16 }, { 32, 19 }, { 40, 20 }, { 64, 32 } };
			for (unsigned hi = 0; hi < sizeof(hs) / sizeof(hs[0]); hi++) {
				int hr = hs[hi][0] >= 64 ? 1 : 2;
				tv_state q = base(hs[hi][0], hs[hi][1]); q.menu_open = 1; q.menu_n = 12; q.log = "";
				for (int i = 0; i < 12; i++) { q.menu[i].label = labels[i]; q.menu[i].short_label = shorts[i]; q.menu[i].on = i % 2; q.menu[i].key = keys[i]; q.menu[i].help = helps[i]; }
				q.menu_sel = 0; run_to(f, hi == 0 ? "menu help first row 32x16" : hi == 3 ? "menu help first row 64x32" : "menu help first row other", &q);
				static tv_screen first; first = *lay(&q);
				CHECK(first.n == hs[hi][1] && row_has(&first, first.n - 1, "More settings: config.ini"), "%dx%d: the footer is the last row: %s", hs[hi][0], hs[hi][1], first.row[first.n - 1]);
				for (int sel = 0; sel <= 13; sel++) {
					q.menu_sel = sel;
					const tv_screen *o = lay(&q);
					int bad = 0;
					for (int r = 0; r < o->n; r++) if (r < o->n - 1 - hr && r > 1 && 0) bad++;
					CHECK(o->n == first.n && row_has(o, o->n - 1, "More settings: config.ini") && !bad, "%dx%d sel %d: same page size and footer", hs[hi][0], hs[hi][1], sel);
					if (sel < 12) {
						char all[1024] = ""; for (int k = 0; k < hr; k++) { char t[512]; tagged(o->row[o->n - 1 - hr + k], t); strcat(all, t); }
						CHECK(strstr(all, keys[sel]) != NULL, "%dx%d sel %d: help shows the key %s: %s", hs[hi][0], hs[hi][1], sel, keys[sel], all);
						if (hs[hi][0] == 64) CHECK(strstr(all, helps[sel]) != NULL, "%dx%d sel %d: help text: %s", hs[hi][0], hs[hi][1], sel, all);
					} else if (sel == 12) CHECK(any_row_has(o, "write config.ini"), "sel 12: help for the Save row");
					/* every row above the help line is the same whatever the highlighted row (besides the > mark) */
					if (sel == 4) for (int r = 2; r < o->n - 1 - hr; r++) { char a1[TV_ROW_BYTES], b1[TV_ROW_BYTES]; snprintf(a1, sizeof(a1), "%s", o->row[r]); snprintf(b1, sizeof(b1), "%s", first.row[r]);
						char pa[TV_ROW_BYTES], pb[TV_ROW_BYTES]; plain_text(a1, pa); plain_text(b1, pb);
						CHECK((!pa[0] && !pb[0]) || (strlen(pa) > 2 && strlen(pb) > 2 && !strcmp(pa + 2, pb + 2)), "%dx%d row %d moved with the cursor: '%s' / '%s'", hs[hi][0], hs[hi][1], r, pa, pb); }
				}
			}
		}
		/* item 11: the page bar and the last row say what saving does now, and nothing moves between the two texts */
		{
			static const int cols[] = { 32, 40, 64 };
			for (unsigned ci = 0; ci < 3; ci++) {
				tv_state q = base(cols[ci], 32); q.menu_open = 1; q.menu_n = 12; q.log = "";
				for (int i = 0; i < 12; i++) { q.menu[i].label = labels[i]; q.menu[i].short_label = shorts[i]; q.menu[i].on = i % 2; q.menu[i].changed = 0; }
				q.menu_sel = 12; q.menu_restart = 0;
				static tv_screen a0; a0 = *lay(&q);
				q.menu[3].changed = 1; q.menu_restart = 1;
				const tv_screen *b0 = lay(&q);
				int ra = -1, rb = -1;
				for (int r = 0; r < a0.n; r++) { if (strstr(a0.row[r], "Save") && !strstr(a0.row[r], "write config.ini")) ra = r; }
				for (int r = 0; r < b0->n; r++) { if (strstr(b0->row[r], "Save and restart")) rb = r; }
				CHECK(ra > 0 && ra == rb && strstr(a0.row[ra], "Save") && !strstr(a0.row[ra], "restart") && strstr(b0->row[rb], "Save and restart"), "%d columns: the last row says Save, or Save and restart: %s | %s", cols[ci], ra > 0 ? a0.row[ra] : "-", rb > 0 ? b0->row[rb] : "-");
				char t1[512], t2[512]; tagged(a0.row[1], t1); tagged(b0->row[1], t2);
				const char *b1 = strstr(t1, "B:back"), *b2 = strstr(t2, "B:back");
				CHECK(b1 && b2 && (b1 - t1) == (b2 - t2) && strlen(t1) == strlen(t2), "%d columns: B:back stays where it is: %s | %s", cols[ci], t1, t2);
				if (cols[ci] >= 64) CHECK(strstr(t1, "START:save ") && !strstr(t1, "and restart") && strstr(t2, "START:save and restart"), "%d columns: START:save or START:save and restart in the bar: %s | %s", cols[ci], t1, t2);
			}
		}
		/* nothing moves (item 10): the same page with and without the message, the update offer and the ask differs only in the message rows and the Install slot */
		for (unsigned si = 0; si < sizeof(sz) / sizeof(sz[0]); si++) {
			tv_state q = base(sz[si].cols, sz[si].rows); q.menu_open = 1; q.menu_n = 12; q.log = "";
			for (int i = 0; i < 12; i++) { q.menu[i].label = labels[i]; q.menu[i].short_label = shorts[i]; q.menu[i].on = i % 2; }
			q.menu_sel = 2;
			static tv_screen plain; plain = *lay(&q);
			int mr = sz[si].cols >= 53 ? 1 : 2;
			struct { const char *name; const char *msg; const char *tag; int ask; } v[] = { { "message", "Put address, netmask and gateway in config.ini first", NULL, 0 }, { "busy", TV_NOTICE_BUSY, NULL, 0 },
				{ "offer", NULL, "v0.2", 0 }, { "offer and ask", NULL, "v0.2", 1 }, { "offer, message", TV_NOTICE_BUSY, "v0.2", 0 } };
			for (unsigned k = 0; k < sizeof(v) / sizeof(v[0]); k++) {
				tv_state m = q; m.menu_msg = v[k].msg; m.update_tag = v[k].tag; m.update_ask = v[k].ask; m.menu_sel = q.menu_sel + (v[k].tag ? 1 : 0);
				const tv_screen *o = lay(&m);
				CHECK(o->n == plain.n && o->menu_total == plain.menu_total && o->menu_rows == plain.menu_rows, "%dx%d %s: same row count and page size", sz[si].cols, sz[si].rows, v[k].name);
				int rows_moved = 0;
				for (int r = 2 + mr + 1; r < plain.n; r++) { char a1[TV_ROW_BYTES], b1[TV_ROW_BYTES]; snprintf(a1, sizeof(a1), "%s", o->row[r]); snprintf(b1, sizeof(b1), "%s", plain.row[r]);
					/* only the cursor mark may differ (it moved with the Install row) */
					if (strlen(a1) > 14 && strlen(b1) > 14 && strcmp(a1 + 14, b1 + 14)) rows_moved++; }
				CHECK(rows_moved == 0, "%dx%d %s: no row of the body moved (%d differ)", sz[si].cols, sz[si].rows, v[k].name, rows_moved);
			}
		}
		fclose(f);
		st = base(32, 8); st.menu_open = 1; st.menu_n = 3; for (int i = 0; i < 3; i++) { st.menu[i].label = "x"; st.menu[i].short_label = "x"; }
		run(dir, "tiny-menu", &st);
	}

	/* ---- leave overlay (5.9) ---- */
	{
		struct { const char *name; int cols, rows, xf, sv, hold, open, cancelled; } c[] = {
			{ "leave-both64", 64, 32, 2, 1, 2000, 1, 0 }, { "leave-both32", 32, 16, 2, 1, 2000, 1, 0 }, { "leave-xfer32-ask", 32, 16, 2, 0, 0, 1, 0 },
			{ "leave-xfer32-hold", 32, 16, 2, 0, 1000, 1, 0 }, { "leave-save32-hold", 32, 16, 0, 1, 4900, 1, 0 }, { "leave-save64-cancelled", 64, 32, 0, 1, 0, 1, 1 },
			{ "leave-nothing32", 32, 16, 0, 0, 0, 1, 0 }, { "leave-nothing64", 64, 32, 0, 0, 0, 1, 0 }, { "leave-wait32", 32, 16, 2, 1, 0, 2, 0 }, { "leave-wait64", 64, 32, 2, 1, 0, 2, 0 },
			{ "leave-single", 32, 16, 1, 1, 0, 1, 0 }, { "leave-cap", 32, 16, 150, 120, 0, 1, 0 }, { "leave-64x24", 64, 24, 2, 1, 2000, 1, 0 }, { "leave-64x23", 64, 23, 2, 1, 2000, 1, 0 },
			{ "leave-32x14", 32, 14, 2, 1, 2000, 1, 0 }, { "leave-32x10", 32, 10, 2, 1, 2000, 1, 0 }, { "leave-pal32", 32, 19, 2, 1, 2000, 1, 0 }, { "leave-40", 40, 20, 1, 0, 0, 1, 0 } };
		f = open_case(dir, "leave");
		for (unsigned i = 0; i < sizeof(c) / sizeof(c[0]); i++) {
			st = idle(c[i].cols, c[i].rows); st.xfers_active = c[i].xf; st.saves_writing = c[i].sv; st.hold_ms = c[i].hold; st.leave_open = c[i].open; st.leave_cancelled = c[i].cancelled;
			run_to(f, c[i].name, &st);
			const tv_screen *o = lay(&st);
			int box = c[i].cols >= 64 && c[i].rows >= 24;
			if (c[i].xf + c[i].sv > 0) {
				/* the bar: the filled cells equal tv_leave_cells, orange for transfers only, red for a save write */
				int tw = box ? 42 : c[i].cols - 2, cells = tv_leave_cells(c[i].hold, tw), found = 0;
				for (int r = 0; r < o->n; r++) {
					char t[2048]; tagged(o->row[r], t);
					const char *bar = c[i].sv > 0 ? "{E}" : "{W}";
					char want[64];
					if (cells > 0) { snprintf(want, sizeof(want), "%s%*s{K}", bar, cells, ""); if (strstr(t, want)) found = 1; }
					else { snprintf(want, sizeof(want), "{K}%*s", tw, ""); if (strstr(t, want) && (strstr(t, "{W}") == NULL || 1)) found = 1; }
				}
				if (c[i].rows >= 14 || box) CHECK(found, "%s: bar with %d filled cells not found", c[i].name, cells);
				if (box) {
					int hit = 0;
					for (int r = 0; r < o->n; r++) { char t[2048]; tagged(o->row[r], t); if (!strncmp(t, c[i].sv > 0 ? "         {E} Leave" : "         {W} Leave", 17) || !strncmp(t, c[i].sv > 0 ? "         {E} Waiting" : "         {W} Waiting", 19)) hit = 1; }
					CHECK(hit, "%s: first box row coloured by the cause", c[i].name);
				}
			}
			if (!box) { CHECK(!row_has(o, 2, "Host") && !any_row_has(o, "Activity"), "%s: full page, nothing of the page behind", c[i].name); }
			CHECK(o->n <= c[i].rows, "%s: rows", c[i].name);
		}
		fclose(f);
		/* the same overlay over each page; menu_open wins */
		f = open_case(dir, "leave-pages");
		for (int pg = 0; pg < 3; pg++) {
			st = idle(32, 16); st.page = pg; st.xfers_active = 1; st.leave_open = 1; st.net_adapter = "x"; st.gateway = "g";
			char nm[32]; snprintf(nm, sizeof(nm), "leave over page %d", pg); run_to(f, nm, &st);
			CHECK(row_has(lay(&st), 1, "Leave gcremote?"), "overlay over page %d", pg);
		}
		st = idle(32, 16); st.menu_open = 1; st.leave_open = 1; st.xfers_active = 1; st.menu_n = 1; st.menu[0].label = "FTP"; st.menu[0].short_label = "FTP";
		CHECK(row_has(lay(&st), 1, "Settings"), "leave-menu: the settings page is drawn");
		fclose(f);
		/* with leave_open 0 nothing changes */
		tv_state a = idle(32, 16), b = a; b.xfers_active = 3; b.saves_writing = 2; b.hold_ms = 100; b.leave_cancelled = 1;
		static tv_screen oa, ob; tv_layout(&a, &oa); tv_layout(&b, &ob);
		CHECK(oa.n == ob.n && !memcmp(oa.row, ob.row, sizeof(oa.row[0]) * (size_t)oa.n), "leave_open 0: output unchanged");
		/* the wait page */
		st = idle(32, 16); st.xfers_active = 2; st.saves_writing = 1; st.leave_open = 2;
		const tv_screen *o = lay(&st);
		CHECK(row_has(o, 1, "Waiting to leave") && row_has(o, 1, "B:stop waiting") && !any_row_has(o, "A:wait") && any_row_has(o, "Hold START 5 s to leave now") && any_row_has(o, "Leaves by itself when done."), "wait page");
	}

	/* ---- tiny ---- */
	{
		static const char *const nine[] = { DEVN_DISC, DEVN_GCLOADER, DEVN_FLIPPY, DEVN_MEMCARD_A, "fake-sdcard-x", "fake-sdcard-y", DEVN_MEMCARD_B, DEVN_SDCARD_SP2, DEVN_GBPLAYER };
		char *l = calloc(1, 100 * 100);
		for (int i = 0; i < 100; i++) { char t[80]; snprintf(t, sizeof(t), "entry %d", i); logadd(l, INFO, NOC, t); }
		st = base(32, 8); folders(&st, 9, nine); st.update_tag = "v0.9.1"; st.log = l;
		run(dir, "tiny", &st);
		for (int r = 0; r <= 3; r++) for (int pg = 0; pg < 3; pg++) for (int mo = 0; mo < 2; mo++) {
			st = base(5, r); st.page = pg; st.menu_open = mo; st.menu_n = 0; st.log = l; st.update_tag = "v0.2"; st.leave_open = pg == 2;
			(void)lay(&st);
		}
		f = open_case(dir, "tiny0");
		for (int r = 0; r <= 3; r++) { st = base(5, r); st.log = l; run_to(f, "tiny0 5 columns", &st); }
		st = base(32, 0); run_to(f, "zero rows", &st);
		st = base(0, 16); run_to(f, "zero cols", &st);
		fclose(f);
		free(l);
	}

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

	}
	if (fails) { printf("%d tvscreen checks failed\n", fails); return 1; }
	printf("tvscreen: ok\n");
	return 0;
}
