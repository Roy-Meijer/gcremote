/*
 * smb_impl.h - SMB2/3 file server (libsmb2 server mode), included into main.c.
 * One share, \\<name>\gamecube, with the cards as folders. Windows needs a signed, password
 * login: any user name, the passwd password or "gamecube" when none is set.
 */

#include <smb2/smb2.h>
#include <smb2/libsmb2.h>
#include <smb2/libsmb2-raw.h>
#include <smb2/smb2-errors.h>
#include <smb2/smb2-ioctl.h>

#ifdef GCREMOTE_HOST
#define SMB_PORT       (HOST_CTRL_PORT + 3)
#else
#define SMB_PORT       445
#endif
#define SMB_MAX_OPEN   64
#ifndef SMB_QUIET_MS
#define SMB_QUIET_MS   60000     /* a full house gives up a client this long silent */
#endif
#define SMB_IO_MAX     (256 * 1024)
/* Accept Windows' standard CopyChunk limits. */
#define SMB_COPY_CHUNKS 256u
#define SMB_COPY_CHUNK  (1u << 20)
#define SMB_COPY_BYTES  (16u << 20)
#define SMB_DATA_READ   (SMB2_FILE_READ_DATA | SMB2_GENERIC_READ | SMB2_GENERIC_ALL | SMB2_MAXIMUM_ALLOWED)
#define SMB_DATA_WRITE  (SMB2_FILE_WRITE_DATA | SMB2_GENERIC_WRITE | SMB2_GENERIC_ALL | SMB2_MAXIMUM_ALLOWED)
enum { SMB_SUPERSEDED, SMB_OPENED, SMB_CREATED, SMB_OVERWRITTEN };   /* create actions */

typedef struct {
	int used;
	u16 gen;
	struct smb2_context *ctx;
	char path[PATH_MAX_LEN];
	int isdir;
	int want_write;           /* opened with write access */
	u32 access;
	u64 session_id, copy_key;
	u32 copy_media;
	int copy_dev;
	int copy_logged;
	int made;                 /* its CREATE made the file or emptied it: a dropped connection deletes what arrived */
	int eof_set;              /* the client announced the final size (END_OF_FILE, as Windows and macOS do before the data): eof_to */
	u64 eof_to, got;          /* the announced size; the end of the furthest write that arrived. got >= eof_to means all data is there */
	int staged;               /* 1 the target of a disc to FlippyDrive copy, 2 a write kept on an SD card while the disc is read (stage_impl.h): its close starts the move */
	u64 split_read;           /* staged copy in order (smb_copy_split): the disc is on the SD card up to here */
	int split_move, split_xf; /* its move to the FlippyDrive, begun in the copy's requests: the slot + 1 (0 none), its transfer */
	int split_done;           /* that move is over: the file is on the FlippyDrive */
	int split_off;            /* a request came out of order: the rest of the copy goes the plain way */
	u64 copy_save_key;       /* buffered save imports must receive the whole file, in order */
	u32 copy_save_size;
	int mode;                 /* 0 closed, 1 reading, 2 writing */
	int xfer;                 /* its slot in the transfer table while mode is not 0 */
	vfile vf;
	flippyfileinfo *fi;
	u64 size;
	int delete_on_close;
	dirlist dl;               /* directory listing, taken on the first query */
	int dl_loaded, dl_pos;
	char pattern[128];
	time_t mtime;
	aio_req ra;               /* read-ahead: the block after the last read, read while that one is sent */
	u8 *ra_buf;
	u32 ra_off, ra_len;
	int ra_pending;
	int pipe;                 /* the srvsvc pipe: share lists for Explorer */
	u8 *pout;                 /* its answer, waiting to be read */
	int poutlen;
} smb_open;

static struct smb2_server smb_srv;
static smb_open smb_files[SMB_MAX_OPEN];
static session smb_sess;                 /* buffers for moves and copies across cards */
static void *smb_scratch;                /* last reply buffer: libsmb2 does not free it */
static atomic_int smb_running;
#define SMB_MAX_CLIENTS 4
static struct smb2_context *smb_ctx[SMB_MAX_CLIENTS];  /* accepted clients, until destroyed */
static u32 smb_seen[SMB_MAX_CLIENTS];                  /* when each last sent something */
static int smb_logged_in[SMB_MAX_CLIENTS];
static u8 smb_copy_seen[SMB_MAX_CLIENTS];
static u8 smb_copy_failed[SMB_MAX_CLIENTS];
static u8 smb_copy_limits_seen[SMB_MAX_CLIENTS];
static u64 smb_copy_serial;

/* libsmb2 only exposes raw CopyChunk requests in passthrough mode. Scope that mode to decoding IOCTLs:
 * the rest of the server needs libsmb2's normal decoding (e.g. for rename and directory queries). */
int __real_smb2_process_ioctl_request_variable(struct smb2_context *ctx, struct smb2_pdu *pdu);
int __wrap_smb2_process_ioctl_request_variable(struct smb2_context *ctx, struct smb2_pdu *pdu)
{
	int old;
	smb2_get_passthrough(ctx, &old);
	smb2_set_passthrough(ctx, 1);
	int r = __real_smb2_process_ioctl_request_variable(ctx, pdu);
	smb2_set_passthrough(ctx, old);
	return r;
}

static int smb_client_slot(const struct smb2_context *ctx)
{
	for (int i = 0; ctx && i < SMB_MAX_CLIENTS; i++) if (smb_ctx[i] == ctx) return i;
	return -1;
}

/* a log line of an SMB client: its number is its slot in smb_ctx[] plus one (a line before the client has a slot stays a system line) */
static void log_smb(const struct smb2_context *ctx, const char *fmt, ...)
{
	int i = smb_client_slot(ctx);
	int client = i < 0 ? TV_CL_NONE : tv_client_byte(TV_PROTO_SMB, i + 1);
	va_list ap;
	va_start(ap, fmt);
	say_level(TV_LV_INFO, client, LS_SMB, fmt, ap);         /* user and workstation names come from the client: plain, whatever words they hold */
	va_end(ap);
}

#ifndef GCREMOTE_HOST
/* libogc2's TCP_NODELAY dereferences the PCB even if an accepted client
 * disconnected while queued. Leave accepted sockets at their default TCP settings. */
int __wrap_smb2_accept_connection_async(int fd, int timeout_ms, smb2_accepted_cb cb, void *arg)
{
	if (fd < 0 || fd >= FD_SETSIZE) return -EINVAL;
	fd_set rx;
	FD_ZERO(&rx);
	FD_SET(fd, &rx);
	struct timeval timeout = { timeout_ms / 1000, (timeout_ms % 1000) * 1000 };
	int r = net_select(fd + 1, &rx, NULL, NULL, timeout_ms < 0 ? NULL : &timeout);
	if (r <= 0) return r == -EINTR ? 0 : r;
	struct sockaddr_in peer;
	socklen_t len = sizeof(peer);
	int client = net_accept(fd, (struct sockaddr *)&peer, &len);
	if (client < 0) {
		if (client == -EMFILE || client == -ENFILE || client == -ENOBUFS || client == -ENOMEM ||
		    client == -ECONNABORTED || client == -EINTR || client == -EAGAIN || client == -EWOULDBLOCK)
			return 0;
		return client;
	}
	r = client >= FD_SETSIZE ? -EMFILE : net_fcntl(client, F_SETFL, O_NONBLOCK);
	if (r < 0) {
		log_err(LS_SMB, "could not set up incoming connection: %s", strerror(-r));
		net_close(client);
		return 0;
	}
	r = cb(client, arg);
	if (r) net_close(client);
	return r;
}

int gethostname(char *name, size_t len)           /* libsmb2 links to it; libogc has none */
{
	snprintf(name, len, "%s", host_name);
	return 0;
}
#endif

static const char *smb_password(void) { return ssh_password[0] ? ssh_password : SMB_DEFAULT_PW; }

static int smb_fail(struct smb2_context *smb2, int cmd, uint32_t status)
{
	struct smb2_error_reply err;
	memset(&err, 0, sizeof(err));
	struct smb2_pdu *pdu = smb2_cmd_error_reply_async(smb2, &err, cmd, status, NULL, NULL);
	if (!pdu) return -1;
	smb2_set_pdu_message_id(smb2, pdu, smb2_get_last_request_message_id(smb2));
	smb2_queue_pdu(smb2, pdu);
	return 1;
}

/* Interim answers (STATUS_PENDING, MS-SMB2 3.3.4.2): a request that waits for a cartridge, the disc or a long copy
 * gets one after SMB_PENDING_MS, so the client knows it is being worked on and keeps waiting (Windows gives up on a
 * connection whose request has no answer for about 60 s). The handlers run on the one SMB thread and block there,
 * so the slow waits call smb_wait_tick (main.c) and it sends the answer from that same thread. libsmb2 keeps the
 * request on its wait queue and marks the final answer async (smb2_correlate_reply). Not for a request inside a
 * compound. libsmb2's own writer is used to send it at once: it is not in the public header, but exported. */
#ifndef SMB_PENDING_MS
#define SMB_PENDING_MS 1000
#endif
int smb2_write_to_socket(struct smb2_context *smb2);
static struct {
	int on, sent;
	struct smb2_context *ctx;
	u64 mid;
	int cmd;
	u32 t0, flushed;
	lwp_t th;
} smb_wait;

static void smb_wait_begin(struct smb2_context *ctx, int cmd)
{
	smb_wait.on = 0;
	if (smb2_pdu_is_compound(ctx)) return;
	smb_wait.ctx = ctx;
	smb_wait.mid = smb2_get_last_request_message_id(ctx);
	smb_wait.cmd = cmd;
	smb_wait.t0 = now_ms();
	smb_wait.sent = 0;
	smb_wait.th = LWP_GetSelf();
	smb_wait.on = 1;
}

static void smb_wait_end(void) { smb_wait.on = 0; }

static void smb_wait_tick(void)
{
	if (!smb_wait.on || LWP_GetSelf() != smb_wait.th) return;
	u32 now = now_ms();
	if (!smb_wait.sent) {
		if (now - smb_wait.t0 < SMB_PENDING_MS) return;
		smb_wait.sent = 1;
		struct smb2_error_reply err;
		memset(&err, 0, sizeof(err));
		struct smb2_pdu *pdu = smb2_cmd_error_reply_async(smb_wait.ctx, &err, smb_wait.cmd, SMB2_STATUS_PENDING, NULL, NULL);
		if (!pdu) { smb_wait.on = 0; return; }
		smb2_set_pdu_message_id(smb_wait.ctx, pdu, smb_wait.mid);
		smb2_queue_pdu(smb_wait.ctx, pdu);
	} else if (now - smb_wait.flushed < 100) return;
	smb_wait.flushed = now;
	if (smb2_write_to_socket(smb_wait.ctx) < 0) smb_wait.on = 0;   /* written again at the next tick until the socket took it; a broken connection is found by the server loop */
}

