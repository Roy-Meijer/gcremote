/*
 * config_impl.h - settings: /<card>/.gcremote/config.ini on the card gcremote was started from or the first card that has them,
 * included into main.c after memcard_impl.h. Missing keys keep their defaults.
 */

#define CONF_MAX 8192
#define SMB_DEFAULT_PW "gamecube"

static char conf_card[16];               /* card that holds .gcremote/ */
static int conf_src;                     /* where the settings came from: TV_CONF_NOCARD, _LOADED, _FIRST, _RESTORED (the status page) */
static flippyfileinfo conf_fi ATTRIBUTE_ALIGN(32);
static u8 conf_buf[CONF_MAX] ATTRIBUTE_ALIGN(32);

/* the default config.ini: package/config-example.ini, built into the program (NUL terminated) */
extern const char config_example_ini[];
#define conf_default config_example_ini

/* ---------- files in .gcremote ---------- */

static int conf_path(const char *name, char *out, int len)
{
	return snprintf(out, len, "/%s/%s/%s", conf_card, conf_dir, name) < len ? 0 : -1;
}

/* Everything in .gcremote goes through conf_buf and conf_fi, so every user holds st_lock (recursive) while it
 * does: the background thread (update check, backup copies) and the sessions never mix their reads and writes. */
/* *err (if given) says why -1 came back: CONF_MISSING for "there is no such file", else some other trouble */
#define CONF_MISSING 1
#define CONF_TROUBLE 2
static int conf_read_ex(const char *name, u8 *out, int max, int *err)
{
	char path[PATH_MAX_LEN];
	vfile vf;
	if (err) *err = CONF_TROUBLE;
	if (!conf_card[0] || conf_path(name, path, sizeof(path))) return -1;
	int n = -1;
	ST_LOCK();
	int orr = x_open(path, &vf, &conf_fi, 0, 0);
	if (orr) { if (err) *err = orr == FLIPPY_RESULT_NO_FILE || orr == FLIPPY_RESULT_NO_PATH || orr == 100 + ENOENT ? CONF_MISSING : CONF_TROUBLE; }
	else {
		n = vf.size < (u64)max ? (int)vf.size : max;
		int r = n > 0 ? x_read(&vf, conf_buf, n, 0) : 0;
		x_close(&vf);
		if (r) { n = -1; if (err) *err = CONF_TROUBLE; }
		else memcpy(out, conf_buf, n);
	}
	ST_UNLOCK();
	return n;
}

static int conf_read(const char *name, u8 *out, int max) { return conf_read_ex(name, out, max, NULL); }
static int conf_exists(const char *name)
{
	char path[PATH_MAX_LEN];
	return conf_card[0] && !conf_path(name, path, sizeof(path)) && v_exists(path);
}

static int conf_write_plain(const char *name, const u8 *data, int n)
{
	char path[PATH_MAX_LEN], dir[PATH_MAX_LEN];
	vfile vf;
	if (!conf_card[0] || conf_path(name, path, sizeof(path)) || n > (int)sizeof(conf_buf)) return -1;
	snprintf(dir, sizeof(dir), "/%s/%s", conf_card, conf_dir);
	int r = -1;
	ST_LOCK();
	if ((x_isdir(dir) || !x_mkdir(dir)) && !x_open(path, &vf, &conf_fi, 1, 0)) {
		memcpy(conf_buf, data, n);
		r = n ? x_write(&vf, conf_buf, n, 0) : 0;
		if (x_close(&vf)) r = -1;
	}
	ST_UNLOCK();
	return r ? -1 : 0;
}

/* renames a file inside .gcremote (the target must not exist) */
static int conf_rename(const char *from, const char *to)
{
	char p1[PATH_MAX_LEN], p2[PATH_MAX_LEN], r1[PATH_MAX_LEN], r2[PATH_MAX_LEN];
	if (conf_path(from, p1, sizeof(p1)) || conf_path(to, p2, sizeof(p2))) return -1;
	ST_LOCK();
	int dev = split_path(p1, r1), r;
	split_path(p2, r2);
	if (dev < 0) r = -1;
	else if (devices[dev].kind == DEV_FLIPPY) r = flippy_rename_cached(r1, r2);
	else {
		char f1[PATH_MAX_LEN + 8], f2[PATH_MAX_LEN + 8];
		fat_path(dev, r1, f1, sizeof(f1));
		fat_path(dev, r2, f2, sizeof(f2));
		r = rename(f1, f2) == 0 ? 0 : 100 + errno;
	}
	ST_UNLOCK();
	return r ? -1 : 0;
}

