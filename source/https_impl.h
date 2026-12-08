/*
 * https_impl.h - an HTTP/HTTPS client (wolfSSL) with wget and update on top, included into
 * main.c after netextra_impl.h. Certificates are checked against the roots in cacerts.h and,
 * if present, .gcremote/cacert.pem on the start card.
 */
#include <wolfssl/ssl.h>
#include <wolfssl/error-ssl.h>
#include <wolfssl/wolfcrypt/error-crypt.h>
#include <wolfssl/wolfcrypt/sha256.h>
#include "cacerts.h"

#define WEB_TIMEOUT_MS  30000
#ifndef INADDR_NONE
#define INADDR_NONE     0xffffffffu
#endif
#define WEB_MAX_JSON    (512 * 1024)
#define WEB_URL_CAP     2048
#define UPDATE_REPO     "Roy-Meijer/gcremote"
#include "ghjson.h"

static mutex_t web_lock;
static WOLFSSL_CTX *web_ctx;

/* wolfSSL checks certificate dates against this: UTC, while the console clock runs local */
time_t gcremote_time(time_t *t)
{
	time_t now = time(NULL);
#ifndef GCREMOTE_HOST
	time_t utc = now - tz_minutes * 60;
	if (tz_eu && to_local((u32)utc) != (u32)now) utc -= 3600;    /* summer time */
	now = utc;
#endif
	if (t) *t = now;
	return now;
}

static int web_wait(s32 s, int ms)
{
	fd_set f;
	FD_ZERO(&f);
	FD_SET(s, &f);
	struct timeval tv = { ms / 1000, (ms % 1000) * 1000 };
	return net_select(s + 1, &f, NULL, NULL, &tv);
}

static int web_recv_cb(WOLFSSL *ssl, char *buf, int sz, void *ctx)
{
	s32 s = *(s32 *)ctx;
	if (web_wait(s, WEB_TIMEOUT_MS) <= 0) return WOLFSSL_CBIO_ERR_TIMEOUT;
	int r = net_recv(s, buf, sz, 0);
	return r > 0 ? r : r == 0 ? WOLFSSL_CBIO_ERR_CONN_CLOSE : WOLFSSL_CBIO_ERR_GENERAL;
}

static int web_send_cb(WOLFSSL *ssl, char *buf, int sz, void *ctx)
{
	int r = net_send(*(s32 *)ctx, buf, sz, 0);
	return r > 0 ? r : WOLFSSL_CBIO_ERR_GENERAL;
}

/* reads a file from a card into memory (at most max bytes); NULL if missing */
static u8 *web_slurp(const char *path, u32 max, u32 *len)
{
	static flippyfileinfo fi ATTRIBUTE_ALIGN(32);
	vfile vf;
	if (v_open(path, &vf, &fi, 0, 0)) return NULL;
	u32 n = vf.size > max ? max : (u32)vf.size;
	u8 *buf = memalign(32, (n + 32) & ~31);
	int bad = !buf;
	for (u32 off = 0; !bad && off < n; off += IO_SIZE) bad = v_read(&vf, buf + off, n - off > IO_SIZE ? IO_SIZE : n - off, off);
	v_close(&vf);
	if (bad) { free(buf); return NULL; }
	*len = n;
	return buf;
}

static int web_init(void)
{
	if (web_ctx) return 0;
	wolfSSL_Init();
	web_ctx = wolfSSL_CTX_new(wolfSSLv23_client_method());
	if (!web_ctx) return -1;
	for (unsigned i = 0; i < sizeof(ca_roots) / sizeof(ca_roots[0]); i++)
		wolfSSL_CTX_load_verify_buffer(web_ctx, ca_roots[i].der, ca_roots[i].len, WOLFSSL_FILETYPE_ASN1);
	char extra[PATH_MAX_LEN];
	u32 n;
	u8 *pem;
	if (!conf_path("cacert.pem", extra, sizeof(extra)) && (pem = web_slurp(extra, 1 << 20, &n))) {
		int r = wolfSSL_CTX_load_verify_buffer(web_ctx, pem, n, WOLFSSL_FILETYPE_PEM);
		(r == WOLFSSL_SUCCESS ? log_info : log_warn)(LS_HTTPS, "extra certificates from %s %s", extra, r == WOLFSSL_SUCCESS ? "loaded" : "not loaded");
		free(pem);
	}
	wolfSSL_CTX_set_verify(web_ctx, WOLFSSL_VERIFY_PEER, NULL);
	wolfSSL_CTX_SetIORecv(web_ctx, web_recv_cb);
	wolfSSL_CTX_SetIOSend(web_ctx, web_send_cb);
	return 0;
}

typedef struct {
	s32 sock;
	WOLFSSL *ssl;
	u8 buf[4096];
	int len, pos;
} web_conn;

static void web_close(web_conn *c)
{
	if (c->ssl) { wolfSSL_shutdown(c->ssl); wolfSSL_free(c->ssl); }
	if (c->sock >= 0) { net_close(c->sock); atomic_fetch_sub(&bg_sockets, 1); }
	c->ssl = NULL;
	c->sock = -1;
}

static int web_fill(web_conn *c)
{
	int r;
	if (c->ssl) {
		r = wolfSSL_read(c->ssl, c->buf, sizeof(c->buf));
		if (r <= 0) {
			int e = wolfSSL_get_error(c->ssl, r);
			r = e == WOLFSSL_ERROR_ZERO_RETURN || e == SOCKET_PEER_CLOSED_E ? 0 : -1;    /* closed = the end */
		}
	} else r = web_wait(c->sock, WEB_TIMEOUT_MS) > 0 ? net_recv(c->sock, c->buf, sizeof(c->buf), 0) : -1;
	c->pos = 0;
	c->len = r > 0 ? r : 0;
	return r;
}

