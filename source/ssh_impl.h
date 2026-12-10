/*
 * ssh_impl.h - SSH and SFTP server (wolfSSH), included into main.c after shell_impl.h.
 * The ed25519 host key is kept in /<card>/.gcremote/, the password in config.ini.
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

static int ssh_load_keys(void)
{
	if (!conf_card[0]) { log_err(LS_SSH, "no device to keep its key on"); return -1; }
	WC_RNG rng;
	if (wc_InitRng(&rng)) { log_err(LS_SSH, "random generator failed"); return -1; }

	ed25519_key key;
	u8 der[256];
	wc_ed25519_init(&key);
	int dlen = conf_read("ssh_host_ed25519_key.der", der, sizeof(der));
	word32 idx = 0;
	if (dlen <= 0 || wc_Ed25519PrivateKeyDecode(der, &idx, &key, dlen)) {
		u64 t0 = gettime();
		wc_ed25519_free(&key);
		wc_ed25519_init(&key);
		if (wc_ed25519_make_key(&rng, ED25519_KEY_SIZE, &key)) { wc_FreeRng(&rng); log_err(LS_SSH, "making a key failed"); return -1; }
		dlen = wc_Ed25519KeyToDer(&key, der, sizeof(der));
		if (dlen <= 0) { wc_FreeRng(&rng); log_err(LS_SSH, "key export failed"); return -1; }
		if (conf_write("ssh_host_ed25519_key.der", der, dlen)) log_warn(LS_SSH, "could not save the host key (it changes at every start)");
		else log_info(LS_SSH, "new host key made in %u ms", diff_msec(t0, gettime()));
	}
	u8 pub[32];
	word32 publen = sizeof(pub);
	if (wc_ed25519_export_public(&key, pub, &publen) == 0) make_fingerprint(pub);
	wc_ed25519_free(&key);
	wc_FreeRng(&rng);

	if (wolfSSH_CTX_UsePrivateKey_buffer(ssh_ctx, der, dlen, WOLFSSH_FORMAT_ASN1) != WS_SUCCESS) {
		log_err(LS_SSH, "host key not accepted");
		return -1;
	}
	return 0;
}

/* ---------- wolfSSH callbacks ---------- */

static int ssh_io_failed(term *t, int error)
{
	if (!error || error == EPIPE || error == ECONNRESET || error == ENOTCONN || error == ECONNABORTED) {
		t->ssh_peer_closed = 1;
		return WS_CBIO_ERR_CONN_CLOSE;
	}
	t->ssh_io_error = error;
	return WS_CBIO_ERR_GENERAL;
}

static int ssh_io_recv(WOLFSSH *ssh, void *buf, word32 sz, void *ctx)
{
	term *t = ctx;
	u64 start = gettime();
	for (;;) {
		if (quitting && t->io_wait < 0) return WS_CBIO_ERR_CONN_CLOSE;   /* bounded waits end by themselves */
		int left = t->io_wait < 0 ? 1000 : t->io_wait - (int)diff_msec(start, gettime());
		if (left <= 0 && t->io_wait) return WS_CBIO_ERR_WANT_READ;
		if (left > 1000) left = 1000;
		fd_set rf;
		FD_ZERO(&rf);
		FD_SET(t->sock, &rf);
		struct timeval tv = { left / 1000, (left % 1000) * 1000 };
		if (net_select(t->sock + 1, &rf, NULL, NULL, &tv) <= 0) {
			if (!t->io_wait) return WS_CBIO_ERR_WANT_READ;
			continue;
		}
		int r = net_recv(t->sock, buf, sz, 0);
		int error = r < 0 ?
#ifdef GCREMOTE_HOST
			errno
#else
			-r
#endif
			: 0;
		gcremote_entropy_add((u32)gettime());
		if (r > 0) { net_count_rx((unsigned)r); return r; }
		if (r < 0 && (error == EINTR || error == EAGAIN || error == EWOULDBLOCK)) continue;
		return ssh_io_failed(t, error);
	}
}