static void conf_remove(const char *name);

/* config.ini is never overwritten in place (a full card or a reset half way would leave it empty, and the next start
 * would take the defaults: no password): the new text goes to config.ini.new and is read back and compared, the old
 * file becomes config.ini.bak, then the new one takes its name. A start that finds config.ini missing or empty
 * uses config.ini.new / config.ini.bak (conf_recover). 0 when config.ini holds exactly data, plus a final newline
 * when data had none (conf_recover takes a .new only when it ends in a newline, so a cut-off one is told apart). */
static int conf_write_ini(const u8 *data, int n)
{
	char path[PATH_MAX_LEN];
	if (n <= 0 || n >= CONF_MAX - 1 || !conf_card[0] || conf_path("config.ini", path, sizeof(path))) return -1;
	u8 *chk = malloc(n + 2), *nl = data[n - 1] == '\n' ? NULL : malloc(n + 1);
	if (!chk || (data[n - 1] != '\n' && !nl)) { free(chk); free(nl); return -1; }
	if (nl) { memcpy(nl, data, n); nl[n++] = '\n'; data = nl; }
	int r = -1;
	ST_LOCK();
	conf_remove("config.ini.new");
	if (!conf_write_plain("config.ini.new", data, n) && conf_read("config.ini.new", chk, n + 1) == n && !memcmp(chk, data, n)) {
		s64 old = v_filesize(path);
		int ok = 1;
		if (old >= 0) {
			if (old > 0) { conf_remove("config.ini.bak"); ok = !conf_rename("config.ini", "config.ini.bak"); }
			else conf_remove("config.ini");                        /* an empty one is not worth keeping */
		}
		if (ok && !conf_rename("config.ini.new", "config.ini") && x_filesize(path) == (s64)n) r = 0;
		else if (!x_exists(path)) conf_rename("config.ini.bak", "config.ini");   /* the old one back (a failed rename of it leaves no .bak: nothing happens) */
	}
	if (r) conf_remove("config.ini.new");
	ST_UNLOCK();
	free(chk);
	free(nl);
	return r;
}

static int conf_write(const char *name, const u8 *data, int n)
{
	return strcmp(name, "config.ini") ? conf_write_plain(name, data, n) : conf_write_ini(data, n);
}

static void conf_remove(const char *name)
{
	char path[PATH_MAX_LEN];
	if (conf_card[0] && !conf_path(name, path, sizeof(path)) && v_exists(path)) v_delete(path);
}

/* ---------- ini text ---------- */

static char *ini_trim(char *s)
{
	while (*s == ' ' || *s == '\t') s++;
	char *e = s + strlen(s);
	while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r')) *--e = 0;
	return s;
}

/* finds "key = value" in [section]; 0 when found */
static int ini_get(const char *text, const char *section, const char *key, char *out, int max)
{
	char line[256];
	int in = 0;
	out[0] = 0;
	for (const char *p = text; *p; ) {
		int n = strcspn(p, "\n");
		snprintf(line, sizeof(line), "%.*s", n < 255 ? n : 255, p);
		p += n + (p[n] == '\n');
		char *l = ini_trim(line);
		if (*l == '[') { char *e = strchr(l, ']'); in = e && (int)strlen(section) == e - l - 1 && !strncasecmp(l + 1, section, e - l - 1); continue; }
		if (!in || *l == ';' || *l == '#') continue;
		char *eq = strchr(l, '=');
		if (!eq) continue;
		*eq = 0;
		if (strcasecmp(ini_trim(l), key)) continue;
		char *v = ini_trim(eq + 1);
		char *c = strchr(v, ';');
		if (c && (c == v || c[-1] == ' ' || c[-1] == '\t')) { *c = 0; v = ini_trim(v); }
		snprintf(out, max, "%s", v);
		return 0;
	}
	return -1;
}