/* Returns max for a line that did not fit, after reading past the whole line. */
static int web_line(web_conn *c, char *out, int max)
{
	int n = 0;
	for (;;) {
		if (c->pos == c->len && web_fill(c) <= 0) return n ? n : -1;
		char ch = c->buf[c->pos++];
		if (ch == '\n') break;
		if (ch == '\r') continue;
		if (n < max - 1) out[n] = ch;
		if (n < max) n++;
	}
	out[n < max ? n : max - 1] = 0;
	return n;
}

static int web_write(web_conn *c, const char *s, int n)
{
	if (c->ssl) return wolfSSL_write(c->ssl, s, n) == n ? 0 : -1;
	while (n > 0) {
		int r = net_send(c->sock, s, n, 0);
		if (r <= 0) return -1;
		s += r;
		n -= r;
	}
	return 0;
}

typedef struct { int https; char host[128]; u16 port; const char *path; } web_url;

static int web_parse(const char *url, web_url *u)
{
	const char *p = url;
	if (!strncasecmp(p, "https://", 8)) { u->https = 1; p += 8; u->port = 443; }
	else if (!strncasecmp(p, "http://", 7)) { u->https = 0; p += 7; u->port = 80; }
	else return -1;
	int n = strcspn(p, ":/?");
	if (!n || n >= (int)sizeof(u->host)) return -1;
	memcpy(u->host, p, n);
	u->host[n] = 0;
	p += n;
	if (*p == ':') { u->port = atoi(p + 1); p += strcspn(p, "/?"); }
	u->path = p;
	return u->port ? 0 : -1;
}

/* names whose DNS answer often does not come: ip-api.com gives its address with TTL 0, so a router asks its name servers
 * every time and those often do not answer (the time zone lookup failed at every start on 6 Dec). Their address, as it
 * has been for years, when DNS gives none; the request still names the host */
static const struct { const char *host, *ip; } dns_fallback[] = { { "ip-api.com", "208.95.112.1" } };

static const char *web_connect(web_conn *c, const web_url *u)
{
	static char why[96];
	c->sock = -1;
	c->ssl = NULL;
	c->len = c->pos = 0;
	u32 ip = inet_addr(!strcmp(u->host, "localhost") ? "127.0.0.1" : u->host);
	if (ip == INADDR_NONE) ip = dns_lookup(u->host);
	for (unsigned i = 0; (!ip || ip == INADDR_NONE) && i < sizeof(dns_fallback) / sizeof(dns_fallback[0]); i++)
		if (!strcmp(u->host, dns_fallback[i].host)) ip = inet_addr(dns_fallback[i].ip);
	if (!ip || ip == INADDR_NONE) { snprintf(why, sizeof(why), "cannot find %s (DNS)", u->host); return why; }
	if (sockets_in_use() + 1 > SOCKET_LIMIT) return "the console has no free network socket right now";
	c->sock = net_socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
	if (c->sock < 0) return "no socket";
	atomic_fetch_add(&bg_sockets, 1);
	struct sockaddr_in a;
	memset(&a, 0, sizeof(a));
	a.sin_family = AF_INET;
	a.sin_port = htons(u->port);
	a.sin_addr.s_addr = ip;
	if (net_connect(c->sock, (struct sockaddr *)&a, sizeof(a)) < 0) { web_close(c); snprintf(why, sizeof(why), "cannot connect to %s", u->host); return why; }
	if (!u->https) return NULL;
	if (web_init() || !(c->ssl = wolfSSL_new(web_ctx))) { web_close(c); return "TLS setup failed"; }
	if (inet_addr(u->host) == INADDR_NONE) wolfSSL_UseSNI(c->ssl, WOLFSSL_SNI_HOST_NAME, u->host, strlen(u->host));
	wolfSSL_check_domain_name(c->ssl, u->host);
	wolfSSL_SetIOReadCtx(c->ssl, &c->sock);
	wolfSSL_SetIOWriteCtx(c->ssl, &c->sock);
	if (wolfSSL_connect(c->ssl) != WOLFSSL_SUCCESS) {
		int e = wolfSSL_get_error(c->ssl, 0);
		const char *hint = e == ASN_NO_SIGNER_E ? "certificate from an unknown authority (add it to .gcremote/cacert.pem)"
		                 : e == ASN_AFTER_DATE_E || e == ASN_BEFORE_DATE_E ? "certificate date does not fit the clock (check date)"
		                 : e == DOMAIN_NAME_MISMATCH ? "certificate is for another name" : "secure connection failed";
		web_close(c);
		snprintf(why, sizeof(why), "%s (TLS error %d)", hint, e);
		return why;
	}
	return NULL;
}

typedef int (*web_sink)(void *arg, const u8 *data, int n, s64 total);

