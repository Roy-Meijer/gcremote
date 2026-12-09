/*
 * netextra_impl.h - NTP clock sync and NetBIOS name answers, included into main.c after ssh_impl.h.
 * libogc2 has no DNS resolver or multicast, so a tiny DNS query and NetBIOS (UDP 137) are used.
 */

#define NTP_PORT     123
#define NBNS_PORT    137
#define DIFF_1900_1970 2208988800u
#define DIFF_1970_2000 946684800u

u32 __SYS_GetRTC(u32 *rtc);
void __SYS_SetPosixTime(s64 time);

static char host_name[16] = "gamecube";
static int tz_minutes = 60, tz_eu = 1;   /* used when the online lookup fails: Central Europe */
static int tz_auto = 1;                  /* [clock] timezone = auto: looked up online at every clock sync */
static char tz_name[40];                 /* the zone the lookup found */
static int tz_lookup(void);              /* https_impl.h */
static u32 clock_synced;            /* now_ms() when the clock was last set from the internet, 0 = never */
static char clock_source[48] = "the console's own clock";
static u32 dns_server;               /* network order; the DHCP gateway usually answers DNS */

/* ---------- settings from config.ini ---------- */

static void conf_apply_name(const char *v)
{
	int k = 0;
	char n[16];
	for (int i = 0; v[i] && k < 15; i++) if (isalnum((unsigned char)v[i]) || v[i] == '-') n[k++] = tolower((unsigned char)v[i]);
	n[k] = 0;
	if (k) snprintf(host_name, sizeof(host_name), "%s", n);
}

/* "+1", "-5", "+5:30" (hours) or the old "+60" (minutes), "eu" anywhere = European summer time */
static int tz_parse(const char *v, int *mins, int *eu, int old_minutes)
{
	while (*v == ' ') v++;
	if (*v != '+' && *v != '-' && !isdigit((unsigned char)*v)) return -1;
	int m = atoi(v);
	const char *colon = strchr(v, ':');
	if (colon) m = m * 60 + (*v == '-' ? -1 : 1) * atoi(colon + 1);
	else if (abs(m) <= 14) m *= 60;
	else if (!old_minutes) return -1;
	if (abs(m) > 14 * 60 || m % 15) return -1;
	*mins = m;
	*eu = strstr(v, "eu") != NULL;
	return 0;
}

static void tz_text(int mins, int eu, char *out, int max)
{
	int a = abs(mins);
	if (a % 60) snprintf(out, max, "%c%d:%02d%s", mins < 0 ? '-' : '+', a / 60, a % 60, eu ? " eu" : "");
	else snprintf(out, max, "%c%d%s", mins < 0 ? '-' : '+', a / 60, eu ? " eu" : "");
}

static void conf_apply_timezone(const char *v)
{
	while (*v == ' ') v++;
	tz_auto = !strncasecmp(v, "auto", 4);
	if (!tz_auto) tz_parse(v, &tz_minutes, &tz_eu, 1);
}

/* ---------- local time ---------- */

/* last Sunday of a month, as a day number since 1970 */
static int last_sunday(int year, int month)
{
	struct tm t = { 0 };
	t.tm_year = year - 1900;
	t.tm_mon = month;                     /* the 1st of the next month */
	t.tm_mday = 1;
	time_t first = mktime(&t) - 86400;    /* back to the last day of the month (mktime: the console has no TZ) */
	struct tm d;
	gmtime_r(&first, &d);
	return (int)(first / 86400) - d.tm_wday;
}

/* UTC -> local seconds since 1970 */
static u32 to_local(u32 utc)
{
	u32 local = utc + tz_minutes * 60;
	if (tz_eu) {                          /* EU: summer time from the last Sunday of March to the last Sunday of October, 01:00 UTC */
		time_t tt = utc;
		struct tm u;
		gmtime_r(&tt, &u);
		u32 start = last_sunday(u.tm_year + 1900, 3) * 86400u + 3600;
		u32 end = last_sunday(u.tm_year + 1900, 10) * 86400u + 3600;
		if (utc >= start && utc < end) local += 3600;
	}
	return local;
}

/* sets the running clock and the GameCube's saved clock (SRAM counter bias) */
static void clock_set_local(u32 local_unix, const char *source)
{
#ifndef GCREMOTE_HOST
	__SYS_SetPosixTime(secs_to_ticks((u64)local_unix));
	u32 rtc;
	if (__SYS_GetRTC(&rtc) == 1) SYS_SetCounterBias((local_unix - DIFF_1970_2000) - rtc);
#endif
	clock_synced = now_ms() ? now_ms() : 1;
	log_warning_resolved(WARN_CLOCK);
	snprintf(clock_source, sizeof(clock_source), "%s", source);
	time_t t = local_unix;
	struct tm m;
	gmtime_r(&t, &m);
	log_info(LS_CLOCK, "set to %04d-%02d-%02d %02d:%02d:%02d (%s)", m.tm_year + 1900, m.tm_mon + 1, m.tm_mday, m.tm_hour, m.tm_min, m.tm_sec, source);
}