/* sets key in [section], keeping every other line; adds the key or section when missing */
static int ini_set(const char *text, const char *section, const char *key, const char *value, char *out, int max)
{
	char line[256];
	int in = 0, done = 0, o = 0;
	for (const char *p = text; *p; ) {
		int n = strcspn(p, "\n");
		snprintf(line, sizeof(line), "%.*s", n < 255 ? n : 255, p);
		const char *raw = p;
		p += n + (p[n] == '\n');
		char *l = ini_trim(line);
		if (*l == '[') {
			if (in && !done) {                     /* key missing in its section: add it at the end of it */
				o += snprintf(out + o, max - o, "%s = %s\n", key, value);
				if (o >= max) return -1;
				done = 1;
			}
			char *e = strchr(l, ']');
			in = e && (int)strlen(section) == e - l - 1 && !strncasecmp(l + 1, section, e - l - 1);
		} else if (in && !done && *l != ';' && *l != '#') {
			char *eq = strchr(l, '=');
			if (eq) {
				*eq = 0;
				if (!strcasecmp(ini_trim(l), key)) {
					o += snprintf(out + o, max - o, "%s = %s\n", key, value);
					if (o >= max) return -1;
					done = 1;
					continue;
				}
			}
		}
		o += snprintf(out + o, max - o, "%.*s\n", n, raw);
		if (o >= max - 64) return -1;
	}
	if (!done && in) o += snprintf(out + o, max - o, "%s = %s\n", key, value);
	else if (!done) o += snprintf(out + o, max - o, "\n[%s]\n%s = %s\n", section, key, value);
	return o < max ? o : -1;
}

/* where an addition to [section] goes: after its last line that is not blank; -1 when there is no such section */
static int ini_section_end(const char *text, const char *section)
{
	char line[256];
	int in = 0, end = -1;
	for (const char *p = text; *p; ) {
		int n = strcspn(p, "\n");
		snprintf(line, sizeof(line), "%.*s", n < 255 ? n : 255, p);
		const char *next = p + n + (p[n] == '\n');
		char *l = ini_trim(line);
		if (*l == '[') {
			char *e = strchr(l, ']');
			in = e && (int)strlen(section) == e - l - 1 && !strncasecmp(l + 1, section, e - l - 1);
			if (in) end = (int)(next - text);
		} else if (in && *l) end = (int)(next - text);
		p = next;
	}
	return end;
}

/* adds block (whole lines) to [section], creating the section when it is missing; the length, or -1 */
static int ini_add(const char *text, const char *section, const char *block, char *out, int max)
{
	int at = ini_section_end(text, section), len = (int)strlen(text), o;
	if (at < 0) o = snprintf(out, max, "%s%s\n[%s]\n%s", text, len && text[len - 1] != '\n' ? "\n" : "", section, block);
	else o = snprintf(out, max, "%.*s%s%s%s", at, text, at && text[at - 1] != '\n' ? "\n" : "", block, text + at);
	return o < max ? o : -1;
}

/* Adds every setting of the current default that text does not have yet, with the comment lines above it,
 * to the section it belongs in. Values and comments of the user stay as they are. A setting that moved
 * keeps its old value. With prev (the default written last time) only what is new since then is added: a setting
 * the user deleted or commented out stays gone. Returns how many were added, -1 if it does not fit. */