/* GET with redirects; the body goes to sink. 0 when the whole body arrived, else why not. */
static const char *http_get_ex(const char *url, const char *accept, web_sink sink, void *arg, int *status_out)
{
	if (status_out) *status_out = 0;
	static char why[160];
	if (strlen(url) >= WEB_URL_CAP) return "the URL is too long";
	/* Signed asset URLs can be long; keep request scratch space off the console stack. */
	struct {
		char cur[WEB_URL_CAP], location[WEB_URL_CAP];
		char line[WEB_URL_CAP + 32], req[WEB_URL_CAP + 256];
	} *http = malloc(sizeof(*http));
	if (!http) return "out of memory";
	snprintf(http->cur, sizeof(http->cur), "%s", url);
	LWP_MutexLock(web_lock);
	const char *err = NULL;
	for (int hop = 0; hop < 6 && !err; hop++) {
		web_url u;
		web_conn *c = malloc(sizeof(web_conn));
		if (!c) { err = "out of memory"; break; }
		if (web_parse(http->cur, &u)) { free(c); snprintf(why, sizeof(why), "not an http(s) address: %.100s", http->cur); err = why; break; }
		if ((err = web_connect(c, &u))) { free(c); break; }
		int n = snprintf(http->req, sizeof(http->req), "GET %s%s HTTP/1.1\r\nHost: %s\r\nUser-Agent: gcremote/" VERSION "\r\nAccept: %s\r\nConnection: close\r\n\r\n",
		                 *u.path == '/' ? "" : "/", u.path, u.host, accept ? accept : "*/*");
		int status = -1, chunked = 0, redirect = 0;
		s64 length = -1;
		http->location[0] = 0;
		if (n < 0 || n >= (int)sizeof(http->req)) err = "the HTTP request is too long";
		else if (web_write(c, http->req, n) || web_line(c, http->line, sizeof(http->line)) < 0 || sscanf(http->line, "HTTP/%*s %d", &status) != 1) {
			err = "no answer from the server";
		} else if (status_out) *status_out = status;
		int line_len;
		while (!err && (line_len = web_line(c, http->line, sizeof(http->line))) > 0) {
			char *v = strchr(http->line, ':');
			if (!v) continue;
			*v++ = 0;
			while (*v == ' ') v++;
			if (!strcasecmp(http->line, "Content-Length")) length = strtoll(v, NULL, 10);
			else if (!strcasecmp(http->line, "Transfer-Encoding") && strstr(v, "chunked")) chunked = 1;
			else if (status >= 300 && status < 400 && !strcasecmp(http->line, "Location")) {
				if (line_len >= (int)sizeof(http->line) || strlen(v) >= sizeof(http->location)) err = "the redirect URL is too long";
				else snprintf(http->location, sizeof(http->location), "%s", v);
			}
		}
		if (!err && http->location[0]) {
			if (http->location[0] == '/') n = snprintf(http->cur, sizeof(http->cur), "%s://%s:%u%s", u.https ? "https" : "http", u.host, u.port, http->location);
			else n = snprintf(http->cur, sizeof(http->cur), "%s", http->location);
			if (n < 0 || n >= (int)sizeof(http->cur)) err = "the redirect URL is too long";
			else redirect = 1;
		} else if (!err && status != 200) {
			snprintf(why, sizeof(why), "the server answered %d", status);
			err = why;
		}
		s64 left = length;
		while (!err && !redirect) {
			if (chunked) {
				if (web_line(c, http->line, sizeof(http->line)) < 0) { err = "the download broke off"; break; }
				left = strtoll(http->line, NULL, 16);
				if (left == 0) break;
			} else if (left == 0) break;
			while (left != 0) {
				if (c->pos == c->len) {
					int r = web_fill(c);
					if (r == 0 && length < 0 && !chunked) { left = 0; break; }   /* no length: until the end */
					if (r <= 0) { err = "the download broke off"; break; }
				}
				int take = c->len - c->pos;
				if (left > 0 && take > left) take = (int)left;
				if (sink(arg, c->buf + c->pos, take, length) < 0) { err = "stopped"; break; }
				c->pos += take;
				if (left > 0) left -= take;
			}
			if (!chunked) break;
			web_line(c, http->line, sizeof(http->line));                    /* the CRLF after each chunk */
		}
		web_close(c);
		free(c);
		if (!redirect) break;
		if (hop == 5) err = "too many redirects";
	}
	LWP_MutexUnlock(web_lock);
	free(http);
	return err;
}

static const char *http_get(const char *url, const char *accept, web_sink sink, void *arg) { return http_get_ex(url, accept, sink, arg, NULL); }

/* ---------- wget ---------- */

typedef struct { term *t; vfile vf; u8 *buf; u32 fill; u64 off, done; u64 t0, shown; int bad, quiet; } wget_state;

static int wget_sink(void *arg, const u8 *data, int n, s64 total)
{
	wget_state *w = arg;
	while (n > 0) {
		u32 k = IO_SIZE - w->fill < (u32)n ? IO_SIZE - w->fill : (u32)n;
		memcpy(w->buf + w->fill, data, k);
		w->fill += k;
		data += k;
		n -= k;
		w->done += k;
		if (w->fill == IO_SIZE) {
			if (v_write(&w->vf, w->buf, w->fill, (u32)w->off)) { w->bad = 1; return -1; }
			w->off += w->fill;
			w->fill = 0;
		}
	}
	u64 now = gettime();
	if (!w->quiet && w->t && w->t->crlf && !w->t->cap && !w->t->output && diff_msec(w->shown, now) > 2000) {
		u32 ms = diff_msec(w->t0, now);
		{ char a[24], b[24], c[24]; if (total > 0) term_printf(w->t, "\r%s of %s, %s   ", fmt_size(a, w->done), fmt_size(b, total), fmt_speed(c, w->done, ms));
		else term_printf(w->t, "\r%s, %s   ", fmt_size(a, w->done), fmt_speed(c, w->done, ms)); }
		w->shown = now;
	}
	return term_interrupted(w->t) ? -1 : 0;
}

/* downloads url into a card file (any old file there is replaced); NULL when it worked */
static const char *web_download(const char *url, const char *path, term *t, int quiet, flippyfileinfo *fi, u8 *buf, u64 *bytes)
{
	wget_state w = { .t = t, .buf = buf, .t0 = gettime(), .quiet = quiet };
	w.shown = w.t0;
	if (v_open(path, &w.vf, fi, 1, 0)) return "cannot create the file";
	const char *err = http_get(url, NULL, wget_sink, &w);
	if (!err && w.fill && v_write(&w.vf, w.buf, w.fill, (u32)w.off)) w.bad = 1;
	if ((err || w.bad) && whole_save_upload(&w.vf)) w.vf.virtual_failed = 1;     /* a save is only written whole */
	if (v_close(&w.vf)) w.bad = 1;
	if (!quiet) term_puts(t, "\r");
	if (err || w.bad) { drop_failed_output(path); return w.bad ? "could not write to the device" : err; }
	*bytes = w.done;
	return NULL;
}

