/*
 * ssh_impl.h - SSH and SFTP server (wolfSSH), included into main.c after shell_impl.h.
 * The ed25519 host key and optional password are kept in /<card>/.gcremote/.
 */
#include <wolfssh/ssh.h>
#include <wolfssh/internal.h>
#include <wolfssl/wolfcrypt/ed25519.h>
#include <wolfssl/wolfcrypt/random.h>
#include <wolfssl/wolfcrypt/sha256.h>
#include <wolfssl/wolfcrypt/asn_public.h>

#define SSH_PORT       22
#define MAX_SSH        2

void gcremote_entropy_add(u32 v);

static session sshs[MAX_SSH];
static WOLFSSH_CTX *ssh_ctx;
static char conf_card[16];               /* card that holds /.gcremote/ */

/* ---------- small file helpers (main thread at start, or a shell session) ---------- */

static flippyfileinfo conf_fi ATTRIBUTE_ALIGN(32);
static u8 conf_buf[4096] ATTRIBUTE_ALIGN(32);

/* Older builds kept everything in /<card>/gcremote; it becomes /<card>/.gcremote (same SSH key).
 * If the rename fails, the old folder stays in use. */
static void conf_migrate(void)
{
	char olddir[64], newdir[64], r1[PATH_MAX_LEN], r2[PATH_MAX_LEN];
	snprintf(olddir, sizeof(olddir), "/%s/gcremote", conf_card);
	snprintf(newdir, sizeof(newdir), "/%s/.gcremote", conf_card);
	ST_LOCK();
	if (x_isdir(olddir) && !x_exists(newdir)) {
		int dev = split_path(olddir, r1);
		split_path(newdir, r2);
		int r;
		if (devices[dev].kind == DEV_FLIPPY) r = flippy_rename(r1, r2);
		else {
			char f1[PATH_MAX_LEN + 8], f2[PATH_MAX_LEN + 8];
			fat_path(dev, r1, f1, sizeof(f1));
			fat_path(dev, r2, f2, sizeof(f2));
			r = rename(f1, f2) == 0 ? 0 : 100 + errno;
		}
		if (r || !x_isdir(newdir)) { conf_dir = "gcremote"; say("Settings: could not rename %s (%d), using it as it is\n", olddir, r); }
		else say("Settings: moved %s to %s\n", olddir, newdir);
	}
	if (x_isdir(newdir)) hide_dir(newdir);
	ST_UNLOCK();
}

/* A card without settings takes a copy of another card's, so the SSH key stays the same */
static void conf_adopt(void)
{
	char mine[64], src[64], from[PATH_MAX_LEN], to[PATH_MAX_LEN];
	snprintf(mine, sizeof(mine), "/%s/%s", conf_card, conf_dir);
	ST_LOCK();
	for (int i = 0; i < NDEV && !x_isdir(mine); i++) {
		if (!devices[i].mounted || devices[i].kind == DEV_MEMCARD || !strcmp(devices[i].name, conf_card)) continue;
		for (int k = 0; k < 2; k++) {
			snprintf(src, sizeof(src), "/%s/%s", devices[i].name, k ? "gcremote" : ".gcremote");
			dirlist dl = { 0 };
			if (!x_isdir(src) || x_listdir(src, &dl) || x_mkdir(mine)) { free(dl.e); continue; }
			hide_dir(mine);
			for (int j = 0; j < dl.n; j++) {
				vfile vf;
				if (dl.e[j].isdir || dl.e[j].size > sizeof(conf_buf)) continue;
				snprintf(from, sizeof(from), "%s/%s", src, dl.e[j].name);
				snprintf(to, sizeof(to), "%s/%s", mine, dl.e[j].name);
				u32 n = (u32)dl.e[j].size;
				if (x_open(from, &vf, &conf_fi, 0, 0)) continue;
				int r = n ? x_read(&vf, conf_buf, n, 0) : 0;
				x_close(&vf);
				if (r || x_open(to, &vf, &conf_fi, 1, 0)) continue;
				if ((n && x_write(&vf, conf_buf, n, 0)) | x_close(&vf)) x_delete(to);
			}
			free(dl.e);
			say("Settings: copied from %s to %s\n", src, mine);
			break;
		}
	}
	ST_UNLOCK();
}