static int conf_upgrade(const char *text, const char *prev, char *out, int max)
{
	char *cur = malloc(max), *tmp = malloc(max), sec[32] = "", block[1024] = "";
	if (!cur || !tmp) { free(cur); free(tmp); return -1; }
	snprintf(cur, max, "%s", text);
	int added = 0, bad = 0;
	for (const char *p = conf_default; *p && !bad; ) {
		char line[256], v[96];
		int n = strcspn(p, "\n");
		snprintf(line, sizeof(line), "%.*s", n < 255 ? n : 255, p);
		p += n + (p[n] == '\n');
		if (line[0] == '[') {
			char *e = strchr(line, ']');
			snprintf(sec, sizeof(sec), "%.*s", e ? (int)(e - line - 1) : 0, line + 1);
			block[0] = 0;
		} else if (line[0] == ';') {
			if (strlen(block) + strlen(line) + 2 < sizeof(block)) { strcat(block, line); strcat(block, "\n"); }
		} else if (strchr(line, '=')) {
			char key[48];
			snprintf(key, sizeof(key), "%.*s", (int)strcspn(line, " ="), line);
			if (ini_get(cur, sec, key, v, sizeof(v)) && !(prev && !ini_get(prev, sec, key, v, sizeof(v)))) {
				char add[1400];
				snprintf(add, sizeof(add), "%s%s\n", block, line);
				int r = ini_add(cur, sec, add, tmp, max);
				if (r < 0) bad = 1;
				else { snprintf(cur, max, "%s", tmp); added++; }
			}
			block[0] = 0;
		} else block[0] = 0;
	}
	if (!bad) snprintf(out, max, "%s", cur);
	free(cur);
	free(tmp);
	return bad ? -1 : added;
}

/* At start: an untouched copy of an older default is replaced by the new default; a file the user changed
 * gets the new settings added with their explanation. config.default remembers the default last written;
 * config-example.ini always shows the current one. text is replaced by what is in use now. */
static void conf_refresh(char *text)
{
	char *old = malloc(CONF_MAX), *out = malloc(CONF_MAX);
	if (!old || !out) { free(old); free(out); return; }
	int dl = (int)strlen(conf_default), tl = (int)strlen(text), on;
	if (tl >= CONF_MAX - 1) {                                          /* what was read may be cut short: do not write it back */
		log_warn(LS_SETTINGS, "config.ini is too big to look at for new settings");
		goto example;
	}
	on = conf_read("config.default", (u8 *)old, CONF_MAX - 1);
	if (on == dl && !memcmp(old, conf_default, dl) && tl == dl && !memcmp(text, conf_default, dl)) goto example;   /* all current */
	if (on > 0 && on == tl && !memcmp(old, text, on)) {                  /* never changed: the new default */
		if (!conf_write("config.ini", (const u8 *)conf_default, dl)) {
			snprintf(text, CONF_MAX, "%s", conf_default);
			log_info(LS_SETTINGS, "config.ini was not changed by anyone, now the new defaults");
		}
	} else {
		old[on > 0 ? on : 0] = 0;
		int n = conf_upgrade(text, on > 0 ? old : NULL, out, CONF_MAX);
		if (n > 0 && !conf_write("config.ini", (const u8 *)out, (int)strlen(out))) {
			snprintf(text, CONF_MAX, "%s", out);
			log_info(LS_SETTINGS, "%d new setting%s added to config.ini, with an explanation", n, n == 1 ? "" : "s");
		} else if (n < 0) log_err(LS_SETTINGS, "could not add new settings to config.ini (too big)");
	}
	conf_write("config.default", (const u8 *)conf_default, dl);
example:
	on = conf_read("config-example.ini", (u8 *)old, CONF_MAX - 1);
	if (on != dl || memcmp(old, conf_default, dl)) conf_write("config-example.ini", (const u8 *)conf_default, dl);
	free(old);
	free(out);
}

/* At start: config.ini missing or empty while config.ini.new holds text. conf_write_ini replaces in this order: .new
 * written and checked, the old config.ini renamed to .bak, .new renamed to config.ini. So a crash leaves a .new next to
 * a good config.ini (before the first rename, or half written: stale) or no config.ini and a complete .new (between
 * the two renames). A missing file WITHOUT a .new is not a crash: someone deleted it (to get rid of a forgotten
 * password, say) and it is never brought back from .bak (the config from before the last change, often the old
 * password). An empty file takes .new, and .bak only when there is no usable .new. A .new is usable when it ends in a
 * newline (a half written one does not). A .new beside a non-empty config.ini is stale by definition and removed, or
 * it would come back with an old password once config.ini is deleted. The log says which file was used. */