static uint32_t smb_status(int r)
{
	switch (r) {
	case FLIPPY_RESULT_NO_FILE: return SMB2_STATUS_OBJECT_NAME_NOT_FOUND;
	case FLIPPY_RESULT_NO_PATH: return SMB2_STATUS_OBJECT_PATH_NOT_FOUND;
	case FLIPPY_RESULT_EXIST: return SMB2_STATUS_OBJECT_NAME_COLLISION;
	case FLIPPY_RESULT_INVALID_NAME: return SMB2_STATUS_OBJECT_NAME_INVALID;
	case FLIPPY_RESULT_INVALID_PARAMETER: return SMB2_STATUS_INVALID_PARAMETER;
	case FLIPPY_RESULT_NOT_ENOUGH_CORE: return SMB2_STATUS_INSUFFICIENT_RESOURCES;
	case FLIPPY_RESULT_TOO_MANY_OPEN_FILES: return SMB2_STATUS_TOO_MANY_OPENED_FILES;
	case FLIPPY_RESULT_LOCKED: return SMB2_STATUS_SHARING_VIOLATION;
	case FLIPPY_RESULT_WRITE_PROTECTED: return SMB2_STATUS_MEDIA_WRITE_PROTECTED;
	case FLIPPY_RESULT_DENIED: case MC_RESULT_NO_BACKUP: return SMB2_STATUS_ACCESS_DENIED;
	case GBA_RESULT_BUSY: case GBA_RESULT_INUSE: return SMB2_STATUS_SHARING_VIOLATION;
	case GBA_RESULT_SIZE: return SMB2_STATUS_INVALID_PARAMETER;
	case GBA_RESULT_TYPE: return SMB2_STATUS_MEDIA_WRITE_PROTECTED;
	case GBA_RESULT_LINK: case GBA_RESULT_VERIFY: case GBA_RESULT_WRITE: case GBA_RESULT_HALF: case GBA_RESULT_HALF_LOST:
	case GBA_RESULT_STAGE: return SMB2_STATUS_IO_DEVICE_ERROR;
	case SAVE_RESULT_STOPPING: return SMB2_STATUS_SHARING_VIOLATION;
	}
	if (r >= 100) {
		switch (r - 100) {
		case ENOENT: return SMB2_STATUS_OBJECT_NAME_NOT_FOUND;
		case EEXIST: return SMB2_STATUS_OBJECT_NAME_COLLISION;
		case ENOTEMPTY: return SMB2_STATUS_DIRECTORY_NOT_EMPTY;
		case ENOSPC: return SMB2_STATUS_DISK_FULL;
		case EROFS: return SMB2_STATUS_MEDIA_WRITE_PROTECTED;
		case EACCES: case EPERM: return SMB2_STATUS_ACCESS_DENIED;
		}
	}
	return SMB2_STATUS_UNEXPECTED_IO_ERROR;
}

/* "Games\Zelda.iso" -> "/Games/Zelda.iso"; 0 when the name is usable */
static int smb_path(const char *name, char *out)
{
	int o = 0;
	out[o++] = '/';
	for (const char *p = name ? name : ""; *p; p++) {
		char c = *p == '\\' ? '/' : *p;
		if (c == ':' || o >= PATH_MAX_LEN - 1) return -1;          /* no alternate data streams */
		if (c == '/' && out[o - 1] == '/') continue;
		out[o++] = c;
	}
	if (o > 1 && out[o - 1] == '/') o--;
	out[o] = 0;
	for (const char *p = out; (p = strstr(p, "/..")); p += 3) if (p[3] == '/' || !p[3]) return -1;
	return 0;
}

static void smb_dc_forget(void);
static int smb_copy_dev(const smb_open *h, int *save);
static smb_open *smb_last;               /* the file id 0xFF.. in a compound request means this one */

/* a handle belongs to the session that opened it: a connection can carry several (one per logon session on the client) */
static smb_open *smb_handle(struct smb2_context *smb2, const smb2_file_id id)
{
	static const u8 related[SMB2_FD_SIZE] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
	u64 sid = 0;
	smb2_get_session_id(smb2, &sid);
	if (!memcmp(id, related, SMB2_FD_SIZE)) return smb_last && smb_last->used && smb_last->ctx == smb2 && smb_last->session_id == sid ? smb_last : NULL;
	u32 slot, gen;
	memcpy(&slot, id, 4);
	memcpy(&gen, id + 4, 4);
	if (slot >= SMB_MAX_OPEN || !smb_files[slot].used || smb_files[slot].ctx != smb2 || smb_files[slot].gen != gen || smb_files[slot].session_id != sid) return NULL;
	return &smb_files[slot];
}

static void smb_file_id(const smb_open *h, smb2_file_id id)
{
	u32 slot = h - smb_files, gen = h->gen;
	memset(id, 0, SMB2_FD_SIZE);
	memcpy(id, &slot, 4);
	memcpy(id + 4, &gen, 4);
}

/* closes the card file behind a handle; the result of a memory card import shows here */
#define SMB_RA_MAX 6                          /* every read ahead holds one of libogc2's 64 semaphores, which the network stack shares */
static atomic_int smb_ra_active;
static void smb_ra_drop(smb_open *h)
{
	if (h->ra_pending) { aio_finish(&h->ra); atomic_fetch_sub(&smb_ra_active, 1); }
	h->ra_pending = 0;
	free(h->ra_buf);
	h->ra_buf = NULL;
}

static int smb_save_buffer(const vfile *vf)
{
	int kind = devices[vf->dev].kind;
	return buffered_card_upload(vf) || kind == DEV_MEMCARD || kind == DEV_GBA;
}

static int smb_io_close(smb_open *h, int commit_cart)
{
	int r = 0;
	smb_ra_drop(h);
	if (h->copy_save_key && h->vf.size != h->copy_save_size) h->vf.virtual_failed = 1;
	if (h->mode == 2 && devices[h->vf.dev].kind == DEV_GBA) {
		if (!commit_cart) h->vf.virtual_failed = 1;
		h->vf.stage_cart_save = commit_cart && cfg.save_backup;
	}
	if (h->mode) { r = v_close(&h->vf); xfer_end(h->xfer); }
	if (h->mode == 2) atomic_fetch_sub(&smb_write_open, 1);
	h->mode = 0;
	h->copy_key = 0;
	h->copy_save_key = 0;
	return r;
}

static int smb_io_open(smb_open *h, int write, int truncate)
{
	if (h->mode == (write ? 2 : 1)) return 0;
	if (h->mode) smb_io_close(h, 0);
	if (!h->fi && !(h->fi = memalign(32, sizeof(flippyfileinfo)))) return FLIPPY_RESULT_NOT_ENOUGH_CORE;
	int append = write && !truncate;
	if (append && smb_copy_dev(h, NULL) == GBA_DEV) append = 0;     /* cartridge writes stage a complete save */
	int r = write ? v_open_staging(h->path, &h->vf, h->fi, append) : v_open(h->path, &h->vf, h->fi, 0, 0);
	if (r) return r;
	if (h->vf.staged && !h->staged) { h->staged = 2; stage_join(h->path); }   /* a write to the FlippyDrive kept on an SD card while the disc is read */
	if (write) h->copy_key = 0;
	h->mode = write ? 2 : 1;
	h->xfer = xfer_begin();                                   /* a file open for reading or writing; the srvsvc pipe and folders never get here */
	if (write) atomic_fetch_add(&smb_write_open, 1);
	if (!write || truncate) h->size = h->vf.size;
	return 0;
}

static int smb_split_end(smb_open *h, int result);

static int smb_release(smb_open *h, int abort)
{
	if (h->split_move) {                  /* closed before the copy's last answer: the client gave up on it (Explorer's Cancel) */
		log_info(LS_SMB, LV_COPY " to %s broken off before it was done", h->path);
		smb_split_end(h, COPY_RESULT_GONE);   /* the half file on the FlippyDrive goes with it */
		h->made = h->delete_on_close = 0;
	}
	int cart = h->mode == 2 && devices[h->vf.dev].kind == DEV_GBA;
	int virtual = h->mode == 2 && (buffered_card_upload(&h->vf) || h->copy_save_key || cart);
	int dolphin_delete = h->delete_on_close && v_dolphin_save(h->path);
	if (cart && h->size != h->vf.size) h->vf.virtual_failed = 1;
	if ((virtual || whole_save_upload(&h->vf)) && h->mode == 2 && abort) h->vf.virtual_failed = 1;   /* a memory card save too */
	if (h->mode == 2 && h->vf.dolphin_upload && h->size != h->vf.size) h->vf.virtual_failed = 1;
	int r = smb_io_close(h, !abort);
	if (h->staged && stage_end(h->path, !abort && !h->delete_on_close && !r, 0)) smb_dc_forget();   /* the background thread moves it to the FlippyDrive */
	if (virtual) smb_dc_forget();
	if (r > 0 && (virtual || devices[h->vf.dev].kind == DEV_MEMCARD)) log_info(LS_SMB, "%s not imported: %s", h->path, upload_reason(r));
	int complete = h->eof_set && h->got >= h->eof_to;           /* all announced data arrived, only the CLOSE is missing: the file stays */
	if (abort && h->made && !complete && !h->isdir && !h->delete_on_close && h->staged != 2 && !virtual && leftover_deletable(h->path)) {
		int d = leftover_delete(h->path, (s64)h->size);       /* the connection dropped before the client closed it */
		char sz[24];
		if (d == FLIPPY_RESULT_LOCKED) log_info(LS_SMB, "%s %s broken off after %s, deleted when the FlippyDrive is free", LV_UPLOAD, h->path, fmt_size(sz, h->size));
		else if (d) log_info(LS_SMB, "%s %s broken off after %s, could not delete it: %s", LV_UPLOAD, h->path, fmt_size(sz, h->size), reason_text(d));
		else log_info(LS_SMB, "%s %s broken off after %s, deleted", LV_UPLOAD, h->path, fmt_size(sz, h->size));
	}
	if (h->delete_on_close && h->staged == 2) log_info(LS_SMB, LV_DELETE " %s", h->path);   /* only the temp file was there (stage_end dropped it) */
	else if (h->delete_on_close && (!dolphin_delete || (!abort && !r))) {
		smb_dc_forget();
		int d = v_delete(h->path);
		if (d) log_info(LS_SMB, LV_DELETE " %s failed: %s", h->path, reason_text(d));
		else log_info(LS_SMB, LV_DELETE " %s", h->path);
		if (dolphin_delete) { r = d; virtual = 1; }
	}
	free(h->fi);
	free(h->dl.e);
	free(h->pout);
	u16 gen = h->gen;
	memset(h, 0, sizeof(*h));
	h->gen = gen;                                /* a stale file id never matches a new handle */
	return virtual ? r : 0;
}

static time_t smb_day(int y, int m, int d)
{
	y -= m <= 2;
	int era = (y >= 0 ? y : y - 399) / 400;
	int yoe = y - era * 400, mp = (m + 9) % 12;
	int doy = (153 * mp + 2) / 5 + d - 1, doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
	return ((time_t)era * 146097 + doe - 719468) * 86400 + 12 * 3600;
}

static u32 smb_attrs(const char *name, int isdir)
{
	const char *b = strrchr(name, '/');
	b = b ? b + 1 : name;
	int hidden = b[0] == '.' && strcmp(b, ".") && strcmp(b, "..");
	return (isdir ? SMB2_FILE_ATTRIBUTE_DIRECTORY : SMB2_FILE_ATTRIBUTE_ARCHIVE) | (hidden ? SMB2_FILE_ATTRIBUTE_HIDDEN : 0);
}

/* A file's date, from its folder's listing (the FlippyDrive has no stat). The last listing is
 * kept two seconds: Explorer asks for many files of one folder in a row. */
static struct { char dir[PATH_MAX_LEN]; dirlist dl; u32 when; } smb_dc;

static void smb_dc_forget(void) { smb_dc.when = 0; smb_dc.dir[0] = 0; }

static time_t smb_mtime(const char *path)
{
	char dir[PATH_MAX_LEN];
	snprintf(dir, sizeof(dir), "%s", path);
	char *sl = strrchr(dir, '/');
	if (!sl || sl == dir) return smb_day(2026, 1, 1);          /* the share root and the cards themselves */
	*sl = 0;
	const char *name = sl + 1;
	if (strcmp(smb_dc.dir, dir) || !smb_dc.when || now_ms() - smb_dc.when > 2000) {
		free(smb_dc.dl.e);
		memset(&smb_dc.dl, 0, sizeof(smb_dc.dl));
		smb_dc_forget();
		if (v_listdir(dir, &smb_dc.dl)) return time(NULL);
		snprintf(smb_dc.dir, sizeof(smb_dc.dir), "%s", dir);
		smb_dc.when = now_ms() ? now_ms() : 1;
	}
	for (int i = 0; i < smb_dc.dl.n; i++)
		if (!strcasecmp(smb_dc.dl.e[i].name, name)) return smb_day(smb_dc.dl.e[i].year, smb_dc.dl.e[i].mon, smb_dc.dl.e[i].day);
	return time(NULL);
}

/* ---------- session ---------- */

static int smb_authorize(struct smb2_server *srv, struct smb2_context *smb2, const char *user, const char *domain, const char *ws)
{
	srv->allow_anonymous = !ssh_password[0] && cfg.smb_guest;    /* guests only while no password is set */
	smb2_set_password(smb2, smb_password());
	return 0;
}