static int conf_path(const char *name, char *out, int len)
{
	return snprintf(out, len, "/%s/%s/%s", conf_card, conf_dir, name) < len ? 0 : -1;
}

static int conf_read(const char *name, u8 *out, int max)
{
	char path[PATH_MAX_LEN];
	vfile vf;
	if (!conf_card[0] || conf_path(name, path, sizeof(path))) return -1;
	if (v_open(path, &vf, &conf_fi, 0, 0)) return -1;
	int n = vf.size < (u64)max ? (int)vf.size : max;
	int r = n > 0 ? v_read(&vf, conf_buf, n, 0) : 0;
	v_close(&vf);
	if (r) return -1;
	memcpy(out, conf_buf, n);
	return n;
}

static int conf_write(const char *name, const u8 *data, int n)
{
	char path[PATH_MAX_LEN], dir[PATH_MAX_LEN];
	vfile vf;
	if (!conf_card[0] || conf_path(name, path, sizeof(path)) || n > (int)sizeof(conf_buf)) return -1;
	snprintf(dir, sizeof(dir), "/%s/%s", conf_card, conf_dir);
	if (!v_isdir(dir) && v_mkdir(dir)) return -1;
	if (v_open(path, &vf, &conf_fi, 1, 0)) return -1;
	memcpy(conf_buf, data, n);
	int r = n ? v_write(&vf, conf_buf, n, 0) : 0;
	if (v_close(&vf)) r = -1;
	return r ? -1 : 0;
}

/* ---------- keys and password ---------- */