static void conf_recover(void)
{
	char path[PATH_MAX_LEN];
	if (conf_path("config.ini", path, sizeof(path))) return;
	s64 sz = v_filesize(path);
	if (sz > 0) {
		if (conf_exists("config.ini.new")) { conf_remove("config.ini.new"); log_info(LS_SETTINGS, "removed a leftover config.ini.new (a change that did not finish)"); }
		return;
	}
	if (sz < 0 && !conf_exists("config.ini.new") && !conf_exists("config.ini.bak")) return;   /* a first start: the defaults, nothing to warn about */
	const char *what = sz < 0 ? "missing" : "empty";
	char *buf = malloc(CONF_MAX);
	if (!buf) return;
	const char *use = "config.ini.new";
	int n = conf_read(use, (u8 *)buf, CONF_MAX - 1);
	int cut = n > 0 && buf[n - 1] != '\n';                        /* a half written .new */
	if (cut) log_warn(LS_SETTINGS, "config.ini.new is cut off, not used");
	if ((n <= 0 || cut) && sz == 0 && (cut || !conf_exists(use))) { use = "config.ini.bak"; n = conf_read(use, (u8 *)buf, CONF_MAX - 1); }
	else if (cut) n = 0;
	if (n > 0) {
		if (conf_write_ini((const u8 *)buf, n)) log_err(LS_SETTINGS, "config.ini is %s and %s could not be put back", what, use);
		else { log_warning(WARN_HISTORY, LS_SETTINGS, "config.ini was %s, restored from %s", what, use); conf_src = TV_CONF_RESTORED; }
	} else log_warn(LS_SETTINGS, "config.ini is %s and there is nothing to restore it from (config.ini.new): the defaults are used", what);
	free(buf);
}

static int conf_text(char *buf, int max)
{
	int n = conf_read("config.ini", (u8 *)buf, max - 1);
	if (n < 0) return -1;
	buf[n] = 0;
	return n;
}

typedef struct { const char *section, *key, *value; } conf_change;

static int conf_set_batch(const conf_change *change, int count)
{
	if (!conf_card[0]) return -1;
	char *in = malloc(CONF_MAX), *out = malloc(CONF_MAX);
	int r = -1;
	if (in && out) {
		ST_LOCK();
		int have = conf_text(in, CONF_MAX) >= 0;
		int n = 0;
		for (int i = 0; have && i < count; i++) {
			n = ini_set(in, change[i].section, change[i].key, change[i].value, out, CONF_MAX);
			if (n <= 0) break;
			char *swap = in; in = out; out = swap;
		}
		if (n > 0) r = conf_write("config.ini", (const u8 *)in, n);
		ST_UNLOCK();
	}
	free(in);
	free(out);
	return r;
}

static int conf_set(const char *section, const char *key, const char *value)
{
	conf_change change = { section, key, value };
	return conf_set_batch(&change, 1);
}

/* ---------- loading ---------- */

static int conf_bool(const char *v, int def)
{
	if (!strcasecmp(v, "on") || !strcasecmp(v, "yes") || !strcasecmp(v, "true") || !strcmp(v, "1")) return 1;
	if (!strcasecmp(v, "off") || !strcasecmp(v, "no") || !strcasecmp(v, "false") || !strcmp(v, "0")) return 0;
	return def;
}

static int conf_ip(const char *v)
{
	unsigned a, b, c, d;
	char x;
	return sscanf(v, "%u.%u.%u.%u%c", &a, &b, &c, &d, &x) == 4 && a < 256 && b < 256 && c < 256 && d < 256 && (a | b | c | d);
}

static void conf_apply_name(const char *v);
static void conf_apply_timezone(const char *v);