static void cmd_wget(cmdctx *c)
{
	const char *url = NULL, *name = NULL;
	int quiet = 0;
	for (int i = 1; i < c->argc; i++) {
		if (!strcmp(c->argv[i], "-O") && i + 1 < c->argc) name = c->argv[++i];
		else if (!strcmp(c->argv[i], "-q")) quiet = 1;
		else url = c->argv[i];
	}
	if (!url) { term_err(c->t, "%s", "usage: wget [-q] [-O file] http(s)://...\n"); return; }
	char base[128] = "index.html", path[PATH_MAX_LEN];
	if (!name) {
		const char *p = strstr(url, "://");
		p = p ? strchr(p + 3, '/') : NULL;
		if (p) {
			int n = strcspn(p, "?#");
			const char *b = p + n;
			while (b > p && b[-1] != '/') b--;
			if (p + n > b) snprintf(base, sizeof(base), "%.*s", (int)(p + n - b), b);
		}
		name = base;
	}
	if (resolve(c, name, path)) return;
	if (v_exists(path) && name == base) { term_err(c->t, "wget: %s exists already (choose another name with -O)\n", path); return; }
	u64 t0 = gettime(), bytes = 0;
	const char *err = web_download(url, path, c->t, quiet, c->s->fi, c->s->buf, &bytes);
	if (err) { term_err(c->t, "wget: %s\n", err); return; }
	u32 ms = diff_msec(t0, gettime());
	{ char a[24], b[24], d[24]; term_printf(c->t, "%s: %s in %s, %s\n", path, fmt_size(a, bytes), fmt_time(b, ms), fmt_speed(d, bytes, ms)); }
	log_c(c->s, "wget %s -> %s", url, path);
}

/* ---------- update from GitHub releases ---------- */

typedef struct { u8 *buf; u32 len, max; } mem_sink;

static int mem_sink_fn(void *arg, const u8 *data, int n, s64 total)
{
	mem_sink *m = arg;
	if (m->len + n > m->max) return -1;
	memcpy(m->buf + m->len, data, n);
	m->len += n;
	return 0;
}

/* "key": "value" inside [from, to) */
static int json_str(const char *from, const char *to, const char *key, char *out, int max)
{
	char pat[64];
	snprintf(pat, sizeof(pat), "\"%s\"", key);
	for (const char *p = from; (p = strstr(p, pat)) && p < to; p += strlen(pat)) {
		const char *q = p + strlen(pat);
		while (*q == ' ' || *q == ':' || *q == '\n' || *q == '\r' || *q == '\t') q++;
		if (*q != '"') continue;
		q++;
		int n = 0;
		while (q < to && *q && *q != '"' && n < max - 1) out[n++] = *q++;
		out[n] = 0;
		return 0;
	}
	return -1;
}

/* [clock] timezone = auto: the zone of the console's internet address (ip-api.com), summer time included.
 * A failed lookup is said once and tried again every minute (tz_retry) until it works. */
static u32 tz_retry_at;                          /* when to try the lookup again, 0 = not needed */
static int tz_lookup(void)
{
	static u8 buf[512];
	mem_sink m = { buf, 0, sizeof(buf) - 1 };
	const char *url = "http://ip-api.com/json/?fields=status,offset,timezone";
#ifdef GCREMOTE_HOST
	url = getenv("GCREMOTE_TEST_TZ");
	if (!url) return -1;
#endif
	const char *err = http_get(url, "application/json", mem_sink_fn, &m);
	char status[16] = "", zone[40];
	const char *off = NULL, *end = (const char *)buf;
	if (!err) {
		buf[m.len] = 0;
		end = (const char *)buf + m.len;
		off = strstr((const char *)buf, "\"offset\"");
		if (json_str((const char *)buf, end, "status", status, sizeof(status)) || strcmp(status, "success") || !off || !(off = strchr(off, ':')) ||
		    abs(atoi(off + 1) / 60) > 14 * 60) err = "no zone in the answer";
	}
	if (err) {
		if (!tz_retry_at) { char v[16]; tz_text(tz_minutes, tz_eu, v, sizeof(v)); log_warning(WARN_TIMEZONE, LS_TIMEZONE, "online lookup failed (%s), using UTC%s for now", err, v); }
		tz_retry_at = now_ms() + 60000 ? now_ms() + 60000 : 1;
		return -1;
	}
	tz_retry_at = 0;
	log_warning_resolved(WARN_TIMEZONE);
	int mins = atoi(off + 1) / 60;
	if (json_str((const char *)buf, end, "timezone", zone, sizeof(zone))) zone[0] = 0;
	if (mins != tz_minutes || tz_eu || strcmp(zone, tz_name)) {
		char v[16];
		tz_text(mins, 0, v, sizeof(v));
		log_info(LS_TIMEZONE, "%s, UTC%s (looked up online)", zone[0] ? zone : "?", v);
	}
	tz_minutes = mins;
	tz_eu = 0;                                   /* the offset already includes summer time */
	snprintf(tz_name, sizeof(tz_name), "%s", zone);
	return 0;
}

/* the time zone lookup again after it failed; a zone that differs from the one in use sets the clock again */
static void tz_retry(void)
{
	time_t before = time(NULL), utc = gcremote_time(NULL);           /* UTC with the zone in use until now */
	if (tz_lookup()) return;
	u32 local = to_local((u32)(utc + (time(NULL) - before)));
	if (clock_synced && labs((long)local - (long)time(NULL)) > 2) clock_set_local(local, clock_source);
}