static int smb_established(struct smb2_server *srv, struct smb2_context *smb2)
{
	int i = smb_client_slot(smb2);
	if (i >= 0 && !smb_logged_in[i]) {
		const char *user = smb2_get_user(smb2), *ws = smb2_get_workstation(smb2);
		log_smb(smb2, "client %d connected as %s%s%s", i + 1, user && *user ? user : "(guest)", ws && *ws ? " from " : "", ws ? ws : "");
		smb_logged_in[i] = 1;
	}
	return 0;
}

/* True when the share part of \\host\share (UTF-16) is `name`, ignoring case. */
static int smb_share_is(const u16 *path, int n, const char *name)
{
	int s = n;
	while (s > 0 && path[s - 1] != '\\' && path[s - 1] != '/') s--;
	int len = (int)strlen(name);
	if (n - s != len) return 0;
	for (int i = 0; i < len; i++) if (path[s + i] > 0x7f || tolower((int)path[s + i]) != tolower((unsigned char)name[i])) return 0;
	return 1;
}

static int smb_tree_connect(struct smb2_server *srv, struct smb2_context *smb2, struct smb2_tree_connect_request *req, struct smb2_tree_connect_reply *rep)
{
	int n = req->path_length / 2;
	int ipc = smb_share_is(req->path, n, "IPC$");
	/* "gamecube" is the only share name; any other name is refused. */
	if (!ipc && !smb_share_is(req->path, n, "gamecube")) {
		log_smb(smb2, "refused share name (only \\gamecube\\gamecube exists)");
		return -1;
	}
	rep->share_type = ipc ? SMB2_SHARE_TYPE_PIPE : SMB2_SHARE_TYPE_DISK;
	rep->maximal_access = ipc ? 0x1f00a9 : 0x1f01ff;
	return 0;
}

static void smb_drop_client(int i)
{
	if (!smb_ctx[i]) return;
	if (smb_logged_in[i]) log_smb(smb_ctx[i], "client %d disconnected", i + 1);
	smb_logged_in[i] = 0;
	smb_copy_seen[i] = smb_copy_failed[i] = smb_copy_limits_seen[i] = 0;
	smb_ctx[i] = NULL;
	smb_conns--;
}

static int smb_destroyed(struct smb2_server *srv, struct smb2_context *smb2)
{
	for (int i = 0; i < SMB_MAX_OPEN; i++) if (smb_files[i].used && smb_files[i].ctx == smb2) smb_release(&smb_files[i], 1);
	int i = smb_client_slot(smb2);
	if (i >= 0) smb_drop_client(i);
	return 0;
}

static int smb_ok(struct smb2_server *srv, struct smb2_context *smb2) { return 0; }

/* a LOGOFF, or the end of a session to make room for another on the same connection: its files close, the other sessions' stay */
static int smb_logoff(struct smb2_server *srv, struct smb2_context *smb2)
{
	u64 sid = 0;
	smb2_get_session_id(smb2, &sid);
	for (int i = 0; i < SMB_MAX_OPEN; i++) if (smb_files[i].used && smb_files[i].ctx == smb2 && smb_files[i].session_id == sid) smb_release(&smb_files[i], 1);
	return 0;
}
static int smb_tree_disconnect(struct smb2_server *srv, struct smb2_context *smb2, const uint32_t tree_id) { return 0; }

/* ---------- srvsvc: the list of shares (DCE/RPC over the pipe) ---------- */

static const u8 rpc_ndr[20] = { 0x04, 0x5d, 0x88, 0x8a, 0xeb, 0x1c, 0xc9, 0x11, 0x9f, 0xe8, 0x08, 0x00, 0x2b, 0x10, 0x48, 0x60, 2, 0, 0, 0 };
static const u8 rpc_srvsvc[16] = { 0xc8, 0x4f, 0x32, 0x4b, 0x70, 0x16, 0xd3, 0x01, 0x12, 0x78, 0x5a, 0x47, 0xbf, 0x6e, 0xe1, 0x88 };

static void put_le16(u8 *p, u32 v) { p[0] = v; p[1] = v >> 8; }
static void put_le32(u8 *p, u32 v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }
static u32 get_le16(const u8 *p) { return p[0] | p[1] << 8; }

/* a conformant varying UTF-16 string, padded to 4 bytes */
static int rpc_wstr(u8 *o, const char *s)
{
	int n = strlen(s) + 1, k = 12;
	put_le32(o, n); put_le32(o + 4, 0); put_le32(o + 8, n);
	for (int i = 0; i < n; i++, k += 2) put_le16(o + k, (u8)s[i]);
	while (k % 4) o[k++] = 0;
	return k;
}

static const struct { const char *name, *remark; u32 type; } rpc_shares[] = {
	{ "gamecube", "GameCube", 0 }, { "IPC$", "IPC", 0x80000003 },
};
#define RPC_NSHARES 2

/* SHARE_INFO_0, _1 or _2 for every share (or one), with the deferred strings after the array */
static int rpc_share_info(u8 *o, int level, int only)
{
	int k = 0, first = only < 0 ? 0 : only, last = only < 0 ? RPC_NSHARES : only + 1;
	for (int i = first; i < last; i++) {
		put_le32(o + k, 0x20008 + i * 16); k += 4;
		if (level >= 1) { put_le32(o + k, rpc_shares[i].type); put_le32(o + k + 4, 0x2000C + i * 16); k += 8; }
		if (level == 2) {
			put_le32(o + k, 0); put_le32(o + k + 4, 0xFFFFFFFF); put_le32(o + k + 8, 0);   /* permissions, max and current users */
			put_le32(o + k + 12, 0x20010 + i * 16); put_le32(o + k + 16, 0); k += 20;     /* path, no password */
		}
	}
	for (int i = first; i < last; i++) {
		k += rpc_wstr(o + k, rpc_shares[i].name);
		if (level >= 1) k += rpc_wstr(o + k, rpc_shares[i].remark);
		if (level == 2) k += rpc_wstr(o + k, i ? "" : "C:\\");
	}
	return k;
}

/* skips an optional server name: unique pointer + string */
static int rpc_skip_name(const u8 *s, int n, int k, int unique)
{
	if (unique) {
		if (k + 4 > n) return -1;
		u32 ref = s[k] | s[k + 1] << 8 | s[k + 2] << 16 | (u32)s[k + 3] << 24;
		k += 4;
		if (!ref) return k;
	}
	if (k + 12 > n) return -1;
	u32 actual = s[k + 8] | s[k + 9] << 8 | s[k + 10] << 16 | (u32)s[k + 11] << 24;
	k += 12 + actual * 2;
	return (k + 3) & ~3;
}

/* answers one DCE/RPC PDU; the length of the answer, 0 for none */
static int rpc_answer(const u8 *in, int n, u8 *out)
{
	if (n < 16 || in[0] != 5 || !(in[4] & 0x10)) return 0;           /* version 5, little endian only */
	int type = in[2];
	memset(out, 0, 24);
	out[0] = 5; out[2] = type == 11 ? 12 : 2; out[3] = 3; out[4] = 0x10;
	memcpy(out + 12, in + 12, 4);                                       /* call id */
	int k;
	if (type == 11) {                                                    /* bind -> bind_ack */
		if (n < 29) return 0;
		put_le16(out + 16, 4280); put_le16(out + 18, 4280); put_le32(out + 20, 0x5347);
		static const char addr[] = "\\PIPE\\srvsvc";
		put_le16(out + 24, sizeof(addr));
		memcpy(out + 26, addr, sizeof(addr));
		k = (26 + sizeof(addr) + 3) & ~3;
		int nctx = in[24], p = 28;
		out[k] = nctx; k += 4;
		for (int c = 0; c < nctx && p + 24 <= n; c++) {
			int ntr = in[p + 2], ok = !memcmp(in + p + 4, rpc_srvsvc, 16), ndr = 0, feature = 0;
			for (int t = 0; t < ntr && p + 24 + 20 * (t + 1) <= n; t++) {
				const u8 *ts = in + p + 24 + 20 * t;
				if (!memcmp(ts, rpc_ndr, 20)) ndr = 1;
				if (ts[0] == 0x2c && ts[1] == 0x1c && ts[2] == 0xb7 && ts[3] == 0x6c) feature = 1;   /* bind time features */
			}
			if (ok && ndr) { put_le16(out + k, 0); memcpy(out + k + 4, rpc_ndr, 20); }
			else if (feature) put_le16(out + k, 3);                         /* negotiate ack, no features */
			else { put_le16(out + k, 2); put_le16(out + k + 2, 2); }       /* rejected: syntax not supported */
			k += 24;
			p += 24 + 20 * ntr;
		}
	} else if (type == 0) {                                              /* request -> response */
		if (n < 24) return 0;
		int opnum = get_le16(in + 22);
		const u8 *st = in + 24;
		int sn = n - 24, o = 24;
		memcpy(out + 20, in + 20, 2);                                  /* context id */
		u8 *r = out + o;
		int level = -1, rk = 0;
		if (opnum == 15) {                                               /* NetrShareEnum */
			int q = rpc_skip_name(st, sn, 0, 1);
			if (q >= 0 && q + 4 <= sn) level = st[q] | st[q + 1] << 8 | st[q + 2] << 16 | st[q + 3] << 24;
			put_le32(r, level); put_le32(r + 4, level);
			if (level >= 0 && level <= 2) {
				put_le32(r + 8, 0x20000); put_le32(r + 12, RPC_NSHARES); put_le32(r + 16, 0x20004); put_le32(r + 20, RPC_NSHARES);
				rk = 24 + rpc_share_info(r + 24, level, -1);
				put_le32(r + rk, RPC_NSHARES); put_le32(r + rk + 4, 0); put_le32(r + rk + 8, 0);
				rk += 12;
			} else { put_le32(r + 8, 0); put_le32(r + 12, 0); put_le32(r + 16, 0); put_le32(r + 20, 0x7C); rk = 24; }
		} else if (opnum == 16) {                                        /* NetrShareGetInfo */
			int q = rpc_skip_name(st, sn, 0, 1), share = -1;
			int q2 = q >= 0 ? rpc_skip_name(st, sn, q, 0) : -1;
			if (q2 >= 0 && q2 + 4 <= sn) level = st[q2] | st[q2 + 1] << 8 | st[q2 + 2] << 16 | st[q2 + 3] << 24;
			if (q >= 0 && q + 12 <= sn) {
				char nm[16] = "";
				u32 len = st[q + 8] | st[q + 9] << 8;
				for (u32 i = 0; i + 1 < len && i < 15 && q + 12 + 2 * i < sn; i++) nm[i] = st[q + 12 + 2 * i];
				for (int i = 0; i < RPC_NSHARES; i++) if (!strcasecmp(nm, rpc_shares[i].name)) share = i;
			}
			put_le32(r, level);
			if (level >= 0 && level <= 2 && share >= 0) {
				put_le32(r + 4, 0x20000);
				rk = 8 + rpc_share_info(r + 8, level, share);
				put_le32(r + rk, 0); rk += 4;
			} else { put_le32(r + 4, 0); put_le32(r + 8, share < 0 ? 0x906 : 0x7C); rk = 12; }   /* no such share / bad level */
		} else {                                                         /* anything else: fault, operation out of range */
			out[2] = 3;
			put_le32(r, 0x1c010002);
			rk = 8;
		}
		put_le32(out + 16, rk);
		k = o + rk;
	} else return 0;
	put_le16(out + 8, k);
	return k;
}

static int smb_pipe_write(smb_open *h, const u8 *data, int n)
{
	u8 *out = malloc(4096);
	if (!out) return -1;
	free(h->pout);
	h->pout = out;
	h->poutlen = rpc_answer(data, n, out);
	return 0;
}

/* ---------- open / close ---------- */

