/*
 * pcbackup_impl.h - copies every new save backup to a share on a PC or NAS ([backup] in
 * config.ini), included into main.c after smb_impl.h. Copies that fail wait in
 * .gcremote/backups/pc-pending and are tried again later.
 */

#define PCB_PENDING "backups/pc-pending"

static atomic_int pcb_due;                     /* a new backup waits to be copied */
static char pcb_last[96] = "not set up";

typedef struct { char server[96], share[96], path[256], user[64], password[64]; } pcb_target;

/* "\\pc\share\folder", "//pc/share/folder" or "smb://pc/share/folder"; a port may follow the name */
static int pcb_config(pcb_target *t)
{
	char *text = malloc(CONF_MAX), v[256];
	memset(t, 0, sizeof(*t));
	if (!text) return -1;
	int ok = conf_text(text, CONF_MAX) >= 0 && !ini_get(text, "backup", "target", v, sizeof(v)) && v[0];
	if (ok) {
		ini_get(text, "backup", "user", t->user, sizeof(t->user));
		ini_get(text, "backup", "password", t->password, sizeof(t->password));
	}
	free(text);
	if (!ok) return -1;
	char *p = v;
	for (char *q = p; *q; q++) if (*q == '\\') *q = '/';
	if (!strncasecmp(p, "smb://", 6)) p += 6;
	while (*p == '/') p++;
	char *sl = strchr(p, '/');
	if (!sl) return -1;
	snprintf(t->server, sizeof(t->server), "%.*s", (int)(sl - p), p);
	p = sl + 1;
	sl = strchr(p, '/');
	snprintf(t->share, sizeof(t->share), "%.*s", sl ? (int)(sl - p) : (int)strlen(p), p);
	snprintf(t->path, sizeof(t->path), "%s", sl ? sl + 1 : "");
	int n = strlen(t->path);
	while (n && t->path[n - 1] == '/') t->path[--n] = 0;
	return t->server[0] && t->share[0] ? 0 : -1;
}