static char update_check_line[128];             /* why the last update_check found nothing, as the log says it (gh_check_text); "" when it found a release */

static const char *update_check(release_info *ri)
{
	static char why[160];
	int status = 0;
	update_check_line[0] = 0;
	char repo[96] = UPDATE_REPO, api[256], *text = malloc(CONF_MAX);
	if (text && conf_text(text, CONF_MAX) >= 0) { char v[96]; if (!ini_get(text, "update", "repo", v, sizeof(v)) && v[0]) snprintf(repo, sizeof(repo), "%s", v); }
	free(text);
	snprintf(api, sizeof(api), "https://api.github.com/repos/%s/releases/latest", repo);
#ifdef GCREMOTE_HOST
	if (getenv("GCREMOTE_TEST_UPDATE_API")) snprintf(api, sizeof(api), "%s", getenv("GCREMOTE_TEST_UPDATE_API"));
#endif
	mem_sink m = { malloc(WEB_MAX_JSON + 1), 0, WEB_MAX_JSON };
	if (!m.buf) return "out of memory";
	const char *err = http_get_ex(api, "application/vnd.github+json", mem_sink_fn, &m, &status);
	if (err) {
		free(m.buf);
		int kind = gh_check_kind(1, status, 0);
		gh_check_text(update_check_line, sizeof(update_check_line), kind, status);
		if (kind == GH_CHECK_NOCONN) snprintf(update_check_line, sizeof(update_check_line), "could not check (%s)", err);     /* the reason, not just "no connection" */
		if (kind == GH_CHECK_NOREL) return "no release found";
		snprintf(why, sizeof(why), "GitHub: %s", err);
		return why;
	}
	m.buf[m.len] = 0;
	const char *j = (const char *)m.buf, *end = j + m.len;
	memset(ri, 0, sizeof(*ri));
	gh_release_parse(j, end, ri);
	free(m.buf);
	if (gh_check_kind(0, status, ri->tag[0] != 0) == GH_CHECK_NOREL) { gh_check_text(update_check_line, sizeof(update_check_line), GH_CHECK_NOREL, status); return "no release found"; }
	return NULL;
}

/* a line to a shell (t), or to the log */
/* the shell gets the text as it is; the log gets it as one line without its newline and ending period, at the level the caller says */
static void update_note(term *t, int warn, const char *fmt, ...)
{
	char buf[200];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	if (t) { term_puts(t, buf); return; }
	size_t n = strlen(buf);
	while (n && (buf[n - 1] == '\n' || buf[n - 1] == '.' || buf[n - 1] == ' ')) buf[--n] = 0;   /* no newline, no ending period, no " ..." */
	char *text = !strncmp(buf, "Warning: ", 9) ? buf + 9 : buf;
	if (text[0] >= 'A' && text[0] <= 'Z' && text[1] >= 'a' && text[1] <= 'z' && strncmp(text, "GitHub", 6)) text[0] = (char)(text[0] + 32);   /* one clause, lower case after the colon */
	for (char *p = strstr(text, ". "); p; p = strstr(p, ". ")) {                      /* a second sentence becomes the rest of the clause */
		p[0] = ','; 
		if (p[2] >= 'A' && p[2] <= 'Z' && p[3] >= 'a' && p[3] <= 'z') p[2] = (char)(p[2] + 32);
		p += 2;
	}
	(warn ? log_warn : log_info)(LS_UPDATE, "%s", text);
}

/* Downloads the release, checks it, saves it next to the running file, notes it and starts it. NULL when the
 * new build is on its way, else why not. Used by the update command, the answer to an offer and auto mode. */
static int update_busy(void);
static const char update_busy_again[] = "someone started a transfer or command while it was downloaded, not started (it will try again later)";
static const char update_busy_manual[] = "a transfer or save write started while it was downloaded, not started (try again when it is done, or add force)";