static int smb_create_run(struct smb2_server *srv, struct smb2_context *smb2, struct smb2_create_request *req, struct smb2_create_reply *rep)
{
	char path[PATH_MAX_LEN];
	if (req->name && !strcasecmp(req->name, "srvsvc")) {
		smb_open *h = NULL;
		for (int i = 0; i < SMB_MAX_OPEN && !h; i++) if (!smb_files[i].used) h = &smb_files[i];
		if (!h) return smb_fail(smb2, SMB2_CREATE, SMB2_STATUS_TOO_MANY_OPENED_FILES);
		u16 gen = h->gen + 1;
		memset(h, 0, sizeof(*h));
		h->gen = gen;
		h->used = h->pipe = 1;
		h->ctx = smb2;
		smb2_get_session_id(smb2, &h->session_id);
		strcpy(h->path, "/srvsvc");
		rep->create_action = SMB_OPENED;
		rep->file_attributes = SMB2_FILE_ATTRIBUTE_NORMAL;
		smb_file_id(h, rep->file_id);
		smb_last = h;
		return 0;
	}
	if (smb_path(req->name, path)) return smb_fail(smb2, SMB2_CREATE, SMB2_STATUS_OBJECT_NAME_INVALID);
	int isdir = v_isdir(path);
	s64 size = isdir ? 0 : v_filesize(path);
	int exists = isdir || size >= 0;
	int disp = req->create_disposition, opts = req->create_options;
	int want_dir = opts & SMB2_FILE_DIRECTORY_FILE;
	int want_write = (req->desired_access & 0x52000116) != 0;   /* write/append data, attributes, EA; generic write/all; maximum */
	u32 action = SMB_OPENED;

	if ((opts & SMB2_FILE_DELETE_ON_CLOSE) &&
	    !(req->desired_access & (SMB2_DELETE | SMB2_GENERIC_ALL | SMB2_MAXIMUM_ALLOWED)) && v_dolphin_save(path))
		return smb_fail(smb2, SMB2_CREATE, SMB2_STATUS_ACCESS_DENIED);
	if (exists && disp == SMB2_FILE_CREATE) return smb_fail(smb2, SMB2_CREATE, SMB2_STATUS_OBJECT_NAME_COLLISION);
	if (!exists && (disp == SMB2_FILE_OPEN || disp == SMB2_FILE_OVERWRITE)) {
		char parent[PATH_MAX_LEN];
		snprintf(parent, sizeof(parent), "%s", path);
		char *sl = strrchr(parent, '/');
		if (sl && sl != parent) *sl = 0; else strcpy(parent, "/");
		return smb_fail(smb2, SMB2_CREATE, v_isdir(parent) ? SMB2_STATUS_OBJECT_NAME_NOT_FOUND : SMB2_STATUS_OBJECT_PATH_NOT_FOUND);
	}
	if (isdir && (opts & SMB2_FILE_NON_DIRECTORY_FILE)) return smb_fail(smb2, SMB2_CREATE, SMB2_STATUS_FILE_IS_A_DIRECTORY);
	if (exists && !isdir && want_dir) return smb_fail(smb2, SMB2_CREATE, SMB2_STATUS_NOT_A_DIRECTORY);

	smb_open *h = NULL;
	for (int i = 0; i < SMB_MAX_OPEN && !h; i++) if (!smb_files[i].used) h = &smb_files[i];
	if (!h) return smb_fail(smb2, SMB2_CREATE, SMB2_STATUS_TOO_MANY_OPENED_FILES);
	u16 gen = h->gen + 1;
	memset(h, 0, sizeof(*h));
	h->gen = gen;
	h->used = 1;
	h->ctx = smb2;
	snprintf(h->path, sizeof(h->path), "%s", path);
	h->isdir = isdir;
	h->size = size > 0 ? (u64)size : 0;
	h->want_write = want_write;
	h->access = req->desired_access;
	smb2_get_session_id(smb2, &h->session_id);

	if (!exists) {
		int r;
		if (want_dir) {
			r = v_mkdir(path);
			h->isdir = 1;
		} else r = smb_io_open(h, 1, 1);
		if (r) { h->used = 0; return smb_fail(smb2, SMB2_CREATE, smb_status(r)); }
		action = SMB_CREATED;
		log_info(LS_SMB, "%s %s", want_dir ? LV_MKDIR : LV_CREATE, path);
	} else if (!isdir && (disp == SMB2_FILE_SUPERSEDE || disp == SMB2_FILE_OVERWRITE || disp == SMB2_FILE_OVERWRITE_IF)) {
		int r = smb_io_open(h, 1, 1);
		if (r) { h->used = 0; return smb_fail(smb2, SMB2_CREATE, smb_status(r)); }
		action = disp == SMB2_FILE_SUPERSEDE ? SMB_SUPERSEDED : SMB_OVERWRITTEN;
	}
	/* An SMB open need not hold the shared drive bus between CREATE and the first write. */
	if (h->mode == 2 && devices[h->vf.dev].kind == DEV_FLIPPY && !h->vf.virtual_upload && smb_io_close(h, 0)) {
		smb_release(h, 1);
		return smb_fail(smb2, SMB2_CREATE, SMB2_STATUS_IO_DEVICE_ERROR);
	}
	if (opts & SMB2_FILE_DELETE_ON_CLOSE) h->delete_on_close = 1;
	if (action != SMB_OPENED) smb_dc_forget();
	h->made = action != SMB_OPENED && !h->isdir;
	h->mtime = action == SMB_OPENED ? smb_mtime(path) : time(NULL);

	u64 now = smb2_timeval_to_win(&(struct smb2_timeval){ h->mtime, 0 });
	rep->oplock_level = 0;
	rep->create_action = action;
	rep->creation_time = rep->last_access_time = rep->last_write_time = rep->change_time = now;
	rep->end_of_file = h->size;
	rep->allocation_size = (h->size + 4095) & ~4095ULL;
	rep->file_attributes = smb_attrs(path, h->isdir);
	smb_file_id(h, rep->file_id);
	smb_last = h;
	return 0;
}

static int smb_close_run(struct smb2_server *srv, struct smb2_context *smb2, struct smb2_close_request *req, struct smb2_close_reply *rep)
{
	smb_open *h = smb_handle(smb2, req->file_id);
	if (!h) return smb_fail(smb2, SMB2_CLOSE, SMB2_STATUS_FILE_CLOSED);
	if (req->flags & 1) {                        /* SMB2_CLOSE_FLAG_POSTQUERY_ATTRIB */
		rep->flags = 1;
		rep->end_of_file = h->size;
		rep->allocation_size = (h->size + 4095) & ~4095ULL;
		rep->file_attributes = smb_attrs(h->path, h->isdir);
	}
	int r = smb_release(h, 0);
	return r ? smb_fail(smb2, SMB2_CLOSE, smb_status(r)) : 0;
}

/* ---------- data ---------- */

static int smb_read_run(struct smb2_server *srv, struct smb2_context *smb2, struct smb2_read_request *req, struct smb2_read_reply *rep)
{
	smb_open *h = smb_handle(smb2, req->file_id);
	if (!h) return smb_fail(smb2, SMB2_READ, SMB2_STATUS_FILE_CLOSED);
	if (h->pipe) {
		if (!h->poutlen) return smb_fail(smb2, SMB2_READ, SMB2_STATUS_END_OF_FILE);
		rep->data = h->pout;
		rep->data_length = h->poutlen;
		h->pout = NULL;
		h->poutlen = 0;
		return 0;
	}
	if (h->isdir) return smb_fail(smb2, SMB2_READ, SMB2_STATUS_INVALID_DEVICE_REQUEST);
	if (h->mode != 2) {
		int r = smb_io_open(h, 0, 0);
		if (r) return smb_fail(smb2, SMB2_READ, smb_status(r));
	}
	if (req->offset >= h->size) return smb_fail(smb2, SMB2_READ, SMB2_STATUS_END_OF_FILE);
	u32 len = req->length;
	if (len > SMB_IO_MAX) len = SMB_IO_MAX;
	if (req->offset + len > h->size) len = h->size - req->offset;
	if (req->offset + len > 0x100000000ULL) return smb_fail(smb2, SMB2_READ, SMB2_STATUS_INVALID_PARAMETER);   /* the device calls take 32 bit offsets: never read the wrong place */
	u8 *buf = NULL;
	if (h->ra_pending && h->ra_off == req->offset && h->ra_len == len) {        /* read ahead already */
		h->ra_pending = 0;
		int ra_bad = aio_finish(&h->ra);
		atomic_fetch_sub(&smb_ra_active, 1);
		if (!ra_bad) buf = h->ra_buf;
		else free(h->ra_buf);
		h->ra_buf = NULL;
	} else smb_ra_drop(h);
	if (!buf) {
		buf = memalign(32, (len + 31) & ~31);
		if (!buf) return smb_fail(smb2, SMB2_READ, SMB2_STATUS_INSUFFICIENT_RESOURCES);
		if (v_read(&h->vf, buf, len, (u32)req->offset)) { free(buf); return smb_fail(smb2, SMB2_READ, SMB2_STATUS_UNEXPECTED_IO_ERROR); }
	}
	u64 next = req->offset + len, ra_len = next + len > h->size ? h->size - next : len;
	/* no read ahead on a cartridge (its reads are done by the caller, the answer would wait for two) nor past 4 GiB */
	if (h->mode == 1 && devices[h->vf.dev].kind != DEV_GBA &&
	    next < h->size && next + ra_len <= 0x100000000ULL && atomic_load(&smb_ra_active) < SMB_RA_MAX && (h->ra_buf = memalign(32, (len + 31) & ~31))) {
		h->ra_off = (u32)next;
		h->ra_len = (u32)ra_len;
		aio_start(&h->ra, &h->vf, h->ra_buf, h->ra_len, h->ra_off, 0);
		atomic_fetch_add(&smb_ra_active, 1);
		h->ra_pending = 1;
	}
	rep->data = buf;
	rep->data_length = len;
	xfer_touch(h->xfer);
	net_count_tx(len);                                        /* the payload only: the small SMB control traffic is not counted, so the number is about 1 to 2 percent low */
	return 0;
}

static int smb_write_run(struct smb2_server *srv, struct smb2_context *smb2, struct smb2_write_request *req, struct smb2_write_reply *rep)
{
	smb_open *h = smb_handle(smb2, req->file_id);
	if (!h) return smb_fail(smb2, SMB2_WRITE, SMB2_STATUS_FILE_CLOSED);
	if (h->pipe) {
		if (smb_pipe_write(h, req->buf, req->length)) return smb_fail(smb2, SMB2_WRITE, SMB2_STATUS_INSUFFICIENT_RESOURCES);
		rep->count = req->length;
		return 0;
	}
	if (h->isdir || !h->want_write || h->copy_save_key) return smb_fail(smb2, SMB2_WRITE, SMB2_STATUS_ACCESS_DENIED);
	int r = smb_io_open(h, 1, 0);
	if (r) return smb_fail(smb2, SMB2_WRITE, smb_status(r));
	if ((u64)req->offset > 0xFFFFFFFFULL || (u64)req->length > 0xFFFFFFFFULL - (u64)req->offset) return smb_fail(smb2, SMB2_WRITE, SMB2_STATUS_DISK_FULL);
	if (devices[h->vf.dev].kind == DEV_GBA && req->offset > h->vf.size) {
		h->vf.virtual_failed = 1;
		return smb_fail(smb2, SMB2_WRITE, SMB2_STATUS_INVALID_PARAMETER);
	}
	u8 *buf = memalign(32, (req->length + 31) & ~31);       /* the FlippyDrive wants aligned buffers */
	if (!buf) return smb_fail(smb2, SMB2_WRITE, SMB2_STATUS_INSUFFICIENT_RESOURCES);
	memcpy(buf, req->buf, req->length);
	r = req->length ? v_write(&h->vf, buf, req->length, (u32)req->offset) : 0;
	free(buf);
	if (r) {
		if (devices[h->vf.dev].kind == DEV_GBA) h->vf.virtual_failed = 1;
		return smb_fail(smb2, SMB2_WRITE, SMB2_STATUS_DISK_FULL);
	}
	if (req->offset + req->length > h->size) h->size = req->offset + req->length;
	if (req->offset + req->length > h->got) h->got = req->offset + req->length;
	h->mtime = time(NULL);
	smb_dc_forget();
	rep->count = req->length;
	xfer_touch(h->xfer);
	net_count_rx(req->length);
	return 0;
}

static int smb_flush(struct smb2_server *srv, struct smb2_context *smb2, struct smb2_flush_request *req) { return 0; }
static int smb_lock(struct smb2_server *srv, struct smb2_context *smb2, struct smb2_lock_request *req) { return 0; }

/* ---------- directories ---------- */