static void conf_load(const char *text)
{
	char v[96];
#define B(sec, key, field) if (!ini_get(text, sec, key, v, sizeof(v))) cfg.field = conf_bool(v, cfg.field)
#define IP(key, field) do { \
	if (!ini_get(text, "network", key, v, sizeof(v)) && v[0]) { \
		if (conf_ip(v)) snprintf(cfg.field, sizeof(cfg.field), "%s", v); \
		else log_warn(LS_SETTINGS, "invalid " key ", using %s", cfg.field[0] ? cfg.field : "the gateway"); \
	} \
} while (0)
	B("network", "dhcp", dhcp);
	IP("address", address);
	IP("netmask", netmask);
	IP("gateway", gateway);
	IP("dns", dns);
	B("ftp", "enabled", ftp);
	B("ssh", "enabled", ssh);
	B("smb", "enabled", smb);
	B("smb", "guest", smb_guest);
	B("netbios", "enabled", netbios);
	B("clock", "sync", clock_sync);
	B("backup", "autobackup_saves", save_backup);
	B("backup", "cache_roms", rom_cache);
	B("memcard", "dolphin_gci", dolphin_gci);
	if (!ini_get(text, "backup", "save_backups_kept", v, sizeof(v))) {
		if (!strncasecmp(v, "all", 3)) cfg.save_keep = 0;
		else if (isdigit((unsigned char)v[0]) && atoi(v) > 0) cfg.save_keep = atoi(v);
	}
	B("disc", "enabled", disc);
	if (!ini_get(text, "disc", "copy_staging", v, sizeof(v)))
		cfg.disc_staging = !strcasecmp(v, "off") ? STAGE_OFF : !strcasecmp(v, DEVN_SDCARD_A) ? 1 : !strcasecmp(v, DEVN_SDCARD_B) ? 2 :
		                   !strcasecmp(v, DEVN_SDCARD_SP2) ? 3 : STAGE_AUTO;
	if (!ini_get(text, "sdcard", "sectors", v, sizeof(v))) {
		int n = atoi(v);
		if (!strcasecmp(v, "auto") || n == 8 || n == 16 || n == 32 || n == 64 || n == 128) cfg.sd_sectors = n;
	}
	if (!ini_get(text, "update", "mode", v, sizeof(v))) cfg.update_mode = !strcasecmp(v, "off") ? UPD_OFF : !strcasecmp(v, "auto") ? UPD_AUTO : UPD_PROMPT;
	B("security", "remote_pad", remote_pad);
	if (!ini_get(text, "screen", "analog_margin", v, sizeof(v))) cfg.analog_margin = tv_margin_parse(v, cfg.analog_margin);       /* 0..15 */
	if (!ini_get(text, "screen", "digital_margin", v, sizeof(v))) cfg.digital_margin = tv_margin_parse(v, cfg.digital_margin);
	{
		static const char *const modes[] = { "auto", "240p", "480i", "480p", "288p", "576i", "576p" };   /* VID_* order */
		if (!ini_get(text, "screen", "analog", v, sizeof(v)))
			for (int k = 0; k < 7; k++) if (!strcasecmp(v, modes[k]) && k != VID_480P && k != VID_576P) cfg.analog_mode = k;   /* progressive is digital only */
		if (!ini_get(text, "screen", "digital", v, sizeof(v)))
			for (int k = 1; k < 7; k++) if (!strcasecmp(v, modes[k])) cfg.digital_mode = k;              /* no auto */
	}
#undef B
#undef IP
	if (!ini_get(text, "network", "name", v, sizeof(v)) && v[0]) conf_apply_name(v);
	if (!ini_get(text, "clock", "timezone", v, sizeof(v)) && v[0]) conf_apply_timezone(v);
	ini_get(text, "security", "password", ssh_password, sizeof(ssh_password));
}

/* can files be made on this device: a write test folder is made and removed */
static int conf_card_writable(int i)
{
	char folder[64], probe[96];
	snprintf(folder, sizeof(folder), "/%s/%s", devices[i].folder, conf_dir);
	if (!x_isdir(folder)) snprintf(folder, sizeof(folder), "/%s", devices[i].folder);
	snprintf(probe, sizeof(probe), "%s/.gc-test-%08x", folder, (unsigned)gettime());
	if (x_mkdir(probe)) return 0;
	if (!x_delete(probe)) return 1;
	log_warn(LS_SETTINGS, "could not remove the write test folder on %s", devices[i].folder);
	return 0;
}