static void b64(const u8 *in, int n, char *out)
{
	static const char tab[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	int o = 0;
	for (int i = 0; i < n; i += 3) {
		u32 v = in[i] << 16 | (i + 1 < n ? in[i + 1] << 8 : 0) | (i + 2 < n ? in[i + 2] : 0);
		out[o++] = tab[v >> 18 & 63];
		out[o++] = tab[v >> 12 & 63];
		if (i + 1 < n) out[o++] = tab[v >> 6 & 63];
		if (i + 2 < n) out[o++] = tab[v & 63];
	}
	out[o] = 0;                                   /* OpenSSH prints SHA256 fingerprints without padding */
}

/* SHA256 fingerprint of the public key, the way "ssh-keygen -l" and the ssh client show it */
static void make_fingerprint(const u8 pub[32])
{
	u8 blob[4 + 11 + 4 + 32], hash[32];
	int n = 0;
	blob[n++] = 0; blob[n++] = 0; blob[n++] = 0; blob[n++] = 11;
	memcpy(blob + n, "ssh-ed25519", 11); n += 11;
	blob[n++] = 0; blob[n++] = 0; blob[n++] = 0; blob[n++] = 32;
	memcpy(blob + n, pub, 32); n += 32;
	wc_Sha256Hash(blob, n, hash);
	char enc[48];
	b64(hash, 32, enc);
	snprintf(ssh_fingerprint, sizeof(ssh_fingerprint), "SHA256:%s", enc);
}

/* "" removes the password: SSH is open again */
static int set_password(const char *pw)
{
	if (!*pw) {
		char path[PATH_MAX_LEN];
		if (conf_card[0] && !conf_path("ssh_password", path, sizeof(path)) && v_exists(path) && v_delete(path)) return -1;
		ssh_password[0] = 0;
		return 0;
	}
	if (strlen(pw) < 4 || strlen(pw) >= sizeof(ssh_password)) return -1;
	if (conf_write("ssh_password", (const u8 *)pw, strlen(pw))) return -1;
	snprintf(ssh_password, sizeof(ssh_password), "%s", pw);
	return 0;
}

static int ssh_load_keys(void)
{
	int home = home_dev();
	if (home < 0) { conf_card[0] = 0; say("SSH: no card to keep its key on\n"); return -1; }
	snprintf(conf_card, sizeof(conf_card), "%s", devices[home].name);
	conf_migrate();
	conf_adopt();

	WC_RNG rng;
	if (wc_InitRng(&rng)) { say("SSH: random generator failed\n"); return -1; }

	u8 pw[64];
	int n = conf_read("ssh_password", pw, sizeof(pw) - 1);
	while (n > 0 && (pw[n - 1] == '\n' || pw[n - 1] == '\r' || pw[n - 1] == ' ')) n--;
	if (n >= 4) { pw[n] = 0; snprintf(ssh_password, sizeof(ssh_password), "%s", (char *)pw); }
	else ssh_password[0] = 0;                     /* no password: open, until passwd sets one */

	ed25519_key key;
	u8 der[256];
	wc_ed25519_init(&key);
	int dlen = conf_read("ssh_host_ed25519_key.der", der, sizeof(der));
	word32 idx = 0;
	if (dlen <= 0 || wc_Ed25519PrivateKeyDecode(der, &idx, &key, dlen)) {
		u64 t0 = gettime();
		wc_ed25519_free(&key);
		wc_ed25519_init(&key);
		if (wc_ed25519_make_key(&rng, ED25519_KEY_SIZE, &key)) { wc_FreeRng(&rng); say("SSH: making a key failed\n"); return -1; }
		dlen = wc_Ed25519KeyToDer(&key, der, sizeof(der));
		if (dlen <= 0) { wc_FreeRng(&rng); say("SSH: key export failed\n"); return -1; }
		if (conf_write("ssh_host_ed25519_key.der", der, dlen)) say("SSH: could not save the host key (it changes at every start)\n");
		else say("SSH: new host key made in %u ms\n", diff_msec(t0, gettime()));
	}
	u8 pub[32];
	word32 publen = sizeof(pub);
	if (wc_ed25519_export_public(&key, pub, &publen) == 0) make_fingerprint(pub);
	wc_ed25519_free(&key);
	wc_FreeRng(&rng);

	if (wolfSSH_CTX_UsePrivateKey_buffer(ssh_ctx, der, dlen, WOLFSSH_FORMAT_ASN1) != WS_SUCCESS) {
		say("SSH: host key not accepted\n");
		return -1;
	}
	return 0;
}

/* ---------- wolfSSH callbacks ---------- */

static int ssh_io_recv(WOLFSSH *ssh, void *buf, word32 sz, void *ctx)
{
	term *t = ctx;
	u64 start = gettime();
	for (;;) {
		if (quitting && t->io_wait < 0) return WS_CBIO_ERR_CONN_CLOSE;   /* bounded waits end by themselves */
		int left = t->io_wait < 0 ? 1000 : t->io_wait - (int)diff_msec(start, gettime());
		if (left <= 0) return WS_CBIO_ERR_WANT_READ;
		if (left > 1000) left = 1000;
		fd_set rf;
		FD_ZERO(&rf);
		FD_SET(t->sock, &rf);
		struct timeval tv = { left / 1000, (left % 1000) * 1000 };
		if (net_select(t->sock + 1, &rf, NULL, NULL, &tv) <= 0) continue;
		int r = net_recv(t->sock, buf, sz, 0);
		gcremote_entropy_add((u32)gettime());
		if (r > 0) return r;
		return r == 0 ? WS_CBIO_ERR_CONN_CLOSE : WS_CBIO_ERR_GENERAL;
	}
}

static int ssh_io_send(WOLFSSH *ssh, void *buf, word32 sz, void *ctx)
{
	term *t = ctx;
	return send_all(t->sock, buf, sz) < 0 ? WS_CBIO_ERR_CONN_CLOSE : (int)sz;
}

static int ssh_userauth(byte type, WS_UserAuthData *d, void *ctx)
{
	if (!ssh_password[0])                         /* no password set: everyone may log in */
		return type == WOLFSSH_USERAUTH_NONE || type == WOLFSSH_USERAUTH_PASSWORD ? WOLFSSH_USERAUTH_SUCCESS : WOLFSSH_USERAUTH_FAILURE;
	if (type != WOLFSSH_USERAUTH_PASSWORD || !d) return WOLFSSH_USERAUTH_FAILURE;
	const u8 *pw = d->sf.password.password;
	word32 n = d->sf.password.passwordSz, want = strlen(ssh_password);
	u8 diff = n != want;
	for (word32 i = 0; i < want; i++) diff |= (i < n ? pw[i] : 0) ^ (u8)ssh_password[i];   /* same time for every guess */
	if (diff) {
		session *s = ctx;
		say("[%d] SSH wrong password from %s\n", s ? s->id : 0, s ? s->peer : "?");
		return WOLFSSH_USERAUTH_INVALID_PASSWORD;
	}
	return WOLFSSH_USERAUTH_SUCCESS;
}

static int ssh_resize(WOLFSSH *ssh, word32 cols, word32 rows, word32 wp, word32 hp, void *ctx)
{
	term *t = ctx;
	if (cols >= 20 && cols <= 400) t->cols = cols;
	if (rows >= 5 && rows <= 200) t->rows = rows;
	return WS_SUCCESS;
}

/* ---------- term transport over an SSH channel ---------- */

/* >0: data. 0: nothing yet (a timeout, or the client sent a control message such as a window
 * size change or keepalive). -1 only when the connection or channel really ended. */
static int ssh_rawrecv(term *t, u8 *buf, int n, int ms)
{
	t->io_wait = ms;
	int r = wolfSSH_stream_read((WOLFSSH *)t->ssh, buf, n);
	if (r > 0) { t->ssh_odd = 0; return r; }
	if (r == 0) return 0;
	int err = r == WS_FATAL_ERROR ? wolfSSH_get_error((WOLFSSH *)t->ssh) : r;
	if (err == WS_WANT_READ || err == WS_CHAN_RXD || err == WS_WINDOW_FULL || err == WS_SUCCESS) return 0;
	if (err == WS_EOF || err == WS_CHANNEL_CLOSED || err == WS_SOCKET_ERROR_E) return -1;
	if (++t->ssh_odd > 50) return -1;             /* something else, again and again: give up */
	return 0;
}

static int ssh_rawsend(term *t, const void *buf, int n)
{
	WOLFSSH *ssh = t->ssh;
	const u8 *p = buf;
	u64 start = gettime();
	while (n > 0) {
		int r = wolfSSH_stream_send(ssh, (byte *)p, n);
		if (r > 0) { p += r; n -= r; continue; }
		int err = r == WS_FATAL_ERROR ? wolfSSH_get_error(ssh) : r;
		if ((err == WS_WINDOW_FULL || err == WS_WANT_WRITE || err == WS_WANT_READ) && diff_msec(start, gettime()) < 30000) {
			t->io_wait = 200;                     /* let wolfSSH read the client's window adjust */
			wolfSSH_worker(ssh, NULL);
			continue;
		}
		return -1;
	}
	return 0;
}

/* Ends the channel the polite way: exit status, then wait (up to 15 s) until the client
 * closes its side. Closing the socket earlier can make the client drop output still on the way. */
static void ssh_finish(term *t, int status)
{
	WOLFSSH *ssh = t->ssh;
	if (!t->closed) wolfSSH_stream_exit(ssh, status);
	u64 t0 = gettime();
	t->io_wait = 300;
	int limit = quitting ? 1000 : 15000;          /* restarting: do not keep the console waiting */
	while (!t->closed && diff_msec(t0, gettime()) < limit) {
		int r = wolfSSH_worker(ssh, NULL);
		int err = r < 0 ? wolfSSH_get_error(ssh) : r;
		if (err == WS_WANT_READ || err == WS_SUCCESS || err == WS_CHAN_RXD || err == WS_WINDOW_FULL) continue;
		break;                                    /* channel closed, EOF or the socket went away */
	}
}

#include "sftp_impl.h"

/* ---------- sessions ---------- */

static void ssh_session(session *s)
{
	term *t = calloc(1, sizeof(term));
	if (!t) return;
	WOLFSSH *ssh = wolfSSH_new(ssh_ctx);
	if (!ssh) { free(t); say("[%d] SSH: out of memory\n", s->id); return; }
	t->s = s;
	t->sock = s->ctrl;
	t->cols = 80;
	t->rows = 24;
	t->crlf = 1;
	t->ssh = ssh;
	t->rawrecv = ssh_rawrecv;
	t->rawsend = ssh_rawsend;
	wolfSSH_SetIOReadCtx(ssh, t);
	wolfSSH_SetIOWriteCtx(ssh, t);
	wolfSSH_SetUserAuthCtx(ssh, s);
	wolfSSH_SetTerminalResizeCb(ssh, ssh_resize);
	wolfSSH_SetTerminalResizeCtx(ssh, t);

	u64 t0 = gettime();
	int r;
	t->io_wait = 2000;
	while ((r = wolfSSH_accept(ssh)) != WS_SUCCESS) {
		int err = wolfSSH_get_error(ssh);
		if ((err == WS_WANT_READ || err == WS_WANT_WRITE) && diff_msec(t0, gettime()) < 60000 && !quitting) continue;
		say("[%d] SSH handshake ended: %s\n", s->id, wolfSSH_get_error_name(ssh));
		wolfSSH_free(ssh);
		free(t);
		return;
	}
	u32 hs_ms = diff_msec(t0, gettime());
	WS_SessionType type = wolfSSH_GetSessionType(ssh);
	if (ssh->widthChar >= 20) t->cols = ssh->widthChar;
	if (ssh->heightRows >= 5) t->rows = ssh->heightRows;
	s->t = t;
	if (type == WOLFSSH_SESSION_EXEC) {
		char cmd[LINE_MAX_LEN];
		const char *c = wolfSSH_GetSessionCommand(ssh);
		snprintf(cmd, sizeof(cmd), "%s", c ? c : "");
		t->crlf = 0;                              /* plain "\n": output may go to a file or a pipe */
		say("[%d] SSH %s runs: %s\n", s->id, s->peer, cmd);
		s->in_cmd = 1;
		shell_run(t, cmd);
		s->in_cmd = 0;
		ssh_finish(t, 0);
	} else if (type == WOLFSSH_SESSION_SHELL || type == WOLFSSH_SESSION_TERMINAL) {
		say("[%d] SSH shell for %s (handshake %u ms)\n", s->id, s->peer, hs_ms);
		shell_loop(t);
		ssh_finish(t, 0);
	} else if (type == WOLFSSH_SESSION_SUBSYSTEM && wolfSSH_GetSessionCommand(ssh) && !strcmp(wolfSSH_GetSessionCommand(ssh), "sftp")) {
		say("[%d] SFTP for %s\n", s->id, s->peer);
		sftp_serve(t);
		ssh_finish(t, 0);
	} else {
		term_puts(t, "Unknown SSH request: this server has a shell, commands and SFTP.\n");
		ssh_finish(t, 1);
	}
	s->t = NULL;
	wolfSSH_shutdown(ssh);
	wolfSSH_free(ssh);
	free(t);
}

static void *ssh_thread(void *arg)
{
	session *s = arg;
	for (;;) {
		LWP_SemWait(s->wake);
		say("[%d] SSH from %s\n", s->id, s->peer);
		ssh_session(s);
		close_gently(s->ctrl);
		say("[%d] SSH closed\n", s->id);
		LWP_MutexLock(sess_lock);
		s->active = 0;
		LWP_MutexUnlock(sess_lock);
	}
	return NULL;
}

static void *ssh_accept_thread(void *arg)
{
	s32 lsock = net_socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
	struct sockaddr_in a;
	memset(&a, 0, sizeof(a));
	a.sin_family = AF_INET;
	a.sin_port = htons(SSH_PORT);
	a.sin_addr.s_addr = INADDR_ANY;
	if (lsock < 0 || net_bind(lsock, (struct sockaddr *)&a, sizeof(a)) || net_listen(lsock, 2)) {
		say("Could not listen on port %d\n", SSH_PORT);
		return NULL;
	}
	for (;;) {
		struct sockaddr_in c;
		u32 clen = sizeof(c);
		s32 cs = net_accept(lsock, (struct sockaddr *)&c, &clen);
		if (cs < 0) continue;
		gcremote_entropy_add((u32)gettime() ^ c.sin_addr.s_addr ^ c.sin_port);
		if (quitting) { net_close(cs); continue; }
		session *slot = NULL;
		/* both busy: a session may just be closing, so wait up to 5 s for one */
		for (int wait = 0; wait < 50 && !slot && !quitting; wait++) {
			LWP_MutexLock(sess_lock);
			for (int i = 0; i < MAX_SSH && !slot; i++) if (!sshs[i].active) slot = &sshs[i];
			if (!slot) { LWP_MutexUnlock(sess_lock); usleep(100 * 1000); }
		}
		if (!slot) LWP_MutexLock(sess_lock);
		if (slot) {
			slot->ctrl = cs;
			slot->pasv = -1;
			slot->kick = 0;
			slot->in_cmd = 0;
			slot->rnfr[0] = slot->cpfr[0] = 0;
			strcpy(slot->cwd, "/");
			inet_ntoa_r(c.sin_addr, slot->peer, sizeof(slot->peer));
			slot->last_cmd = now_ms();
			slot->active = 1;
		}
		LWP_MutexUnlock(sess_lock);
		if (slot) LWP_SemPost(slot->wake);
		else net_close(cs);
	}
	return NULL;
}

static void ssh_start(void)
{
	if (wolfSSH_Init() != WS_SUCCESS) { say("SSH: init failed\n"); return; }
	ssh_ctx = wolfSSH_CTX_new(WOLFSSH_ENDPOINT_SERVER, NULL);
	if (!ssh_ctx) { say("SSH: out of memory\n"); return; }
	wolfSSH_SetIORecv(ssh_ctx, ssh_io_recv);
	wolfSSH_SetIOSend(ssh_ctx, ssh_io_send);
	wolfSSH_SetUserAuth(ssh_ctx, ssh_userauth);
	if (ssh_load_keys()) { say("SSH is off\n"); return; }
	for (int i = 0; i < MAX_SSH; i++) {
		session *s = &sshs[i];
		s->id = MAX_SESSIONS + MAX_SHELLS + 1 + i;
		s->pasv = -1;
		s->buf = memalign(32, IO_SIZE);
		s->fi = memalign(32, sizeof(flippyfileinfo));
		s->fi2 = memalign(32, sizeof(flippyfileinfo));
		LWP_SemInit(&s->wake, 0, 1);
		if (start_thread(&s->thread, ssh_thread, s, 256 * 1024, "an SSH worker")) return;
	}
	lwp_t th;
	if (start_thread(&th, ssh_accept_thread, NULL, 32 * 1024, "the SSH listener")) return;
	ssh_ready = 1;
	say("SSH ready, key %s\n", ssh_fingerprint);         /* the password is on the panel, not in the log */
}

/* shell command: passwd */
static void cmd_passwd(term *t)
{
	char a[64], b[64];
	int n = 0;
	for (int round = 0; round < 2; round++) {
		char *dst = round ? b : a;
		term_puts(t, round ? "Again: " : "New SSH password (4 or more characters, or just Enter for none): ");
		n = 0;
		for (;;) {
			int k = term_key(t);
			if (k < 0 || k == 3) { term_puts(t, "\n"); return; }
			if (k == '\r' || k == '\n') break;
			if ((k == 127 || k == 8) && n) { n--; continue; }
			if (k >= 32 && k < 127 && n < 62) dst[n++] = k;
		}
		dst[n] = 0;
		term_puts(t, "\n");
	}
	if (strcmp(a, b)) { term_err(t, "%s", "They differ, nothing changed.\n"); return; }
	if (set_password(a)) term_err(t, "%s", "Not changed: use 4 to 62 characters (and a card must be in).\n");
	else if (!a[0]) { term_puts(t, "SSH password removed: logging in needs no password now.\n"); say("SSH password removed\n"); }
	else { term_puts(t, "SSH password set. It is also on the TV.\n"); say("SSH password set\n"); }
}