static int ssh_io_send(WOLFSSH *ssh, void *buf, word32 sz, void *ctx)
{
	term *t = ctx;
	int r = send_all(t->sock, buf, sz);
	return r < 0 ? ssh_io_failed(t, -r) : (int)sz;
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
		log_c_warn(s, "wrong password from %s", s ? s->peer : "?");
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
	if (err == WS_EOF && t->probe_eof) {
		/* the input ended, and every further read says so without looking at the socket: whether the client
		 * itself is still there shows on the connection (closed, reset, or a channel close it sent) */
		if (conn_broken(t->sock)) return -1;
		fd_set rf;
		FD_ZERO(&rf);
		FD_SET(t->sock, &rf);
		struct timeval tv = { 0, 0 };
		if (net_select(t->sock + 1, &rf, NULL, NULL, &tv) <= 0) return -2;
		t->io_wait = 0;
		int w = wolfSSH_worker((WOLFSSH *)t->ssh, NULL);
		int we = w == WS_FATAL_ERROR ? wolfSSH_get_error((WOLFSSH *)t->ssh) : w;
		if (t->ssh_peer_closed || t->ssh_io_error || we == WS_CHANNEL_CLOSED || we == WS_SOCKET_ERROR_E
		    || (w == WS_FATAL_ERROR && we != WS_WANT_READ && we != WS_EOF)) return -1;
		return -2;
	}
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
#include "scp_impl.h"

/* ---------- sessions ---------- */

static int ssh_session(session *s)
{
	term *t = calloc(1, sizeof(term));
	if (!t) { log_c_err(s, "out of memory"); return 0; }
	WOLFSSH *ssh = wolfSSH_new(ssh_ctx);
	if (!ssh) { free(t); log_c_err(s, "out of memory"); return 0; }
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
		if (t->ssh_io_error) log_c_err(s, "handshake I/O failed: %s", strerror(t->ssh_io_error));
		else if (t->ssh_peer_closed) log_c(s, "%s closed the connection before login", s->peer);
		else if (!quitting) {
			if (err == WS_WANT_READ || err == WS_WANT_WRITE) log_c(s, "%s timed out before login", s->peer);
			else log_c(s, "handshake ended: %s", wolfSSH_get_error_name(ssh));
		}
		wolfSSH_free(ssh);
		free(t);
		return 0;
	}
	log_c(s, "%s connected", s->peer);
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
		s->svc = !strncmp(cmd, "scp ", 4) ? "SCP" : "Shell";
		log_c(s, "%s runs: %s", s->peer, cmd);
		s->in_cmd = 1;
		if (!strncmp(cmd, "scp ", 4)) scp_serve(t, cmd + 4);       /* the classic SCP protocol */
		else shell_run(t, cmd);
		s->in_cmd = 0;
		ssh_finish(t, t->failed);
	} else if (type == WOLFSSH_SESSION_SHELL || type == WOLFSSH_SESSION_TERMINAL) {
		s->svc = "Shell";
		{ char tm[24]; log_c(s, "%s opened a shell (handshake %s)", s->peer, fmt_time(tm, hs_ms)); }
		shell_loop(t);
		ssh_finish(t, 0);
	} else if (type == WOLFSSH_SESSION_SUBSYSTEM && wolfSSH_GetSessionCommand(ssh) && !strcmp(wolfSSH_GetSessionCommand(ssh), "sftp")) {
		s->svc = "SFTP";
		log_c(s, "%s opened SFTP", s->peer);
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
	return 1;
}

static void *ssh_thread(void *arg)
{
	session *s = arg;
	for (;;) {
		LWP_SemWait(s->wake);
		s->svc = "SSH";
		int connected = ssh_session(s);
		close_gently(s->ctrl);
		s->svc = LS_SSH;                                          /* the session ends under the tag it began with */
		if (connected) log_c(s, "%s disconnected", s->peer);
		LWP_MutexLock(sess_lock);
		s->active = 0;
		LWP_MutexUnlock(sess_lock);
	}
	return NULL;
}