/* a Windows PC name, asked for by broadcast (NetBIOS name query); 0 if nobody answers */
static u32 nb_lookup(const char *name)
{
	u8 q[50], a[512];
	u16 id = (u16)gettime();
	memset(q, 0, sizeof(q));
	q[0] = id >> 8; q[1] = id; q[2] = 0x01; q[3] = 0x10;            /* query, broadcast */
	q[5] = 1;
	q[12] = 32;
	nb_encode(name, 0x00, q + 13);
	q[46] = 0; q[47] = 0x20; q[48] = 0; q[49] = 1;                   /* NB, IN */
	s32 s = udp_open(0);
	if (s < 0) return 0;
	int one = 1;
	net_setsockopt(s, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
	struct sockaddr_in to;
	memset(&to, 0, sizeof(to));
	to.sin_family = AF_INET;
	to.sin_port = htons(NBNS_PORT);
	to.sin_addr.s_addr = INADDR_BROADCAST;
	u32 ip = 0;
	for (int tries = 0; tries < 3 && !ip; tries++) {
		net_sendto(s, q, sizeof(q), 0, (struct sockaddr *)&to, sizeof(to));
		u64 t0 = gettime();
		while (!ip && diff_msec(t0, gettime()) < 700) {
			fd_set rf;
			FD_ZERO(&rf);
			FD_SET(s, &rf);
			struct timeval tv = { 0, 100000 };
			if (net_select(s + 1, &rf, NULL, NULL, &tv) <= 0) continue;
			int n = net_recvfrom(s, a, sizeof(a), 0, NULL, NULL);
			if (n >= 62 && a[0] == q[0] && a[1] == q[1] && (a[2] & 0x80) && a[7] >= 1) memcpy(&ip, a + 58, 4);
		}
	}
	udp_close_bg(s);
	return ip;
}

/* the server part with the name turned into an address (libsmb2 cannot look names up here) */
static int pcb_resolve(const char *server, char *out, int max)
{
	char host[96];
	const char *port = strchr(server, ':');
	snprintf(host, sizeof(host), "%.*s", port ? (int)(port - server) : (int)strlen(server), server);
	u32 ip = inet_addr(host);
	if (ip == INADDR_NONE) ip = dns_lookup(host);
	if (!ip || ip == INADDR_NONE) ip = nb_lookup(host);
	if (!ip || ip == INADDR_NONE) return -1;
	struct in_addr in = { ip };
	char dotted[20];
	inet_ntoa_r(in, dotted, sizeof(dotted));
	snprintf(out, max, "%s%s", dotted, port ? port : "");
	return 0;
}

/* copies one card file to the share, keeping its place under backups/; NULL when it worked */
static const char *pcb_copy(struct smb2_context *smb2, const pcb_target *t, const char *card_path)
{
	const char *rel = strstr(card_path, "/backups/");
	if (!rel) return "not a backup";
	rel += 9;
	u32 len;
	u8 *data = web_slurp(card_path, 16 << 20, &len);
	if (!data) return "cannot read the backup";
	char remote[512], dir[512];
	snprintf(remote, sizeof(remote), "%s%s%s", t->path, t->path[0] ? "/" : "", rel);
	for (char *p = remote; (p = strchr(p, '/')); p++) {                /* make the folders on the way */
		snprintf(dir, sizeof(dir), "%.*s", (int)(p - remote), remote);
		smb2_mkdir(smb2, dir);
	}
	const char *err = NULL;
	struct smb2fh *fh = smb2_open(smb2, remote, O_WRONLY | O_CREAT | O_TRUNC);
	if (!fh) err = smb2_get_error(smb2);
	for (u32 off = 0; !err && off < len; ) {
		int n = smb2_write(smb2, fh, data + off, len - off > 65536 ? 65536 : len - off);
		if (n <= 0) err = smb2_get_error(smb2);
		else off += n;
	}
	if (fh) smb2_close(smb2, fh);
	free(data);
	return err;
}

/* works through the pending list; returns how many are still waiting */
static int pcb_run(void)
{
	pcb_target t;
	if (pcb_config(&t)) { snprintf(pcb_last, sizeof(pcb_last), "not set up"); return 0; }
	char *list = malloc(CONF_MAX);
	int n = list ? conf_read(PCB_PENDING, (u8 *)list, CONF_MAX - 1) : -1;
	if (n <= 0) { free(list); return 0; }
	list[n] = 0;
	char server[128];
	struct smb2_context *smb2 = NULL;
	const char *err = NULL;
	if (pcb_resolve(t.server, server, sizeof(server))) err = "cannot find the PC";
	else if (sockets_in_use() + 1 > SOCKET_LIMIT) err = "no free network socket";
	else if (!(smb2 = smb2_init_context())) err = "out of memory";
	else {
		smb2_set_timeout(smb2, 20);                         /* a PC that stops answering must not hold this thread (names, clock, updates) for ever */
		smb2_set_security_mode(smb2, SMB2_NEGOTIATE_SIGNING_ENABLED);
		if (t.password[0]) smb2_set_password(smb2, t.password);
		if (smb2_connect_share(smb2, server, t.share, t.user[0] ? t.user : "gamecube") < 0) {
			static char why[96];                            /* the message lives in smb2, which goes away below */
			snprintf(why, sizeof(why), "%s", smb2_get_error(smb2));
			err = why;
		}
	}
	/* what was finished (copied, or its file is gone for good) goes into fin as "\nline\n"; the list is rewritten at the end from what is in
	 * the file by then, minus those: an entry added by a backup while the copies ran stays */
	char *fin = malloc(CONF_MAX + 2);
	int f = 0, waiting = 0, done = 0;
	if (fin) fin[f++] = '\n';
	for (char *line = strtok(list, "\n"); line && fin; line = strtok(NULL, "\n")) {
		const char *e = err ? err : pcb_copy(smb2, &t, line);
		int gone = e && (!strcmp(e, "not a backup") || (!strcmp(e, "cannot read the backup") && !v_exists(line)));
		if (e && !gone) { waiting++; if (!err) log_warn(LS_PCBACKUP, "%s failed: %s", line, e); }
		else {
			if (gone) log_warn(LS_PCBACKUP, "%s is not there any more, taken off the list", line);
			else done++;
			if (f + (int)strlen(line) + 2 < CONF_MAX) f += snprintf(fin + f, CONF_MAX + 2 - f, "%s\n", line);
		}
	}
	if (smb2) { smb2_disconnect_share(smb2); smb2_destroy_context(smb2); }
	if (fin) {
		ST_LOCK();
		char *cur = malloc(CONF_MAX), *keep = malloc(CONF_MAX);
		int cn = cur ? conf_read(PCB_PENDING, (u8 *)cur, CONF_MAX - 1) : -1, k = 0;
		if (keep && cn >= 0) {
			cur[cn] = 0;
			waiting = 0;
			for (char *line = strtok(cur, "\n"); line; line = strtok(NULL, "\n")) {
				char probe[PATH_MAX_LEN + 4];
				snprintf(probe, sizeof(probe), "\n%s\n", line);
				if (strstr(fin, probe)) continue;
				k += snprintf(keep + k, CONF_MAX - k, "%s\n", line);
				waiting++;
			}
			if (k) conf_write(PCB_PENDING, (const u8 *)keep, k);
			else conf_remove(PCB_PENDING);
		}
		free(cur);
		free(keep);
		ST_UNLOCK();
	}
	free(fin);
	free(list);
	if (err) snprintf(pcb_last, sizeof(pcb_last), "%.60s: %d waiting", err, waiting);
	else snprintf(pcb_last, sizeof(pcb_last), "copied %d%s", done, waiting ? ", some failed" : "");
	if (done) log_info(LS_PCBACKUP, "%d copied to %s", done, t.server);
	return waiting;
}

/* backup_save() calls this for every new backup. The list is read, extended and written back under st_lock, as pcb_run does at its end. */
static void pcb_queue(const char *card_path)
{
	pcb_target t;
	if (pcb_config(&t)) return;
	char *list = malloc(CONF_MAX);
	if (!list) return;
	ST_LOCK();
	int n = conf_read(PCB_PENDING, (u8 *)list, CONF_MAX - 300);
	if (n < 0) n = 0;
	list[n] = 0;
	size_t add = strlen(card_path) + 1;
	if ((size_t)n + add >= CONF_MAX - 16) {                       /* full: what is gone from the card goes first */
		char *pruned = malloc(CONF_MAX);
		int k = 0;
		for (char *line = strtok(list, "\n"); pruned && line; line = strtok(NULL, "\n"))
			if (v_exists(line)) k += snprintf(pruned + k, CONF_MAX - k, "%s\n", line);
		if (pruned) { memcpy(list, pruned, k); n = k; list[n] = 0; }
		free(pruned);
	}
	if ((size_t)n + add >= CONF_MAX - 16) {
		ST_UNLOCK();
		log_warn(LS_PCBACKUP, "the list of backups that wait for the PC is full, %s is not on it", card_path);
		free(list);
		return;
	}
	n += snprintf(list + n, CONF_MAX - n, "%s\n", card_path);
	conf_write(PCB_PENDING, (const u8 *)list, n);
	ST_UNLOCK();
	free(list);
	pcb_due = 1;
}

static void cmd_backup(cmdctx *c)
{
	pcb_target t;
	if (pcb_config(&t)) { term_puts(c->t, "No PC set up. In config.ini: [backup] target = \\\\pc\\share\\folder (and user, password)\n"); return; }
	if (c->argc > 1 && !strcmp(c->argv[1], "now")) { pcb_run(); term_printf(c->t, "%s\n", pcb_last); return; }
	term_printf(c->t, "PC backups go to \\\\%s\\%s\\%s\nLast: %s\n(backup now tries the waiting ones straight away)\n", t.server, t.share, t.path, pcb_last);
}