static const char *update_install(const release_info *ri, flippyfileinfo *fi, term *t, int auto_mode, const exit_force *ef)
{
	static char why[160];
	static atomic_int busy;
	if (!ri->url[0]) return "the release has no " UPDATE_ASSET;
	int has_sum = !strncmp(ri->digest, "sha256:", 7) && strlen(ri->digest + 7) == 64;
	if (auto_mode && !has_sum) return "GitHub gave no sha256 checksum for it, so it is not installed by itself";
	char target[PATH_MAX_LEN], next[PATH_MAX_LEN];
	if (own_path(target)) return "gcremote does not know which file it was started from";
	if (atomic_exchange(&busy, 1)) return "an update is already being installed";
	snprintf(next, sizeof(next), "%.*s-next.dol", (int)(strlen(target) > 4 ? strlen(target) - 4 : strlen(target)), target);
	if (!has_sum) update_note(t, 1, "Warning: GitHub gave no sha256 checksum for this file, so the download cannot be checked.\n");
	update_note(t, 0, "Downloading %s ...\n", ri->url);
	const char *err = NULL;
	mem_sink m = { memalign(32, MAX_DOL_SIZE), 0, MAX_DOL_SIZE };
	if (!m.buf) err = "out of memory";
	else if ((err = http_get(ri->url, NULL, mem_sink_fn, &m))) { snprintf(why, sizeof(why), "%s", err); err = why; }
	if (!err && has_sum) {
		u8 h[32];
		char hex[65];
		wc_Sha256Hash(m.buf, m.len, h);
		for (int i = 0; i < 32; i++) snprintf(hex + 2 * i, 3, "%02x", h[i]);
		if (strcasecmp(hex, ri->digest + 7)) err = "the download does not match GitHub's checksum, not installed";
	}
	if (!err && (err = dol_check(m.buf, m.len))) { snprintf(why, sizeof(why), "%s", err); err = why; }
	vfile vf;
	int r = 0;
	if (!err) {
		r = v_open(next, &vf, fi, 1, 0);
		for (u32 off = 0; !r && off < m.len; off += IO_SIZE) r = v_write(&vf, m.buf + off, m.len - off > IO_SIZE ? IO_SIZE : m.len - off, off);
		if (!r && v_close(&vf)) r = 1;
		if (r || v_filesize(next) != (s64)m.len) { snprintf(why, sizeof(why), "could not write %s", next); err = why; }
	}
	free(m.buf);
	char marker[2 * PATH_MAX_LEN + 4];
	int n = snprintf(marker, sizeof(marker), "%s\n%s\n", next, target);
	/* automatic mode never installs a tag twice: if that cannot be noted, nothing is installed (a build that crashes would come back every day) */
	if (!err && conf_write("update-tried", (const u8 *)ri->tag, (int)strlen(ri->tag)) && auto_mode) err = "could not write update-tried, so it is not installed by itself";
	if (!err && conf_write("update", (const u8 *)marker, n)) {
		err = "could not save the update note";
		conf_remove("update-tried");                         /* nothing was started: the tag must not stay marked as tried (automatic mode would skip it for good) */
	}
#ifdef GCREMOTE_HOST
	if (auto_mode && !err && getenv("GCREMOTE_TEST_UPDATE_PRESTART_MS")) { usleep(atoi(getenv("GCREMOTE_TEST_UPDATE_PRESTART_MS")) * 1000); unsetenv("GCREMOTE_TEST_UPDATE_PRESTART_MS"); }
#endif
	/* the download took a while: look again right before the restart (the restart cuts transfers: a deliberate FORCE install says it is meant) */
	if (!err && (auto_mode ? update_busy() : !(ef && ef->on) && (xfers_active() > 0 || saves_writing > 0))) {
		conf_remove("update");
		conf_remove("update-tried");
		v_delete(next);
		err = auto_mode ? update_busy_again : update_busy_manual;
	}
	if (!err) {
		log_info(LS_UPDATE, "%s saved as %s", ri->tag, next);
		update_note(t, 0, "Starting %s. It replaces %s once it has run for a minute.\n", ri->tag, target);
		u32 len;
		err = start_dol(next, fi, &len, ef);
	}
	atomic_store(&busy, 0);
	return err;
}

static void cmd_update(cmdctx *c)
{
	term *t = c->t;
	int install = c->argc > 1 && !strcmp(c->argv[1], "install");
	int force = 0, go = 0;                                   /* force: -f installs the same version again; go: the word "force" starts it although a transfer or save write runs */
	for (int i = 2; i < c->argc; i++) { if (!strcmp(c->argv[i], "-f")) force = 1; else if (!strcasecmp(c->argv[i], "force")) go = 1; }
	release_info ri;
	const char *err = update_check(&ri);
	if (err) { term_err(t, "update: %s\n", err); return; }
	int newer = version_cmp(ri.tag, VERSION) > 0;
	term_printf(t, "This is gcremote v%s%s (build %s). Newest release: %s%s\n", VERSION, BUILD_MARK, BUILD, ri.tag, newer ? " (newer)" : "");
	if (!install) {
		if (newer) term_puts(t, "Type: update install\n");
		return;
	}
	if (!newer && !force) { term_puts(t, "Nothing to install (update install -f installs it anyway).\n"); return; }
	char msg[200], note[120], typed[40];
	exit_force ef;
	snprintf(typed, sizeof(typed), "update install%s", force ? " -f" : "");
	if (exit_gate(c->s->peer, typed, go, 0, msg, sizeof(msg), note, sizeof(note), &ef)) { term_err(t, "update: %s\n", msg); return; }   /* the restart cuts transfers: the same rule as the other exits */
	if ((err = update_install(&ri, c->s->fi, t, 0, &ef))) term_err(t, "update: %s\n", err);
}

/* ---------- looking for updates by itself: [update] mode = off | prompt | auto ---------- */

static release_info update_ri;                 /* the release behind update_offer; written by the background thread, read by SSH sessions and the TV answer: under sess_lock */

static release_info update_ri_get(void)
{
	LWP_MutexLock(sess_lock);
	release_info ri = update_ri;
	LWP_MutexUnlock(sess_lock);
	return ri;
}

/* a save write, a transfer or command running, or one that finished less than a minute ago: an update of its own
 * accord waits. An idle connection does not count (a Windows mapped drive keeps an SMB connection for days, a shell
 * can stay logged in). For SMB that means an operation running, or one that started or ended less than a minute ago,
 * and any file open for writing (a card or save upload is held in RAM until the close). */
static int update_busy(void)
{
	u32 window = 60000, now = now_ms();
#ifdef GCREMOTE_HOST
	if (getenv("GCREMOTE_TEST_UPDATE_IDLE_MS")) window = atoi(getenv("GCREMOTE_TEST_UPDATE_IDLE_MS"));
#endif
	if (saves_writing > 0) return 1;
	if (xfers_active() > 0) return 1;                               /* a file being sent, received or copied */
	if (smb_ops > 0 || smb_write_open > 0) return 1;
	if (smb_last_op && now - smb_last_op < window) return 1;        /* an SMB open, close, read or write just now */
	for (int i = 0; i < MAX_SESSIONS; i++) if (sessions[i].active && (sessions[i].in_cmd || now - sessions[i].last_cmd < window)) return 1;
	for (int i = 0; i < MAX_SSH; i++) if (sshs[i].active && (sshs[i].in_cmd || now - sshs[i].last_cmd < window)) return 1;
	return 0;
}