static int smb_utf16_len(const char *s)
{
	int n = 0;
	for (const u8 *p = (const u8 *)s; *p; p++) {
		if ((*p & 0xC0) == 0x80) continue;
		n += *p >= 0xF0 ? 2 : 1;
	}
	return n;
}

static int smb_match(const char *pat, const char *name)
{
	if (!*pat) return !*name;
	if (*pat == '*' || *pat == '<') {
		for (const char *n = name; ; n++) {
			if (smb_match(pat + 1, n)) return 1;
			if (!*n) return 0;
		}
	}
	if (!*name) return (*pat == '.' || *pat == '"') && smb_match(pat + 1, name);
	if (*pat == '?' || *pat == '>' || tolower((u8)*pat) == tolower((u8)*name)) return smb_match(pat + 1, name + 1);
	return 0;
}

static int smb_dir_fixed(int cls)
{
	switch (cls) {
	case SMB2_FILE_DIRECTORY_INFORMATION: return 64;
	case SMB2_FILE_FULL_DIRECTORY_INFORMATION: return 68;
	case SMB2_FILE_BOTH_DIRECTORY_INFORMATION: return 94;
	case SMB2_FILE_ID_BOTH_DIRECTORY_INFORMATION: return 104;
	case SMB2_FILE_ID_FULL_DIRECTORY_INFORMATION: return 80;
	case SMB2_FILE_NAMES_INFORMATION: return 12;
	}
	return 0;
}

static int smb_query_dir_run(struct smb2_server *srv, struct smb2_context *smb2, struct smb2_query_directory_request *req, struct smb2_query_directory_reply *rep)
{
	smb_open *h = smb_handle(smb2, req->file_id);
	if (!h) return smb_fail(smb2, SMB2_QUERY_DIRECTORY, SMB2_STATUS_FILE_CLOSED);
	if (!h->isdir) return smb_fail(smb2, SMB2_QUERY_DIRECTORY, SMB2_STATUS_INVALID_PARAMETER);
	int fixed = smb_dir_fixed(req->file_information_class);
	if (!fixed) return smb_fail(smb2, SMB2_QUERY_DIRECTORY, SMB2_STATUS_INVALID_INFO_CLASS);
	int first = !h->dl_loaded || (req->flags & (SMB2_RESTART_SCANS | SMB2_REOPEN));
	if (first) {
		free(h->dl.e);
		memset(&h->dl, 0, sizeof(h->dl));
		dirlist all = { 0 };
		int r = v_listdir(h->path, &all);
		if (!r && (dirlist_add(&h->dl, ".", 1, 0, 2026, 1, 1) || dirlist_add(&h->dl, "..", 1, 0, 2026, 1, 1))) r = -1;
		for (int i = 0; !r && i < all.n; i++)
			if (dirlist_add(&h->dl, all.e[i].name, all.e[i].isdir, all.e[i].size, all.e[i].year, all.e[i].mon, all.e[i].day)) r = -1;
		free(all.e);
		if (r) return smb_fail(smb2, SMB2_QUERY_DIRECTORY, r < 0 ? SMB2_STATUS_INSUFFICIENT_RESOURCES : smb_status(r));
		h->dl_loaded = 1;
		h->dl_pos = 0;
		snprintf(h->pattern, sizeof(h->pattern), "%s", req->name && *req->name ? req->name : "*");
	}
	struct smb2_fileidbothdirectoryinformation *out = calloc(h->dl.n ? h->dl.n : 1, sizeof(*out) + 8);
	if (!out) return smb_fail(smb2, SMB2_QUERY_DIRECTORY, SMB2_STATUS_INSUFFICIENT_RESOURCES);
	int n = 0;
	u32 used = 0;
	int stride = (sizeof(*out) + 7) & ~7;
	for (; h->dl_pos < h->dl.n; h->dl_pos++) {
		fentry *e = &h->dl.e[h->dl_pos];
		if (!smb_match(h->pattern, e->name)) continue;
		u32 sz = (fixed + 2 * smb_utf16_len(e->name) + 7) & ~7;
		if (used + sz > req->output_buffer_length) break;
		struct smb2_fileidbothdirectoryinformation *f = (void *)((u8 *)out + n * stride);
		time_t t = smb_day(e->year, e->mon, e->day);
		f->creation_time.tv_sec = f->last_access_time.tv_sec = f->last_write_time.tv_sec = f->change_time.tv_sec = t;
		f->end_of_file = e->isdir ? 0 : e->size;
		f->allocation_size = (f->end_of_file + 4095) & ~4095ULL;
		f->file_attributes = smb_attrs(e->name, e->isdir);
		f->file_id = h->dl_pos + 1;
		f->name = e->name;
		used += sz;
		n++;
		if (req->flags & SMB2_RETURN_SINGLE_ENTRY) { h->dl_pos++; break; }
	}
	if (!n) {
		free(out);
		if (first) return smb_fail(smb2, SMB2_QUERY_DIRECTORY, SMB2_STATUS_NO_SUCH_FILE);
		if (h->dl_pos < h->dl.n) return smb_fail(smb2, SMB2_QUERY_DIRECTORY, SMB2_STATUS_INFO_LENGTH_MISMATCH);
		rep->output_buffer_length = 0;
		return 0;
	}
	free(smb_scratch);
	smb_scratch = out;
	rep->output_buffer = (u8 *)out;
	rep->output_buffer_length = n * stride;
	return 0;
}

static int smb_notify(struct smb2_server *srv, struct smb2_context *smb2, struct smb2_change_notify_request *req, struct smb2_change_notify_reply *rep)
{
	return smb_fail(smb2, SMB2_CHANGE_NOTIFY, SMB2_STATUS_NOT_SUPPORTED);
}

/* ---------- information ---------- */

static void *smb_info_buf(size_t n)
{
	free(smb_scratch);
	smb_scratch = calloc(1, n);
	return smb_scratch;
}

static int smb_query_info(struct smb2_server *srv, struct smb2_context *smb2, struct smb2_query_info_request *req, struct smb2_query_info_reply *rep)
{
	smb_open *h = smb_handle(smb2, req->file_id);
	if (!h) return smb_fail(smb2, SMB2_QUERY_INFO, SMB2_STATUS_FILE_CLOSED);
	struct smb2_timeval now = { h->mtime, 0 };
	u64 eof = h->isdir ? 0 : h->size, alloc = (eof + 4095) & ~4095ULL;
	u32 attrs = smb_attrs(h->path, h->isdir);
	void *b = NULL;
	u32 len = 0;

	if (req->info_type == SMB2_0_INFO_FILE) {
		switch (req->file_info_class) {
		case SMB2_FILE_BASIC_INFORMATION: {
			struct smb2_file_basic_info *i = b = smb_info_buf(len = sizeof(*i));
			if (i) { i->creation_time = i->last_access_time = i->last_write_time = i->change_time = now; i->file_attributes = attrs; }
			break;
		}
		case SMB2_FILE_STANDARD_INFORMATION: {
			struct smb2_file_standard_info *i = b = smb_info_buf(len = sizeof(*i));
			if (i) { i->allocation_size = alloc; i->end_of_file = eof; i->number_of_links = 1; i->delete_pending = h->delete_on_close; i->directory = h->isdir; }
			break;
		}
		case SMB2_FILE_ALL_INFORMATION: {
			struct smb2_file_all_info *i = b = smb_info_buf(len = sizeof(*i));
			if (i) {
				i->basic.creation_time = i->basic.last_access_time = i->basic.last_write_time = i->basic.change_time = now;
				i->basic.file_attributes = attrs;
				i->standard.allocation_size = alloc;
				i->standard.end_of_file = eof;
				i->standard.number_of_links = 1;
				i->standard.delete_pending = h->delete_on_close;
				i->standard.directory = h->isdir;
				i->index_number = (h - smb_files) + 1;
				i->access_flags = 0x1f01ff;
				i->name = (const u8 *)h->path;
			}
			break;
		}
		case SMB2_FILE_NETWORK_OPEN_INFORMATION: {
			struct smb2_file_network_open_info *i = b = smb_info_buf(len = sizeof(*i));
			if (i) { i->creation_time = i->last_access_time = i->last_write_time = i->change_time = now; i->allocation_size = alloc; i->end_of_file = eof; i->file_attributes = attrs; }
			break;
		}
		case SMB2_FILE_ATTRIBUTE_TAG_INFORMATION: {
			struct smb2_file_attribute_tag_info *i = b = smb_info_buf(len = sizeof(*i));
			if (i) i->file_attributes = attrs;
			break;
		}
		case SMB2_FILE_POSITION_INFORMATION:
			b = smb_info_buf(len = sizeof(struct smb2_file_position_info));
			break;
		case SMB2_FILE_STREAM_INFORMATION: {
			if (h->isdir) break;
			struct smb2_file_stream_info *i = b = smb_info_buf(len = sizeof(*i));
			if (i) { i->stream_size = eof; i->stream_allocation_size = alloc; i->stream_name = "::$DATA"; }
			break;
		}
		}
	} else if (req->info_type == SMB2_0_INFO_FILESYSTEM) {
		char rest[PATH_MAX_LEN];
		int dev = split_path(h->path, rest);
		u64 total = 0, avail = 0;
		if (dev >= 0 && devices[dev].kind == DEV_FAT) {
			struct statvfs st;
			char root[16];
			snprintf(root, sizeof(root), "%s:/", devices[dev].name);
			if (statvfs(root, &st) == 0) { total = (u64)st.f_blocks * st.f_frsize / 4096; avail = (u64)st.f_bavail * st.f_frsize / 4096; }
		}
		if (!total) { total = 0x4000000; avail = 0x2000000; }     /* the FlippyDrive does not report sizes */
		switch (req->file_info_class) {
		case SMB2_FILE_FS_VOLUME_INFORMATION: {
			struct smb2_file_fs_volume_info *i = b = smb_info_buf(len = sizeof(*i));
			if (i) { i->creation_time = now; i->volume_serial_number = 0x47435245; i->volume_label = (const u8 *)host_name; i->volume_label_length = strlen(host_name); }
			break;
		}
		case SMB2_FILE_FS_SIZE_INFORMATION: {
			struct smb2_file_fs_size_info *i = b = smb_info_buf(len = sizeof(*i));
			if (i) { i->total_allocation_units = total; i->available_allocation_units = avail; i->sectors_per_allocation_unit = 8; i->bytes_per_sector = 512; }
			break;
		}
		case SMB2_FILE_FS_FULL_SIZE_INFORMATION: {
			struct smb2_file_fs_full_size_info *i = b = smb_info_buf(len = sizeof(*i));
			if (i) { i->total_allocation_units = total; i->caller_available_allocation_units = i->actual_available_allocation_units = avail; i->sectors_per_allocation_unit = 8; i->bytes_per_sector = 512; }
			break;
		}
		case SMB2_FILE_FS_ATTRIBUTE_INFORMATION: {
			struct smb2_file_fs_attribute_info *i = b = smb_info_buf(len = sizeof(*i));
			if (i) { i->filesystem_attributes = 0x2 | 0x4; i->maximum_component_name_length = 255; i->filesystem_name = (const u8 *)"FAT"; i->filesystem_name_length = 3; }
			break;
		}
		case SMB2_FILE_FS_DEVICE_INFORMATION: {
			struct smb2_file_fs_device_info *i = b = smb_info_buf(len = sizeof(*i));
			if (i) i->device_type = FILE_DEVICE_DISK;
			break;
		}
		case SMB2_FILE_FS_SECTOR_SIZE_INFORMATION: {
			struct smb2_file_fs_sector_size_info *i = b = smb_info_buf(len = sizeof(*i));
			if (i) i->logical_bytes_per_sector = i->physical_bytes_per_sector_for_atomicity = i->physical_bytes_per_sector_for_performance =
			       i->file_system_effective_physical_bytes_per_sector_for_atomicity = 512;
			break;
		}
		}
	}
	if (!b && len) return smb_fail(smb2, SMB2_QUERY_INFO, SMB2_STATUS_INSUFFICIENT_RESOURCES);
	if (!b) return smb_fail(smb2, SMB2_QUERY_INFO, req->info_type == SMB2_0_INFO_FILE || req->info_type == SMB2_0_INFO_FILESYSTEM
	                        ? SMB2_STATUS_INVALID_INFO_CLASS : SMB2_STATUS_NOT_SUPPORTED);
	rep->output_buffer = b;
	rep->output_buffer_length = len;
	return 0;
}