/* ---------- tiny UDP helpers ---------- */

static s32 udp_open(u16 port)
{
	s32 s = net_socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
	if (s < 0) return -1;
	if (port) {
		struct sockaddr_in a;
		memset(&a, 0, sizeof(a));
		a.sin_family = AF_INET;
		a.sin_port = htons(port);
		a.sin_addr.s_addr = INADDR_ANY;
		if (net_bind(s, (struct sockaddr *)&a, sizeof(a))) { net_close(s); return -1; }
	} else atomic_fetch_add(&bg_sockets, 1);                           /* a short lived one of the background work: counted until udp_close_bg */
	return s;
}

static void udp_close_bg(s32 s)
{
	net_close(s);
	atomic_fetch_sub(&bg_sockets, 1);
}

/* send, then wait up to ms for one reply from that address; returns its length or -1 */
static int udp_ask(s32 s, u32 ip, u16 port, const void *q, int qlen, void *ans, int max, int ms)
{
	struct sockaddr_in to;
	memset(&to, 0, sizeof(to));
	to.sin_family = AF_INET;
	to.sin_port = htons(port);
	to.sin_addr.s_addr = ip;
	if (net_sendto(s, q, qlen, 0, (struct sockaddr *)&to, sizeof(to)) < 0) return -1;
	u64 t0 = gettime();
	while ((int)diff_msec(t0, gettime()) < ms) {
		fd_set rf;
		FD_ZERO(&rf);
		FD_SET(s, &rf);
		int left = ms - (int)diff_msec(t0, gettime());
		struct timeval tv = { left / 1000, (left % 1000) * 1000 };
		if (left <= 0 || net_select(s + 1, &rf, NULL, NULL, &tv) <= 0) break;
		struct sockaddr_in from;
		socklen_t fl = sizeof(from);
		int n = net_recvfrom(s, ans, max, 0, (struct sockaddr *)&from, &fl);
		if (n > 0 && from.sin_addr.s_addr == ip) return n;
	}
	return -1;
}

/* DNS A record lookup; 0 if none */
static u32 dns_lookup(const char *name)
{
	if (!dns_server) return 0;
	u8 q[300], a[512];
	int n = 0;
	u16 id = (u16)gettime();
	q[n++] = id >> 8; q[n++] = id; q[n++] = 1; q[n++] = 0;           /* recursion desired */
	q[n++] = 0; q[n++] = 1; memset(q + n, 0, 6); n += 6;             /* one question */
	for (const char *p = name; *p; ) {
		const char *dot = strchr(p, '.');
		int l = dot ? dot - p : (int)strlen(p);
		if (l > 63 || n + l + 6 > (int)sizeof(q)) return 0;
		q[n++] = l;
		memcpy(q + n, p, l);
		n += l;
		p += l + (dot ? 1 : 0);
	}
	q[n++] = 0;
	q[n++] = 0; q[n++] = 1; q[n++] = 0; q[n++] = 1;                  /* type A, class IN */
	s32 s = udp_open(0);
	if (s < 0) return 0;
	int r = -1;
	for (int t = 0; t < 3 && (r < 12 || a[0] != q[0] || a[1] != q[1]); t++)   /* a router drops a query now and then or is slow on a name it */
		r = udp_ask(s, dns_server, 53, q, n, a, sizeof(a), 2000);              /* has to look up itself: asked three times, 2 s each */
	udp_close_bg(s);
	if (r < 12 || a[0] != q[0] || a[1] != q[1] || (a[3] & 15)) return 0;
	int answers = a[6] << 8 | a[7], i = n;                           /* the question comes back first */
	for (int k = 0; k < answers && i + 12 <= r; k++) {
		if ((a[i] & 0xC0) == 0xC0) i += 2;
		else { while (i < r && a[i]) i += a[i] + 1; i++; }
		if (i + 10 > r) break;
		int type = a[i] << 8 | a[i + 1], rdlen = a[i + 8] << 8 | a[i + 9];
		i += 10;
		if (type == 1 && rdlen == 4 && i + 4 <= r) { u32 ip; memcpy(&ip, a + i, 4); return ip; }
		i += rdlen;
	}
	return 0;
}

/* ---------- NTP ---------- */