static u32 update_retry_ms(void)
{
	u32 retry = 300000;
#ifdef GCREMOTE_HOST
	if (getenv("GCREMOTE_TEST_UPDATE_RETRY_MS")) retry = atoi(getenv("GCREMOTE_TEST_UPDATE_RETRY_MS"));
#endif
	return retry;
}

/* At the start of an SSH session: a newer release waits for an answer (prompt mode). */
static void update_ask(term *t)
{
	char line[LINE_MAX_LEN];
	if (!update_offer[0]) return;
	if (saves_writing) { term_printf(t, "gcremote %s is available, but a save is being written: ask again when that is done\n", update_offer); return; }
	term_printf(t, "gcremote %s is available (this is v%s%s). Install it now? [y/N]\n", update_offer, VERSION, BUILD_MARK);
	if (shell_readline(t, "", line) < 0 || (line[0] != 'y' && line[0] != 'Y')) return;
	char msg[200], note[120];
	exit_force ef;
	if (exit_gate(t->s->peer, "update install", 0, 0, msg, sizeof(msg), note, sizeof(note), &ef)) { term_err(t, "update: %s\n", msg); return; }     /* answered y while a transfer runs: refused, the offer stays */
	release_info ri = update_ri_get();
	const char *err = update_install(&ri, t->s->fi, t, 0, NULL);
	if (err) term_err(t, "update: %s\n", err);
	else update_offer[0] = 0;
}

/* Called from the background thread: the first look about a minute after the start, then every 24 hours;
 * a look that fails (no internet) is tried again in an hour. */
static void update_poll(void)
{
	static u32 next;
	static int scheduled;
	static flippyfileinfo fi ATTRIBUTE_ALIGN(32);
	if (cfg.update_mode == UPD_OFF || !network_ready) return;
	u32 now = now_ms();
	if (!scheduled) {
		u32 first = 60000;
#ifdef GCREMOTE_HOST
		if (getenv("GCREMOTE_TEST_UPDATE_MS")) first = atoi(getenv("GCREMOTE_TEST_UPDATE_MS"));
#endif
		next = now + first;
		scheduled = 1;
	}
	if (update_go && update_offer[0]) {                           /* A on the TV */
		if (saves_writing) return;                                /* waits for the write; the answer stays */
		update_go = 0;
		if (xfers_active() > 0) { log_info(LS_UPDATE, "not started, a transfer is running"); return; }       /* the TV refuses the key itself; this is a transfer that began since */
		release_info ri = update_ri_get();
		const char *err = update_install(&ri, &fi, NULL, 0, NULL);
		if (err) log_warn(LS_UPDATE, "%s", err);
		else update_offer[0] = 0;
		return;
	}
	if ((s32)(now - next) < 0) return;
	release_info ri;
	const char *err = update_check(&ri);
	if (err) {
		int norel = !strcmp(err, "no release found");
		update_checked = norel ? 2 : -1;                          /* 2: GitHub answered, there is no release (yet) */
		log_info(LS_UPDATE, "%s", update_check_line[0] ? update_check_line : "could not check (no connection)");
		next = now_ms() + 3600000;
		return;
	}
	update_checked = 1;
	snprintf(update_latest, sizeof(update_latest), "%s", ri.tag);              /* what the status page says is the newest release */
	next = now_ms() + 24 * 3600000;
	if (version_cmp(ri.tag, VERSION) <= 0) { update_offer[0] = 0; return; }
	if (cfg.update_mode == UPD_AUTO) {
		if (update_busy()) {                                      /* not while someone is connected or a save is written */
			static char told[48];
			if (strcmp(told, ri.tag)) log_info(LS_UPDATE, "%s is available, installing it when no save is being written and nobody is busy with a transfer or command", ri.tag);
			snprintf(told, sizeof(told), "%s", ri.tag);
			next = now_ms() + update_retry_ms();
			return;
		}
		char tried[48] = "";
		int terr, tn = conf_read_ex("update-tried", (u8 *)tried, sizeof(tried) - 1, &terr);
		if (tn < 0 && terr != CONF_MISSING) {                    /* an I/O error or a locked bus is not "never tried" */
			log_warn(LS_UPDATE, "could not read update-tried, not installing %s by itself (trying again later)", ri.tag);
			next = now_ms() + 3600000;
			return;
		}
		if (tn > 0) tried[tn] = 0;
		else tried[0] = 0;
		if (!strcmp(tried, ri.tag)) {                             /* a build that crashes must not be installed again and again */
			static char told[48];
			if (strcmp(told, ri.tag)) log_info(LS_UPDATE, "%s was installed before, not again by itself (the update command does it by hand)", ri.tag);
			snprintf(told, sizeof(told), "%s", ri.tag);
			return;
		}
		if (strncmp(ri.digest, "sha256:", 7) || strlen(ri.digest + 7) != 64) {
			log_warn(LS_UPDATE, "%s has no sha256 checksum on GitHub, not installed by itself (the update command does it by hand)", ri.tag);
			return;
		}
		log_info(LS_UPDATE, "%s is available (this is v%s%s), installing it", ri.tag, VERSION, BUILD_MARK);
		if ((err = update_install(&ri, &fi, NULL, 1, NULL))) {
			(err == update_busy_again ? log_info : log_warn)(LS_UPDATE, "%s", err);
			if (err == update_busy_again) next = now_ms() + update_retry_ms();
		}
		return;
	}
	LWP_MutexLock(sess_lock);
	update_ri = ri;
	LWP_MutexUnlock(sess_lock);
	if (strcmp(update_offer, ri.tag)) log_info(LS_UPDATE, "%s is available (this is v%s%s)", ri.tag, VERSION, BUILD_MARK);
	snprintf(update_offer, sizeof(update_offer), "%s", ri.tag);
}

/* A build started by update copies itself over the old file once it has run properly */
static char update_target[PATH_MAX_LEN];