static u32 smb_le32(const u8 *p) { return p[0] | p[1] << 8 | p[2] << 16 | (u32)p[3] << 24; }

static int smb_set_info(struct smb2_server *srv, struct smb2_context *smb2, struct smb2_set_info_request *req)
{
	smb_open *h = smb_handle(smb2, req->file_id);
	if (!h) return smb_fail(smb2, SMB2_SET_INFO, SMB2_STATUS_FILE_CLOSED);
	const u8 *in = req->input_data;
	u32 n = req->buffer_length;
	if (req->info_type != SMB2_0_INFO_FILE) return 0;           /* security descriptors and quotas: ignored */
	switch (req->file_info_class) {
	case SMB2_FILE_BASIC_INFORMATION:
	case SMB2_FILE_ALLOCATION_INFORMATION:
	case SMB2_FILE_VALID_DATA_LENGTH_INFORMATION:
		return 0;                                                  /* times are not kept */
	case SMB2_FILE_DISPOSITION_INFORMATION:
		if (n < 1) return smb_fail(smb2, SMB2_SET_INFO, SMB2_STATUS_INVALID_PARAMETER);
		if (in[0] && (h->copy_save_key || (h->mode == 2 && devices[h->vf.dev].kind == DEV_GBA)))
			return smb_fail(smb2, SMB2_SET_INFO, SMB2_STATUS_ACCESS_DENIED);
		if (in[0] && !(h->access & (SMB2_DELETE | SMB2_GENERIC_ALL | SMB2_MAXIMUM_ALLOWED)) && v_dolphin_save(h->path))
			return smb_fail(smb2, SMB2_SET_INFO, SMB2_STATUS_ACCESS_DENIED);
		if (in[0] && h->isdir) {
			dirlist dl = { 0 };
			int r = v_listdir(h->path, &dl);
			int busy = r || dl.n;
			free(dl.e);
			if (busy) return smb_fail(smb2, SMB2_SET_INFO, SMB2_STATUS_DIRECTORY_NOT_EMPTY);
		}
		h->delete_on_close = in[0] != 0;
		return 0;
	case SMB2_FILE_END_OF_FILE_INFORMATION: {
		if (n < 8 || h->isdir) return smb_fail(smb2, SMB2_SET_INFO, SMB2_STATUS_INVALID_PARAMETER);
		if (!h->want_write) return smb_fail(smb2, SMB2_SET_INFO, SMB2_STATUS_ACCESS_DENIED);
		u64 eof = smb_le32(in) | (u64)smb_le32(in + 4) << 32;
		if (h->copy_save_key && eof != h->copy_save_size)
			return smb_fail(smb2, SMB2_SET_INFO, SMB2_STATUS_INVALID_PARAMETER);
		h->eof_set = 1; h->eof_to = eof;
		if (eof == h->size) return 0;
		int r = smb_io_open(h, 1, eof == 0);
		if (r) return smb_fail(smb2, SMB2_SET_INFO, smb_status(r));
		if (smb_save_buffer(&h->vf)) {
			if (eof > h->vf.mcap) return smb_fail(smb2, SMB2_SET_INFO, SMB2_STATUS_DISK_FULL);
			if (eof < h->vf.size) h->vf.size = eof;
			h->size = eof;
			return 0;
		}
		if (eof == 0) { h->size = 0; return 0; }
		int kind = devices[h->vf.dev].kind;
		if (kind == DEV_FAT) {
			if (ftruncate(h->vf.fd, eof)) return smb_fail(smb2, SMB2_SET_INFO, SMB2_STATUS_DISK_FULL);
		} else if (eof < h->size) return smb_fail(smb2, SMB2_SET_INFO, SMB2_STATUS_NOT_SUPPORTED);
		h->size = eof;                                              /* FlippyDrive: grows as the data arrives */
		return 0;
	}
	case SMB2_FILE_RENAME_INFORMATION: {
		if (n < 20) return smb_fail(smb2, SMB2_SET_INFO, SMB2_STATUS_INVALID_PARAMETER);
		u32 nl = smb_le32(in + 16);
		if (20 + nl > n || nl % 2) return smb_fail(smb2, SMB2_SET_INFO, SMB2_STATUS_INVALID_PARAMETER);
		const char *u8n = smb2_utf16_to_utf8((const uint16_t *)(in + 20), nl / 2);
		char to[PATH_MAX_LEN];
		int bad = !u8n || smb_path(u8n, to);
		free((void *)u8n);
		if (bad) return smb_fail(smb2, SMB2_SET_INFO, SMB2_STATUS_OBJECT_NAME_INVALID);
		if (!strcasecmp(to, h->path) && !strcmp(to, h->path)) return 0;
		size_t len = strlen(h->path);
		/* Dolphin deletes by renaming to the same name plus .deleted. The copy goes
		 * to gcremote's backup storage instead of remaining beside the live saves. */
		if (!h->isdir && strlen(to) == len + sizeof(".deleted") - 1 &&
		    !strncasecmp(to, h->path, len) && !strcasecmp(to + len, ".deleted") &&
		    v_dolphin_save(h->path)) {
			if (!(h->access & (SMB2_DELETE | SMB2_GENERIC_ALL | SMB2_MAXIMUM_ALLOWED)) || h->mode == 2)
				return smb_fail(smb2, SMB2_SET_INFO, SMB2_STATUS_ACCESS_DENIED);
			smb_io_close(h, 0);
			smb_dc_forget();
			int r = v_delete(h->path);
			if (r) {
				log_info(LS_SMB, LV_DELETE " %s failed: %s", h->path, reason_text(r));
				return smb_fail(smb2, SMB2_SET_INFO, smb_status(r));
			}
			log_info(LS_SMB, LV_DELETE " %s", h->path);
			h->delete_on_close = 0;
			snprintf(h->path, sizeof(h->path), "%s", to);
			return 0;
		}
		if (h->copy_save_key || v_is_virtual(h->path) || v_is_virtual(to))
			return smb_fail(smb2, SMB2_SET_INFO, SMB2_STATUS_ACCESS_DENIED);
		smb_io_close(h, 0);
		if (strcasecmp(to, h->path) && v_exists(to) && (!in[0] || v_isdir(to))) return smb_fail(smb2, SMB2_SET_INFO, SMB2_STATUS_OBJECT_NAME_COLLISION);
		smb_dc_forget();
		int r = in[0] ? do_rename_replace(&smb_sess, h->path, to) : do_rename(&smb_sess, h->path, to);
		if (r) log_info(LS_SMB, LV_RENAME " %s -> %s failed: %s", h->path, to, reason_text(r));
		else log_info(LS_SMB, LV_RENAME " %s -> %s", h->path, to);
		if (r) return smb_fail(smb2, SMB2_SET_INFO, smb_status(r));
		snprintf(h->path, sizeof(h->path), "%s", to);
		return 0;
	}
	}
	return smb_fail(smb2, SMB2_SET_INFO, SMB2_STATUS_NOT_SUPPORTED);
}

/* ---------- server-side copies ---------- */

static void smb_copy_trace(struct smb2_context *ctx, u32 code, u32 status)
{
	static const struct { u32 code; const char *name; } calls[] = {
		{ SMB2_FSCTL_SRV_REQUEST_RESUME_KEY, "resume key" },
		{ SMB2_FSCTL_SRV_COPYCHUNK, "CopyChunk" },
		{ SMB2_FSCTL_SRV_COPYCHUNK_WRITE, "CopyChunk write" },
		{ FSCTL_OFFLOAD_READ, "ODX read" },
		{ FSCTL_OFFLOAD_WRITE, "ODX write" },
	};
	int client = smb_client_slot(ctx);
	if (client < 0) return;
	u8 *seen = (status ? smb_copy_failed : smb_copy_seen) + client;
	for (unsigned i = 0; i < sizeof(calls) / sizeof(*calls); i++) {
		if (calls[i].code != code || (*seen & (1u << i))) continue;
		*seen |= 1u << i;
		if (status) log_smb(ctx, "client %d %s: %s", client + 1, calls[i].name, nterror_to_str(status));
		else log_smb(ctx, "client %d requested %s for a server-side copy", client + 1, calls[i].name);
		return;
	}
}

static int smb_copy_fail(struct smb2_context *ctx, const struct smb2_ioctl_request *req, u32 status)
{
	smb_copy_trace(ctx, req->ctl_code, status);
	return smb_fail(ctx, SMB2_IOCTL, status);
}

static int smb_copy_reply(struct smb2_context *ctx, const struct smb2_ioctl_request *req,
                          const smb_open *h, u32 status, u8 *data, u32 len)
{
	struct smb2_ioctl_reply rep = { .ctl_code = req->ctl_code, .output_count = len, .output = data };
	smb_file_id(h, rep.file_id);
	int old;
	smb2_get_passthrough(ctx, &old);
	smb2_set_passthrough(ctx, 1);
	struct smb2_pdu *pdu = smb2_cmd_ioctl_reply_async(ctx, &rep, NULL, NULL);
	smb2_set_passthrough(ctx, old);
	if (!pdu) return smb_copy_fail(ctx, req, SMB2_STATUS_INSUFFICIENT_RESOURCES);
	if (status && status != SMB2_STATUS_INVALID_PARAMETER) smb_copy_trace(ctx, req->ctl_code, status);
	smb2_set_pdu_status(ctx, pdu, status);
	smb2_set_pdu_message_id(ctx, pdu, smb2_get_last_request_message_id(ctx));
	smb2_queue_pdu(ctx, pdu);
	return 1;
}

static int smb_copy_dev(const smb_open *h, int *save)
{
	if (h->isdir || h->pipe) return -1;
	char rest[PATH_MAX_LEN], raw[PATH_MAX_LEN];
	ST_LOCK();
	int dev = split_path(h->path, rest);
	if (save && dev >= 0)
		*save = devices[dev].kind == DEV_MEMCARD || devices[dev].kind == DEV_GBA ||
		        vmc_resolve(dev, rest, raw) != NULL;
	ST_UNLOCK();
	return dev;
}

static int smb_copy_key(struct smb2_context *ctx, const struct smb2_ioctl_request *req)
{
	u8 out[32] = {0};
	if (req->input_count || req->max_output_response < sizeof(out))
		return smb_copy_fail(ctx, req, SMB2_STATUS_INVALID_PARAMETER);
	u64 session_id = 0;
	smb2_get_session_id(ctx, &session_id);
	smb_open *src = smb_handle(ctx, req->file_id);
	if (!src || src->session_id != session_id) return smb_copy_fail(ctx, req, SMB2_STATUS_FILE_CLOSED);
	if (!(src->access & SMB_DATA_READ)) return smb_copy_fail(ctx, req, SMB2_STATUS_ACCESS_DENIED);
	if (!src->copy_key) {
		int dev = smb_copy_dev(src, NULL), r = 0;
		if (dev < 0 || src->mode == 2) return smb_copy_fail(ctx, req, SMB2_STATUS_INVALID_DEVICE_REQUEST);
		if (devices[dev].kind == DEV_DVD) {
			smb_io_close(src, 0);
			ST_LOCK();
			if (!dvd_name[0] || strcasecmp(strrchr(src->path, '/') + 1, dvd_name)) r = FLIPPY_RESULT_NO_FILE;
			src->copy_media = dvd_media_generation;
			ST_UNLOCK();
		} else r = smb_io_open(src, 0, 0);
		if (r) return smb_copy_fail(ctx, req, smb_status(r));
		src->copy_dev = dev;
		src->copy_key = ++smb_copy_serial;
	}
	memcpy(out, &src->copy_key, sizeof(src->copy_key));
	return smb_copy_reply(ctx, req, src, SMB2_STATUS_SUCCESS, out, sizeof(out));
}

static u64 smb_le64(const u8 *p) { return smb_le32(p) | (u64)smb_le32(p + 4) << 32; }

static int smb_copy_cart_changed(const vfile *vf)
{
	gba_info_t cart;
	gba_snapshot(&cart);
	return cart.generation != vf->cart_generation;
}