static void *ssh_accept_thread(void *arg)
{
	s32 lsock = net_socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
	listener_keepalive(lsock);
	struct sockaddr_in a;
	memset(&a, 0, sizeof(a));
	a.sin_family = AF_INET;
	a.sin_port = htons(SSH_PORT);
	a.sin_addr.s_addr = INADDR_ANY;
	if (lsock < 0 || net_bind(lsock, (struct sockaddr *)&a, sizeof(a)) || net_listen(lsock, 2)) {
		log_err(LS_SSH, "could not listen on port %d", SSH_PORT);
		return NULL;
	}
	for (;;) {
		struct sockaddr_in c;
		u32 clen = sizeof(c);
		s32 cs = net_accept(lsock, (struct sockaddr *)&c, &clen);
		if (cs < 0) continue;
		gcremote_entropy_add((u32)gettime() ^ c.sin_addr.s_addr ^ c.sin_port);
		if (quitting) { net_close(cs); continue; }
		if (sockets_in_use() + 1 > SOCKET_LIMIT) { close_gently(cs); continue; }       /* lwIP has 16 sockets: one stays free for the clock and names */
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

static int ssh_start_now(void)
{
	if (wolfSSH_Init() != WS_SUCCESS) { log_err(LS_SSH, "init failed"); return -1; }
	ssh_ctx = wolfSSH_CTX_new(WOLFSSH_ENDPOINT_SERVER, NULL);
	if (!ssh_ctx) { log_err(LS_SSH, "out of memory"); return -1; }
	wolfSSH_SetIORecv(ssh_ctx, ssh_io_recv);
	wolfSSH_SetIOSend(ssh_ctx, ssh_io_send);
	wolfSSH_SetUserAuth(ssh_ctx, ssh_userauth);
	if (ssh_load_keys()) { log_info(LS_SSH, "off, no host key"); return -1; }
	for (int i = 0; i < MAX_SSH; i++) {
		session *s = &sshs[i];
		s->id = MAX_SESSIONS + 1 + i;
		s->svc = "SSH";
		s->pasv = -1;
		s->buf = memalign(32, IO_SIZE);
		s->buf2 = memalign(32, IO_SIZE);                       /* the second block of an SCP transfer: read or written while the first is sent or received */
		s->fi = memalign(32, sizeof(flippyfileinfo));
		s->fi2 = memalign(32, sizeof(flippyfileinfo));
		LWP_SemInit(&s->wake, 0, 1);
		if (start_thread(&s->thread, ssh_thread, s, 256 * 1024, "an SSH worker")) return -1;
	}
	lwp_t th;
	if (start_thread(&th, ssh_accept_thread, NULL, 32 * 1024, "the SSH listener")) return -1;
	log_info(LS_SSH, "ready");                                  /* fingerprint is on Status and in SITE INFO */
	return 0;
}

static void ssh_start(void) { ssh_ready = ssh_start_now() ? -1 : 1; }

/* shell command: passwd */
static void cmd_passwd(term *t)
{
	char a[64], b[64];
	int n = 0;
	for (int round = 0; round < 2; round++) {
		char *dst = round ? b : a;
		term_puts(t, round ? "Again: " : "New password (Enter for none): ");
		n = 0;
		for (;;) {
			int k = term_key(t);
			if (k < 0 || k == 3) { term_puts(t, "\n"); return; }
			if (k == '\r' || k == '\n') break;
			if ((k == 127 || k == 8) && n) { n--; continue; }
			if (k >= 32 && k < 127 && n < (int)sizeof(a) - 1) dst[n++] = k;
		}
		dst[n] = 0;
		term_puts(t, "\n");
	}
	if (strcmp(a, b)) { term_err(t, "%s", "They differ, nothing changed.\n"); return; }
	if (set_password(a)) term_err(t, "%s", "Not changed: settings must be writable, and the password cannot contain semicolons or edge spaces.\n");
	else if (!a[0]) { term_puts(t, "Password removed: FTP and SSH need none now, SMB uses \"" SMB_DEFAULT_PW "\".\n"); log_info(LS_GCREMOTE, "password removed"); }
	else { term_puts(t, "Password set for FTP, SSH, SFTP and SMB. It is also on the TV.\n"); log_info(LS_GCREMOTE, "password set"); }
}