/* existing: settings that are there already (a card that only reads is fine, they are loaded and not changed);
 * else a card that a new settings folder can be made on */
static int conf_data_candidate(int i, int existing)
{
	if (!devices[i].mounted || devices[i].kind > DEV_FAT) return 0;
	static char looking[64];                                      /* a full card can make the first folder slow (the free clusters are counted): the TV says where it is */
	snprintf(looking, sizeof(looking), "Looking for settings on %s", devices[i].folder);
	status_text = looking;
	draw_screen();
	char folder[64];
	snprintf(folder, sizeof(folder), "/%s/%s", devices[i].folder, conf_dir);
	int has_data = x_isdir(folder);
	if (existing && !has_data) {                                   /* settings from before the folder was hidden count too */
		char old[64];
		snprintf(old, sizeof(old), "/%s/gcremote", devices[i].folder);
		if (!x_isdir(old)) return 0;
	}
	if (!existing && !has_data && x_exists(folder)) return 0;
	return existing ? 1 : conf_card_writable(i);
}

/* No settings are made while the first look at the devices was not complete (a check was skipped, or B was held): the
 * settings may be on a device that was not looked at, and a new set (no password) on another card would win from then on. */
static void conf_defaults_in_memory(const char *why)
{
	cfg.rom_cache = 0;
	log_warn(LS_SETTINGS, "%s: using the defaults for now, nothing is saved (start gcremote again)", why);
}