static int ntp_query(u32 ip, u16 port, u32 *utc)
{
	u8 q[48] = { 0x23 }, a[64];                                      /* version 4, client */
	s32 s = udp_open(0);
	if (s < 0) return -1;
	int n = udp_ask(s, ip, port, q, sizeof(q), a, sizeof(a), 2500);
	udp_close_bg(s);
	if (n < 48 || (a[0] & 7) != 4) return -1;                         /* mode 4 = server */
	u32 secs = (u32)a[40] << 24 | a[41] << 16 | a[42] << 8 | a[43];
	if (secs < DIFF_1900_1970 + DIFF_1970_2000) return -1;            /* nonsense */
	*utc = secs - DIFF_1900_1970;
	return 0;
}

/* tries the configured way to reach a time server; 0 when the clock was set */
static int clock_sync(void)
{
	u32 utc = 0;
	const char *used = NULL;
#ifdef GCREMOTE_HOST
	const char *test = getenv("GCREMOTE_TEST_NTP");
	if (test && !ntp_query(htonl(INADDR_LOOPBACK), atoi(test), &utc)) used = "test time server";
#else
	static const char *names[] = { "pool.ntp.org", "time.cloudflare.com", "time.google.com" };
	for (unsigned i = 0; i < 3 && !used; i++) {
		u32 ip = dns_lookup(names[i]);
		if (ip && !ntp_query(ip, NTP_PORT, &utc)) used = names[i];
	}
	/* no DNS answer: well-known fixed addresses */
	static const char *fixed[] = { "162.159.200.1", "216.239.35.0" };
	for (unsigned i = 0; i < 2 && !used; i++)
		if (!ntp_query(inet_addr(fixed[i]), NTP_PORT, &utc)) used = fixed[i];
#endif
	if (!used) { log_warning(WARN_CLOCK, LS_CLOCK, "no time server answered"); return -1; }
	if (tz_auto) tz_lookup();
	char src[48];
	snprintf(src, sizeof(src), "internet, %s", used);
	clock_set_local(to_local(utc), src);
	return 0;
}

/* ---------- NetBIOS name answers ---------- */

/* NetBIOS first-level encoding of a 16-byte name: every byte becomes two letters 'A'+nibble */
static void nb_encode(const char *name, u8 suffix, u8 out[32])
{
	char n[16];
	memset(n, ' ', 15);
	for (int i = 0; i < 15 && name[i]; i++) n[i] = toupper((unsigned char)name[i]);
	n[15] = suffix;
	for (int i = 0; i < 16; i++) { out[2 * i] = 'A' + ((u8)n[i] >> 4); out[2 * i + 1] = 'A' + ((u8)n[i] & 15); }
}

/* answers one name query if one comes within ms milliseconds (background thread, main.c) */
static void nbns_poll(s32 s, u32 ms)
{
	u8 q[600], r[128];
	{
		fd_set rf;
		FD_ZERO(&rf);
		FD_SET(s, &rf);
		struct timeval tv = { ms / 1000, (ms % 1000) * 1000 };
		if (net_select(s + 1, &rf, NULL, NULL, &tv) <= 0) return;
		struct sockaddr_in from;
		socklen_t fl = sizeof(from);
		int n = net_recvfrom(s, q, sizeof(q), 0, (struct sockaddr *)&from, &fl);
		gcremote_entropy_add((u32)gettime() ^ from.sin_addr.s_addr);
		/* a name query: opcode 0, one question, 32-byte encoded name, type NB (0x20), class IN */
		if (n < 12 + 34 + 4 || (q[2] & 0xF8) != 0 || q[5] != 1 || q[12] != 32) return;
		if (q[12 + 34] != 0 || q[12 + 35] != 0x20) return;              /* only NB queries (not node status) */
		u8 want0[32], want20[32];
		nb_encode(host_name, 0x00, want0);
		nb_encode(host_name, 0x20, want20);
		if (memcmp(q + 13, want0, 32) && memcmp(q + 13, want20, 32)) return;
		/* positive answer: id, flags 0x8500, 0 questions, 1 answer: name, NB, IN, TTL 300, 6 bytes: flags + our address */
		int k = 0;
		r[k++] = q[0]; r[k++] = q[1]; r[k++] = 0x85; r[k++] = 0x00;
		r[k++] = 0; r[k++] = 0; r[k++] = 0; r[k++] = 1; r[k++] = 0; r[k++] = 0; r[k++] = 0; r[k++] = 0;
		memcpy(r + k, q + 12, 34); k += 34;
		r[k++] = 0; r[k++] = 0x20; r[k++] = 0; r[k++] = 1;
		r[k++] = 0; r[k++] = 0; r[k++] = 0x01; r[k++] = 0x2C;
		r[k++] = 0; r[k++] = 6; r[k++] = 0; r[k++] = 0;
		u32 me = inet_addr(localip);
		memcpy(r + k, &me, 4); k += 4;
		net_sendto(s, r, k, 0, (struct sockaddr *)&from, fl);
	}
}