static void update_startup(void)
{
	char text[2 * PATH_MAX_LEN + 4], me[PATH_MAX_LEN];
	int n = conf_read("update", (u8 *)text, sizeof(text) - 1);
	if (n <= 0) return;
	text[n] = 0;
	char *nl = strchr(text, '\n');
	if (!nl) return;
	*nl = 0;
	char *target = nl + 1;
	target[strcspn(target, "\n")] = 0;
	if (!own_path(me) && !strcmp(me, text) && target[0]) snprintf(update_target, sizeof(update_target), "%s", target);
	else { conf_remove("update"); log_warn(LS_UPDATE, "the new build was not started, the old one stays"); }
}

/* does the file image hold the word (the check that a file is gcremote: every build has its own name in it) */
static int image_has(const u8 *img, u32 len, const char *word)
{
	size_t n = strlen(word);
	for (u32 i = 0; i + n <= len; i++) if (img[i] == (u8)word[0] && !memcmp(img + i, word, n)) return 1;
	return 0;
}

/* does the file at path hold exactly img: read back in pieces and hashed as it comes, so no second copy is kept in memory */
static int file_sha256_same(const char *path, const u8 *img, u32 len)
{
	static flippyfileinfo fi ATTRIBUTE_ALIGN(32);
	vfile vf;
	if (v_open(path, &vf, &fi, 0, 0)) return 0;
	u8 *buf = memalign(32, IO_SIZE);
	wc_Sha256 sha;
	int ok = buf && vf.size == len && wc_InitSha256(&sha) == 0;
	for (u32 off = 0; ok && off < len; off += IO_SIZE) {
		u32 n = len - off > IO_SIZE ? IO_SIZE : len - off;
		ok = !v_read(&vf, buf, n, off) && wc_Sha256Update(&sha, buf, n) == 0;
	}
	v_close(&vf);
	free(buf);
	u8 ha[32], hb[32];
	if (!ok || wc_Sha256Final(&sha, hb)) return 0;
	wc_Sha256Hash(img, len, ha);
	return !memcmp(ha, hb, sizeof(ha));
}

/* The build that update started copies itself over the old file once it has run for a minute. The old file stays until a
 * complete copy next to it was read back and has the same sha256; then the two renames: old to .old, new to its name (a
 * power cut between them leaves both files, and gcremote-next.dol still runs). The renames count as a save write, so START
 * waits for them (a hold still leaves at once). At most one image (about 2 MiB) is kept in memory at a time. */
static void update_tick(void)
{
	u32 wait = 60000;
#ifdef GCREMOTE_HOST
	if (getenv("GCREMOTE_TEST_PROMOTE_MS")) wait = atoi(getenv("GCREMOTE_TEST_PROMOTE_MS"));
#endif
	if (!update_target[0] || !network_ready || now_ms() < wait) return;
	char me[PATH_MAX_LEN], part[PATH_MAX_LEN], keep[PATH_MAX_LEN];       /* split_path copies a path into PATH_MAX_LEN */
	u32 len = 0, olen = 0;
	u8 *img = NULL, *old = NULL;
	const char *err = NULL;
	static flippyfileinfo fi ATTRIBUTE_ALIGN(32);
	vfile vf;
	part[0] = 0;
	if (own_path(me)) err = "gcremote does not know which file it started from";
	else if (snprintf(part, sizeof(part), "%s.new", update_target) >= (int)sizeof(part) || snprintf(keep, sizeof(keep), "%s.old", update_target) >= (int)sizeof(keep)) { part[0] = 0; err = "the name is too long"; }
	else if (v_exists(update_target)) {           /* the file that is replaced must be gcremote: one that cannot be read is not replaced */
		if (!(old = web_slurp(update_target, MAX_DOL_SIZE, &olen)) || v_filesize(update_target) != (s64)olen) err = "the old file cannot be read";
		else if (dol_check(old, olen) || !image_has(old, olen, "gcremote")) err = "it is not a gcremote build";
		free(old);
		old = NULL;
	}
	if (!err && (!(img = web_slurp(me, MAX_DOL_SIZE, &len)) || dol_check(img, len))) err = "its own file cannot be read";
	if (!err) {
		if (v_exists(part)) v_delete(part);
		int r = v_open(part, &vf, &fi, 1, 0);
		for (u32 off = 0; !r && off < len; off += IO_SIZE) r = v_write(&vf, img + off, len - off > IO_SIZE ? IO_SIZE : len - off, off);
		if (!r && v_close(&vf)) r = 1;
		if (r) err = "the new copy could not be written";
		else if (!file_sha256_same(part, img, len)) err = "the new copy did not read back right";
	}
	free(img);
	img = NULL;
	int counted = 0;
	if (!err) {                                    /* START waits for the two renames */
		atomic_fetch_add(&saves_writing, 1);
		counted = 1;
		if (pending_action) err = "gcremote is stopping";
	}
	if (!err) {
		int had = v_exists(update_target);
		if (had && v_exists(keep)) v_delete(keep);
		if (had && path_rename_same_dev(update_target, keep)) err = "the old file could not be moved aside";
		else if (path_rename_same_dev(part, update_target)) {
			if (had) path_rename_same_dev(keep, update_target);       /* the old one back */
			err = "the new file could not take the name";
		} else if (v_filesize(update_target) != (s64)len) err = "the new file has the wrong size";
		else if (had) v_delete(keep);
	}
	if (counted) atomic_fetch_sub(&saves_writing, 1);
	if (err && part[0] && v_exists(part)) v_delete(part);
	if (!err) { conf_remove("update"); log_info(LS_UPDATE, "installed %s", update_target); }
	else log_err(LS_UPDATE, "could not replace %s: %s, try again later", update_target, err);
	update_target[0] = 0;
}