static int smb_copy_read(smb_open *src, u32 off, u32 len)
{
	ST_LOCK();
	int r = 0, cart = devices[src->vf.dev].kind == DEV_GBA;
	if (devices[src->vf.dev].kind == DEV_DVD) {
		dvd_check_media();
		if (src->copy_media != dvd_media_generation) r = -1;
	}
	if (cart && smb_copy_cart_changed(&src->vf)) r = -1;
	if (!r) r = x_read(&src->vf, smb_sess.buf, len, off);
	if (!r && cart && smb_copy_cart_changed(&src->vf)) r = -1;
	ST_UNLOCK();
	return r;
}

/* the move of a split copy is over (result: why it was stopped, 0 when it ran to its end): 0 when the file is on the FlippyDrive */
static int smb_split_end(smb_open *h, int result)
{
	stage_slot *sl = &stage[h->split_move - 1];
	if (result && !sl->result) sl->result = result;
	int r = stage_move_end(sl);
	xfer_end(h->split_xf);
	h->split_move = 0;
	h->split_done = !r;
	return r;
}

/* a client gone in the middle of a long request: asked every 500 ms */
static int smb_copy_gone(struct smb2_context *ctx, u32 *checked)
{
	if (now_ms() - *checked < 500) return 0;
	*checked = now_ms();
	return conn_broken(smb2_get_fd(ctx));
}

/* A copy from the disc to the FlippyDrive whose requests come in order (the file from the start, each source offset
 * the same as its target offset: Windows Explorer, the Mac Finder, smbclient and the Linux kernel send it so). A
 * client's progress bar moves with each answered request, and the work is done twice: the disc to an SD card, then
 * the SD card to the FlippyDrive. So a request that ends at byte `end` is answered once half of what was read plus half
 * of what was moved reaches it: the disc is read ahead to 2 x end, and once all of it is on the SD card the move starts
 * inside the requests that follow. The bar shows 0-50 % for the disc and 50-100 % for the move, and the last request is
 * answered when the file is on the FlippyDrive. */
static int smb_copy_split(struct smb2_context *ctx, const struct smb2_ioctl_request *req, smb_open *src, smb_open *dst,
                          u32 count, u32 total, u64 end)
{
	u8 out[12] = {0};
	u64 size = src->size, goal = 2 * end < size ? 2 * end : size;
	u32 status = SMB2_STATUS_SUCCESS, checked = now_ms();
	int r = 0;
	if (!dst->split_move && !dst->split_done && dst->split_read < goal) {
		r = smb_io_open(src, 0, 0);
		if (!r) r = smb_io_open(dst, 1, 0);
		if (r) return smb_copy_fail(ctx, req, smb_status(r));
		smb_ra_drop(src);
		while (dst->split_read < goal) {
			u32 at = (u32)dst->split_read, n = goal - at > IO_SIZE ? IO_SIZE : (u32)(goal - at);
			if (smb_copy_read(src, at, n) || v_write(&dst->vf, smb_sess.buf, n, at)) { status = SMB2_STATUS_IO_DEVICE_ERROR; goto reply; }
			dst->split_read += n;
			if (dst->split_read > dst->size) dst->size = dst->split_read;
			xfer_touch(src->xfer);
			xfer_touch(dst->xfer);
			smb_wait_tick();
			if (smb_copy_gone(ctx, &checked)) { status = SMB2_STATUS_CANCELLED; goto reply; }
		}
	}
	if (2 * end > size && !dst->split_done) {
		if (!dst->split_move) {
			u64 key = src->copy_key;
			smb_io_close(src, 0);                         /* no disc file open: the drive lets go of the bus for the move */
			src->copy_key = key;
			r = smb_io_close(dst, 1);                     /* the temp file, complete */
			int k = stage_end(dst->path, !r, 1);
			if (!k) { status = SMB2_STATUS_IO_DEVICE_ERROR; goto reply; }
			dst->split_move = k;
			dst->split_xf = xfer_begin();
			stage_move_begin(&stage[k - 1], dst->split_xf);   /* a failure here ends the first step */
		}
		stage_slot *sl = &stage[dst->split_move - 1];
		for (u64 need = 2 * end - size;;) {
			int s = stage_move_step(sl, 250);
			if (!s) {
				if (smb_split_end(dst, 0)) status = SMB2_STATUS_IO_DEVICE_ERROR;
				break;
			}
			if (sl->off >= need) break;
			if (s == 2) usleep(50000);                    /* the FlippyDrive is not free yet */
			smb_wait_tick();
			if (smb_copy_gone(ctx, &checked)) { smb_split_end(dst, COPY_RESULT_GONE); status = SMB2_STATUS_CANCELLED; goto reply; }
		}
	}
reply:
	if (status == SMB2_STATUS_CANCELLED) log_smb(ctx, LV_COPY " %s -> %s cancelled: %s", src->path, dst->path, reason_text(COPY_RESULT_GONE));
	if (status == SMB2_STATUS_SUCCESS) {
		put_le32(out, count);
		put_le32(out + 8, total);
		dst->mtime = time(NULL);
		smb_dc_forget();
		if (!dst->copy_logged) {
			log_smb(ctx, LV_COPY " on the console: %s -> %s", src->path, dst->path);
			dst->copy_logged = 1;
		}
	}
	return smb_copy_reply(ctx, req, dst, status, out, sizeof(out));
}

static int smb_copy_chunks(struct smb2_context *ctx, const struct smb2_ioctl_request *req)
{
	const u8 *in = req->input;
	u8 out[12] = {0};
	if (req->max_output_response < sizeof(out)) return smb_copy_fail(ctx, req, SMB2_STATUS_INVALID_PARAMETER);
	u64 session_id = 0;
	smb2_get_session_id(ctx, &session_id);
	smb_open *dst = smb_handle(ctx, req->file_id), *src = NULL;
	if (!dst || dst->session_id != session_id) return smb_copy_fail(ctx, req, SMB2_STATUS_FILE_CLOSED);
	u32 count = 0, total = 0, rejected_len = 0;
	const char *limit_reason = "short request";
	if (!in || req->input_count < 32) goto limits;
	if (memcmp(in + sizeof(u64), (u8[16]){0}, 16))
		return smb_copy_fail(ctx, req, SMB2_STATUS_OBJECT_NAME_NOT_FOUND);
	u64 key;
	memcpy(&key, in, sizeof(key));
	for (int i = 0; key && i < SMB_MAX_OPEN; i++) {
		smb_open *h = &smb_files[i];
		if (h->used && h->ctx == ctx && h->session_id == session_id && h->copy_key == key) { src = h; break; }
	}
	if (!src) return smb_copy_fail(ctx, req, SMB2_STATUS_OBJECT_NAME_NOT_FOUND);
	if (!(dst->access & (SMB_DATA_WRITE | SMB2_FILE_APPEND_DATA)) ||
	    (req->ctl_code == SMB2_FSCTL_SRV_COPYCHUNK && !(dst->access & SMB_DATA_READ)))
		return smb_copy_fail(ctx, req, SMB2_STATUS_ACCESS_DENIED);
	int save = 0, from = src->copy_dev, to = smb_copy_dev(dst, &save);
	if (to < 0 || !strcasecmp(src->path, dst->path))
		return smb_copy_fail(ctx, req, SMB2_STATUS_INVALID_DEVICE_REQUEST);
	if (devices[to].kind == DEV_DVD) return smb_copy_fail(ctx, req, SMB2_STATUS_MEDIA_WRITE_PROTECTED);
	if (devices[from].kind == DEV_DVD && devices[to].kind == DEV_FLIPPY && !dst->split_move && !dst->split_done && !stage_owns(dst->path)) {
		/* The drive and the FlippyDrive share a bus: the disc is read to an SD card first and the file moved when the
		 * client closes the target (stage_impl.h). The target, opened on the FlippyDrive by the client, stands for
		 * the temp file from now on. A refusal is an error, not NOT_SUPPORTED, which would invite the client to send
		 * the copy through the PC (block by block over the shared bus). */
		if (dst->mode) smb_io_close(dst, 0);
		int r = stage_begin(src->path, dst->path, src->size);
		if (r) {
			log_smb(ctx, LV_COPY " %s -> %s refused: %s", src->path, dst->path, reason_text(r));
			return smb_copy_fail(ctx, req, r == STAGE_RESULT_ROOM ? SMB2_STATUS_DISK_FULL : SMB2_STATUS_IO_DEVICE_ERROR);
		}
		dst->size = dst->split_read = 0;
		dst->staged = 1;
		dst->split_off = 0;
		stage_wait_disc();
	}

	count = smb_le32(in + 24);
	limit_reason = "invalid chunk count";
	if (!count || count > SMB_COPY_CHUNKS || count != (req->input_count - 32) / 24 || (req->input_count - 32) % 24) goto limits;
	for (u32 i = 0; i < count; i++) {
		const u8 *chunk = in + 32 + i * 24;
		u64 target = smb_le64(chunk + 8);
		u32 len = smb_le32(chunk + 16);
		rejected_len = len;
		limit_reason = "invalid chunk length";
		if (!len || len > SMB_COPY_CHUNK) goto limits;
		limit_reason = "batch too large";
		if (len > SMB_COPY_BYTES - total) goto limits;
		limit_reason = "negative target offset";
		if (target > INT64_MAX && target != UINT64_MAX) goto limits;
		total += len;
	}

	if (save && (dst->delete_on_close || (dst->mode == 2 && dst->vf.virtual_failed) ||
	             (dst->copy_save_key ? dst->copy_save_key != key || dst->copy_save_size != src->size :
	                                  dst->mode == 2 && dst->vf.size)))
		return smb_copy_fail(ctx, req, SMB2_STATUS_INVALID_DEVICE_REQUEST);

	u64 end = dst->size, next = dst->copy_save_key ? dst->vf.size : 0;
	for (u32 i = 0; i < count; i++) {
		const u8 *chunk = in + 32 + i * 24;
		u64 off = smb_le64(chunk), target = smb_le64(chunk + 8);
		u32 len = smb_le32(chunk + 16);
		if (target == UINT64_MAX) target = end;
		if (off > UINT32_MAX - len || off + len > src->size)
			return smb_copy_reply(ctx, req, dst, SMB2_STATUS_INVALID_VIEW_SIZE, out, sizeof(out));
		if (target > UINT32_MAX - len) return smb_copy_reply(ctx, req, dst, SMB2_STATUS_DISK_FULL, out, sizeof(out));
		if (!(dst->access & SMB_DATA_WRITE) && target != end)
			return smb_copy_fail(ctx, req, SMB2_STATUS_ACCESS_DENIED);
		if (save) {
			if (off != next || target != next)
				return smb_copy_reply(ctx, req, dst, SMB2_STATUS_INVALID_VIEW_SIZE, out, sizeof(out));
			next += len;
		}
		/* FAT short names can alias long names. Equal offsets cannot overwrite a different source range. */
		if (from == to && target != off) return smb_copy_fail(ctx, req, SMB2_STATUS_NOT_SUPPORTED);
		if (target + len > end) end = target + len;
	}

	if (dst->staged == 1 && !dst->split_off && !save) {
		u64 at = smb_le64(in + 32);
		int in_order = at <= dst->split_read;
		for (u32 i = 0; i < count && in_order; i++) {
			const u8 *chunk = in + 32 + i * 24;
			in_order = smb_le64(chunk) == at && smb_le64(chunk + 8) == at;
			at += smb_le32(chunk + 16);
		}
		if (in_order) return smb_copy_split(ctx, req, src, dst, count, total, at);
		if (dst->split_move || dst->split_done) return smb_copy_fail(ctx, req, SMB2_STATUS_IO_DEVICE_ERROR);   /* the temp file is gone */
		dst->split_off = 1;
	}

	u32 done = 0, part = 0, written = 0, status = SMB2_STATUS_SUCCESS;
	int r = smb_io_open(src, 0, 0);
	if (!r) r = smb_io_open(dst, 1, save);
	if (r) return smb_copy_fail(ctx, req, smb_status(r));
	if (save) {
		dst->copy_save_key = key;
		if (src->size > dst->vf.mcap) {
			dst->vf.virtual_failed = 1;
			return smb_copy_fail(ctx, req, SMB2_STATUS_DISK_FULL);
		}
		dst->copy_save_size = src->size;
		dst->size = src->size;
	}
	smb_ra_drop(src);
	u32 checked = now_ms();
	for (; done < count; done++) {
		const u8 *chunk = in + 32 + done * 24;
		u32 off = (u32)smb_le64(chunk);
		u64 offset = smb_le64(chunk + 8);
		u32 target = offset == UINT64_MAX ? (u32)dst->size : (u32)offset;
		u32 len = smb_le32(chunk + 16);
		for (part = 0; part < len; ) {
			u32 n = len - part > IO_SIZE ? IO_SIZE : len - part;
			if (smb_copy_read(src, off + part, n) ||
			    v_write(&dst->vf, smb_sess.buf, n, target + part)) {
				if (save) dst->vf.virtual_failed = 1;
				status = SMB2_STATUS_IO_DEVICE_ERROR;
				goto reply;
			}
			part += n;
			written += n;
			if ((u64)target + part > dst->size) dst->size = (u64)target + part;
			xfer_touch(src->xfer);
			xfer_touch(dst->xfer);
			smb_wait_tick();
			/* a batch from the disc can take several seconds: a client whose connection reset (or that closed it
			 * after the interim answer, which then brings a reset) ends the copy here, not at the next request */
			if (now_ms() - checked >= 500) {
				checked = now_ms();
				if (conn_broken(smb2_get_fd(ctx))) {
					log_smb(ctx, LV_COPY " %s -> %s cancelled: %s", src->path, dst->path, reason_text(COPY_RESULT_GONE));
					if (save) dst->vf.virtual_failed = 1;
					status = SMB2_STATUS_CANCELLED;
					goto reply;
				}
			}
		}
		part = 0;
	}
reply:
	if (written) {
		dst->mtime = time(NULL);
		smb_dc_forget();
		if (!dst->copy_logged) {
			log_smb(ctx, LV_COPY " on the console: %s -> %s", src->path, dst->path);
			dst->copy_logged = 1;
		}
	}
	put_le32(out, done);
	put_le32(out + 4, part);
	put_le32(out + 8, written);
	return smb_copy_reply(ctx, req, dst, status, out, sizeof(out));
limits:
	{
		int client = smb_client_slot(ctx);
		if (client >= 0 && !smb_copy_limits_seen[client]) {
			char batch[24], so_far[24], chunk[24];
			smb_copy_limits_seen[client] = 1;
			log_smb(ctx, "client %d CopyChunk limits: %s (%u chunks, %s accepted in request, next chunk %s; batch limit %s)",
			        client + 1, limit_reason, count, fmt_size(so_far, total), fmt_size(chunk, rejected_len), fmt_size(batch, SMB_COPY_BYTES));
		}
	}
	put_le32(out, SMB_COPY_CHUNKS);
	put_le32(out + 4, SMB_COPY_CHUNK);
	put_le32(out + 8, SMB_COPY_BYTES);
	return smb_copy_reply(ctx, req, dst, SMB2_STATUS_INVALID_PARAMETER, out, sizeof(out));
}