static void netextra_start(const char *gateway)
{
	dns_server = inet_addr(cfg.dns[0] ? cfg.dns : gateway);
	if (cfg.netbios) log_info(LS_HOSTNAME, "%s (Windows: \\\\%s)", host_name, host_name);
}

/* ---------- shell commands: date, hostname ---------- */

static void cmd_date(term *t, int argc, char **argv)
{
	if (argc >= 2 && !strcmp(argv[1], "sync")) {
		term_puts(t, "Asking a time server...\n");
		if (clock_sync()) term_err(t, "%s", "No time server answered. Is the console online?\n");
	} else if (argc >= 4 && !strcmp(argv[1], "set")) {
		struct tm m = { 0 };
		int Y, M, D, h, mi, sec = 0;
		if (sscanf(argv[2], "%d-%d-%d", &Y, &M, &D) != 3 || sscanf(argv[3], "%d:%d:%d", &h, &mi, &sec) < 2) {
			term_err(t, "%s", "usage: date set YYYY-MM-DD HH:MM[:SS]   (local time)\n");
			return;
		}
		m.tm_year = Y - 1900; m.tm_mon = M - 1; m.tm_mday = D; m.tm_hour = h; m.tm_min = mi; m.tm_sec = sec;
		time_t local = mktime(&m);                                     /* no TZ on the console: taken as given */
		if (local < (time_t)DIFF_1970_2000) { term_err(t, "%s", "That date is before 2000.\n"); return; }
		clock_set_local((u32)local, "set by hand");
	} else if (argc >= 2 && !strcmp(argv[1], "zone")) {
		char v[32];
		tz_text(tz_minutes, tz_eu, v, sizeof(v));
		if (argc < 3) {
			if (tz_auto) term_printf(t, "timezone: automatic, %s (UTC%s)\n", tz_name[0] ? tz_name : "not looked up yet", v);
			else term_printf(t, "timezone: UTC%s%s\n", v, tz_eu ? " (with European summer time)" : "");
			return;
		}
		int mins = tz_minutes, eu = 0;
		if (!strcasecmp(argv[2], "auto")) snprintf(v, sizeof(v), "auto");
		else if (tz_parse(argv[2], &mins, &eu, 0)) { term_err(t, "%s", "usage: date zone auto | +1 | -5 | +5:30 [eu]\n"); return; }
		else {
			if (argc >= 4) eu = !strcasecmp(argv[3], "eu");
			tz_text(mins, eu, v, sizeof(v));
		}
		if (conf_set("clock", "timezone", v)) { term_err(t, "%s", "Could not save the setting.\n"); return; }
		conf_apply_timezone(v);
		term_printf(t, "timezone: %s. Run date sync to apply.\n", v);
		return;
	} else if (argc >= 2) {
		term_err(t, "%s", "usage: date | date sync | date set YYYY-MM-DD HH:MM[:SS] | date zone [auto | +1 [eu]]\n");
		return;
	}
	time_t now = time(NULL);
	struct tm m;
	gmtime_r(&now, &m);
	term_printf(t, "%04d-%02d-%02d %02d:%02d:%02d (local time, from %s", m.tm_year + 1900, m.tm_mon + 1, m.tm_mday,
	            m.tm_hour, m.tm_min, m.tm_sec, clock_source);
	if (clock_synced) term_printf(t, ", %u min ago", (now_ms() - clock_synced) / 60000);
	term_puts(t, ")\n");
}

static void cmd_hostname(term *t, int argc, char **argv)
{
	if (argc < 2) { term_printf(t, "%s\n", host_name); return; }
	char v[16];
	int k = 0;
	for (int i = 0; argv[1][i] && k < 15; i++) {
		char c = argv[1][i];
		if (!isalnum((unsigned char)c) && c != '-') { term_err(t, "%s", "Use letters, digits and - only (15 at most).\n"); return; }
		v[k++] = tolower((unsigned char)c);
	}
	v[k] = 0;
	if (!k || conf_set("network", "name", v)) { term_err(t, "%s", "Could not save the name.\n"); return; }
	snprintf(host_name, sizeof(host_name), "%s", v);
	term_printf(t, "Name is now %s (Windows: \\\\%s). It works right away.\n", host_name, host_name);
}