/* Picks the settings card, moves older settings into config.ini and loads it. Before the network. */
static void conf_init(void)
{
	/* One set of settings, never copied: the start card's own .gcremote, else the first card that has one,
	 * else a fresh one on the start card (or the first writable card) */
	ST_LOCK();
	int found = 0;
	if (launch_dev >= 0 && conf_data_candidate(launch_dev, 1)) data_dev = launch_dev, found = 1;
	for (int k = 0; k < NDEV && data_dev < 0; k++)
		if (dev_order[k] != launch_dev && conf_data_candidate(dev_order[k], 1)) data_dev = dev_order[k], found = 1;
	if (!probe_incomplete) {
		if (data_dev < 0 && launch_dev >= 0 && conf_data_candidate(launch_dev, 0)) data_dev = launch_dev;
		for (int k = 0; k < NDEV && data_dev < 0; k++) {
			int i = dev_order[k];
			if (i != launch_dev && (devices[i].kind == DEV_FAT || devices[i].kind == DEV_FLIPPY) && conf_data_candidate(i, 0)) data_dev = i;
		}
	}
	ST_UNLOCK();
	int home = data_dev;
	if (home < 0) {
		cfg.rom_cache = 0;
		if (probe_incomplete) conf_defaults_in_memory("a device did not answer at the start and no settings were found on the others");
		else log_info(LS_SETTINGS, "no device, using the defaults without ROM caching");
		return;
	}
	snprintf(conf_card, sizeof(conf_card), "%s", devices[home].folder);
	if (launch_dev >= 0 && home == launch_dev) log_info(LS_SETTINGS, "on %s, the device gcremote was started from%s", conf_card, found ? "" : " (new)");
	else if (launch_dev < 0) log_info(LS_SETTINGS, "gcremote was started without a device name (network, or a loader that gives none), using %s", conf_card);
	else if (found) log_info(LS_SETTINGS, "on %s, the first device that has them (gcremote was started from %s)", conf_card, devices[launch_dev].folder);
	else log_info(LS_SETTINGS, "the device gcremote was started from (%s) cannot be used, using %s", devices[launch_dev].folder, conf_card);
	if (found) {
		ST_LOCK();
		int writable = conf_card_writable(home);
		ST_UNLOCK();
		if (!writable) log_warn(LS_SETTINGS, "%s cannot be written: the settings are read, changes cannot be saved", conf_card);
	}
	{                                                            /* settings of another card are never used behind the user's back: the log names them */
		char other[64];
		ST_LOCK();
		for (int i = 0; i < NDEV; i++) {
			if (!devices[i].mounted || devices[i].kind > DEV_FAT || !strcmp(devices[i].folder, conf_card)) continue;
			snprintf(other, sizeof(other), "/%s/%s", devices[i].folder, conf_dir);
			if (x_isdir(other)) log_info(LS_SETTINGS, "%s has settings of its own, they are not used", devices[i].folder);
		}
		ST_UNLOCK();
	}
	{                                                            /* the data folder is hidden, as the dot says */
		char dir[64];
		snprintf(dir, sizeof(dir), "/%s/%s", conf_card, conf_dir);
		ST_LOCK();
		if (x_isdir(dir)) hide_dir(dir);
		ST_UNLOCK();
	}
	conf_recover();
	char *text = malloc(CONF_MAX);
	if (!text) return;
	int rerr = 0, rn = conf_read_ex("config.ini", (u8 *)text, CONF_MAX - 1, &rerr);
	if (rn >= 0) text[rn] = 0;
	if (rn < 0 && rerr != CONF_MISSING) {
		/* the file is there (or the card is in trouble) but cannot be read: that is not a first start, and a new default
		 * file (no password) over a good one must never happen. Defaults for now, nothing is written. */
		snprintf(text, CONF_MAX, "%s", conf_default);
		log_err(LS_SETTINGS, "config.ini on %s cannot be read: using the defaults for now, nothing is saved (check the device, start again)", conf_card);
		conf_load(text);
		free(text);
		return;
	}
	if (rn < 0 && probe_incomplete) {                            /* missing, but a device was not looked at: the file may be on that one */
		snprintf(text, CONF_MAX, "%s", conf_default);
		conf_load(text);
		free(text);
		conf_defaults_in_memory("config.ini is missing and a device did not answer at the start");
		return;
	}
	if (rn < 0) {
		/* first start, or settings from an older build: config.txt and ssh_password */
		char *out = malloc(CONF_MAX + 256), old[256], v[64];
		snprintf(text, CONF_MAX, "%s", conf_default);
		int n = conf_read("config.txt", (u8 *)old, sizeof(old) - 1);
		if (out && n > 0) {
			old[n] = 0;
			for (char *l = strtok(old, "\r\n"); l; l = strtok(NULL, "\r\n")) {
				char *eq = strchr(l, '=');
				if (!eq) continue;
				*eq = 0;
				int r = !strcmp(l, "name") ? ini_set(text, "network", "name", eq + 1, out, CONF_MAX)
				      : !strcmp(l, "timezone") ? ini_set(text, "clock", "timezone", eq + 1, out, CONF_MAX) : -1;
				if (r > 0) snprintf(text, CONF_MAX, "%s", out);
			}
		}
		n = conf_read("ssh_password", (u8 *)v, sizeof(v) - 1);
		while (n > 0 && (v[n - 1] == '\n' || v[n - 1] == '\r' || v[n - 1] == ' ')) n--;
		if (out && n > 0) {
			v[n] = 0;
			if (ini_set(text, "security", "password", v, out, CONF_MAX) > 0) snprintf(text, CONF_MAX, "%s", out);
		}
		free(out);
		if (!conf_write("config.ini", (const u8 *)text, strlen(text))) {
			conf_write("config.default", (const u8 *)conf_default, strlen(conf_default));
			conf_write("config-example.ini", (const u8 *)conf_default, strlen(conf_default));
			conf_remove("config.txt");
			conf_remove("ssh_password");
			log_info(LS_SETTINGS, "made /%s/%s/config.ini", conf_card, conf_dir);
		}
		if (conf_src != TV_CONF_RESTORED) conf_src = TV_CONF_FIRST;
	}
	else { conf_refresh(text); if (conf_src != TV_CONF_RESTORED) conf_src = TV_CONF_LOADED; }
	conf_load(text);
	free(text);
}

/* "" removes the password */
static int set_password(const char *pw)
{
	size_t n = strlen(pw);
	if (n >= sizeof(ssh_password) || (n && (pw[0] == ' ' || pw[n - 1] == ' ' || strpbrk(pw, ";\t\r\n")))) return -1;
	if (conf_set("security", "password", pw)) return -1;
	snprintf(ssh_password, sizeof(ssh_password), "%s", pw);
	return 0;
}