static int smb_ioctl_run(struct smb2_server *srv, struct smb2_context *smb2, struct smb2_ioctl_request *req, struct smb2_ioctl_reply *rep)
{
	if (req->flags & SMB2_0_IOCTL_IS_FSCTL) {
		smb_copy_trace(smb2, req->ctl_code, 0);
		switch (req->ctl_code) {
		case SMB2_FSCTL_SRV_REQUEST_RESUME_KEY: return smb_copy_key(smb2, req);
		case SMB2_FSCTL_SRV_COPYCHUNK:
		case SMB2_FSCTL_SRV_COPYCHUNK_WRITE: return smb_copy_chunks(smb2, req);
		case FSCTL_OFFLOAD_READ:
		case FSCTL_OFFLOAD_WRITE: return smb_copy_fail(smb2, req, SMB2_STATUS_NOT_SUPPORTED);
		}
	}
	if (req->ctl_code == SMB2_FSCTL_PIPE_TRANSCEIVE) {
		smb_open *h = smb_handle(smb2, req->file_id);
		if (!h || !h->pipe) return smb_fail(smb2, SMB2_IOCTL, SMB2_STATUS_INVALID_DEVICE_REQUEST);
		if (smb_pipe_write(h, req->input, req->input_count)) return smb_fail(smb2, SMB2_IOCTL, SMB2_STATUS_INSUFFICIENT_RESOURCES);
		memset(rep, 0, sizeof(*rep));
		rep->ctl_code = req->ctl_code;
		memcpy(rep->file_id, req->file_id, SMB2_FD_SIZE);
		free(smb_scratch);
		smb_scratch = h->pout;
		rep->output = h->pout;
		rep->output_count = h->poutlen;
		h->pout = NULL;
		h->poutlen = 0;
		return 0;
	}
	if (req->ctl_code == SMB2_FSCTL_DFS_GET_REFERRALS || req->ctl_code == SMB2_FSCTL_DFS_GET_REFERRALS_EX)
		return smb_fail(smb2, SMB2_IOCTL, SMB2_STATUS_FS_DRIVER_REQUIRED);
	return smb_fail(smb2, SMB2_IOCTL, SMB2_STATUS_NOT_SUPPORTED);
}

/* An SMB operation running, or one that finished less than a minute ago, or a file open for writing, keeps an
 * automatic update away (update_busy): the restart would drop a card or save held in RAM until the handle is closed */
static void smb_op_begin(void) { atomic_fetch_add(&smb_ops, 1); smb_last_op = now_ms() | 1; }
static void smb_op_end(void) { smb_last_op = now_ms() | 1; atomic_fetch_sub(&smb_ops, 1); }
static void smb_op_begin_cmd(struct smb2_context *smb2, int cmd) { smb_op_begin(); smb_wait_begin(smb2, cmd); }
static void smb_op_end_cmd(void) { smb_wait_end(); smb_op_end(); }
static int smb_ioctl(struct smb2_server *srv, struct smb2_context *smb2, struct smb2_ioctl_request *req, struct smb2_ioctl_reply *rep)
{ smb_op_begin_cmd(smb2, SMB2_IOCTL); int r = smb_ioctl_run(srv, smb2, req, rep); smb_op_end_cmd(); return r; }
static int smb_create(struct smb2_server *srv, struct smb2_context *smb2, struct smb2_create_request *req, struct smb2_create_reply *rep)
{ smb_op_begin_cmd(smb2, SMB2_CREATE); int r = smb_create_run(srv, smb2, req, rep); smb_op_end_cmd(); return r; }
static int smb_close(struct smb2_server *srv, struct smb2_context *smb2, struct smb2_close_request *req, struct smb2_close_reply *rep)
{ smb_op_begin_cmd(smb2, SMB2_CLOSE); int r = smb_close_run(srv, smb2, req, rep); smb_op_end_cmd(); return r; }
static int smb_read(struct smb2_server *srv, struct smb2_context *smb2, struct smb2_read_request *req, struct smb2_read_reply *rep)
{ smb_op_begin_cmd(smb2, SMB2_READ); int r = smb_read_run(srv, smb2, req, rep); smb_op_end_cmd(); return r; }
static int smb_write(struct smb2_server *srv, struct smb2_context *smb2, struct smb2_write_request *req, struct smb2_write_reply *rep)
{
	smb_op_begin_cmd(smb2, SMB2_WRITE);
#ifdef GCREMOTE_HOST
	if (getenv("GCREMOTE_TEST_SMB_WRITE_MS")) usleep(atoi(getenv("GCREMOTE_TEST_SMB_WRITE_MS")) * 1000);   /* a slow write */
#endif
	int r = smb_write_run(srv, smb2, req, rep);
	smb_op_end_cmd();
	return r;
}

static int smb_query_dir(struct smb2_server *srv, struct smb2_context *smb2, struct smb2_query_directory_request *req, struct smb2_query_directory_reply *rep)
{ smb_wait_begin(smb2, SMB2_QUERY_DIRECTORY); int r = smb_query_dir_run(srv, smb2, req, rep); smb_wait_end(); return r; }   /* listing /disc can wait for the drive to spin up */

static struct smb2_server_request_handlers smb_handlers = {
	.destruction_event = smb_destroyed,
	.authorize_user = smb_authorize,
	.session_established = smb_established,
	.logoff_cmd = smb_logoff,
	.tree_connect_cmd = smb_tree_connect,
	.tree_disconnect_cmd = smb_tree_disconnect,
	.create_cmd = smb_create,
	.close_cmd = smb_close,
	.flush_cmd = smb_flush,
	.read_cmd = smb_read,
	.write_cmd = smb_write,
	.lock_cmd = smb_lock,
	.ioctl_cmd = smb_ioctl,
	.cancel_cmd = smb_ok,
	.echo_cmd = smb_ok,
	.query_directory_cmd = smb_query_dir,
	.change_notify_cmd = smb_notify,
	.query_info_cmd = smb_query_info,
	.set_info_cmd = smb_set_info,
};

/* clients like rclone open several connections; each takes one of the console's 16 sockets */
static void smb_new_client(struct smb2_context *smb2, void *arg)
{
	int free_slot = -1, quiet = -1;
	for (int i = 0; i < SMB_MAX_CLIENTS; i++) {
		if (!smb_ctx[i]) free_slot = i;
		else if (now_ms() - smb_seen[i] > SMB_QUIET_MS && (quiet < 0 || smb_seen[i] < smb_seen[quiet])) quiet = i;
	}
	if (free_slot < 0 && quiet >= 0) {        /* a client that vanished without closing: its slot goes to the new one */
		smb2_close_context(smb_ctx[quiet]);
		smb_drop_client(quiet);
		free_slot = quiet;
	}
	if (free_slot < 0 || quitting || sockets_in_use() + 1 > SOCKET_LIMIT) { smb2_close_context(smb2); return; }
	smb_ctx[free_slot] = smb2;
	smb_seen[free_slot] = now_ms();
	smb_conns++;
	smb2_set_version(smb2, SMB2_VERSION_ANY);
}

static void smb_activity(struct smb2_server *srv, fd_set *rfds, fd_set *wfds)
{
	for (int i = 0; i < SMB_MAX_CLIENTS; i++)
		if (smb_ctx[i] && smb2_get_fd(smb_ctx[i]) >= 0 && FD_ISSET(smb2_get_fd(smb_ctx[i]), rfds)) smb_seen[i] = now_ms();
}

static void *smb_thread(void *arg)
{
	smb_running = 1;
	int r = smb2_serve_port(&smb_srv, 2, smb_new_client, NULL);
	if (r) log_err(LS_SMB, "server stopped: %s", smb_srv.error[0] ? smb_srv.error : strerror(-r));
	for (int i = 0; i < SMB_MAX_OPEN; i++) if (smb_files[i].used) smb_release(&smb_files[i], 1);
	smb_running = 0;
	return NULL;
}

static void smb_start(void)
{
	smb_sess.id = MAX_SESSIONS + MAX_SSH + 1;
	smb_sess.svc = "SMB";
	smb_sess.buf = memalign(32, IO_SIZE);
	smb_sess.fi = memalign(32, sizeof(flippyfileinfo));
	smb_sess.fi2 = memalign(32, sizeof(flippyfileinfo));
	if (!smb_sess.buf || !smb_sess.fi || !smb_sess.fi2) { log_err(LS_SMB, "out of memory"); return; }
	memset(&smb_srv, 0, sizeof(smb_srv));
	smb_srv.handlers = &smb_handlers;
	smb_srv.extra_service = smb_activity;
	smb_srv.port = SMB_PORT;
	smb_srv.signing_enabled = 1;
	smb_srv.allow_anonymous = !ssh_password[0] && cfg.smb_guest;
	smb_srv.max_transact_size = 65536;
	smb_srv.max_read_size = SMB_IO_MAX;
	smb_srv.max_write_size = SMB_IO_MAX;
	memcpy(smb_srv.guid, "gcremote-smb-srv", 16);
	snprintf(smb_srv.hostname, sizeof(smb_srv.hostname), "%s", host_name);
	lwp_t th;
	if (!start_thread(&th, smb_thread, NULL, 128 * 1024, "the SMB server")) log_info(LS_SMB, "ready");
}

static void smb_stop(void)
{
	smb_srv.stop_requested = 1;
}
