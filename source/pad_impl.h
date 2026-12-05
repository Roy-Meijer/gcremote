/*
 * pad_impl.h - a remote controller (SITE PAD, the shell command pad), included into main.c after screenshot_impl.h.
 * Virtual key presses are OR-ed with controller 1 in the main loop (vpad_held), so the Leave overlay, the settings page and the
 * page keys see exactly what a real pad would give them (the same edge and held handling). Off unless [security] remote_pad = on.
 */

static atomic_uint vpad_mask;                                  /* the virtual keys held down now (PAD_BUTTON_* / PAD_TRIGGER_* bits) */
static unsigned vpad_held(void) { return atomic_load(&vpad_mask); }

#define PAD_MAX_KEYS 20
#define PAD_MAX_MS 10000
#define PAD_DEFAULT_MS 150
#define PAD_GAP_MS 150
static const char pad_off_text[] = "remote pad is off (set remote_pad = on in config.ini)";
static atomic_int pad_busy;                                    /* one sequence at a time: the keys of two commands must not mix */

/* "UP", "START:5000": the key bit and the press time in ms; 0 and a text in why when it is not a key */
static unsigned pad_key(const char *tok, unsigned *ms, const char **why)
{
	static const struct { const char *name; unsigned bit; } keys[] = {
		{ "A", PAD_BUTTON_A }, { "B", PAD_BUTTON_B }, { "X", PAD_BUTTON_X }, { "Y", PAD_BUTTON_Y }, { "Z", PAD_TRIGGER_Z }, { "START", PAD_BUTTON_START },
		{ "UP", PAD_BUTTON_UP }, { "DOWN", PAD_BUTTON_DOWN }, { "LEFT", PAD_BUTTON_LEFT }, { "RIGHT", PAD_BUTTON_RIGHT }, { "L", PAD_TRIGGER_L }, { "R", PAD_TRIGGER_R } };
	char name[16];
	const char *colon = strchr(tok, ':');
	size_t l = colon ? (size_t)(colon - tok) : strlen(tok);
	*ms = PAD_DEFAULT_MS;
	if (l == 0 || l >= sizeof(name)) { *why = "not a key"; return 0; }
	memcpy(name, tok, l);
	name[l] = 0;
	if (colon) {
		char *end;
		if (!colon[1] || !isdigit((unsigned char)colon[1])) { *why = "the time after the colon is not a number of milliseconds"; return 0; }
		unsigned long v = strtoul(colon + 1, &end, 10);
		if (*end) { *why = "the time after the colon is not a number of milliseconds"; return 0; }
		if (v < 1 || v > PAD_MAX_MS) { *why = "a key is pressed for 1 to 10000 ms"; return 0; }
		*ms = (unsigned)v;
	}
	for (unsigned i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) if (!strcasecmp(name, keys[i].name)) return keys[i].bit;
	*why = "not a key (A B X Y Z START UP DOWN LEFT RIGHT L R)";
	return 0;
}

/* Presses the keys one after the other. 0 when done, else why not: PAD_OFF (the setting), or a usage text in msg. Blocks the caller for the time the keys take. */
enum { PAD_OK, PAD_OFF, PAD_USAGE, PAD_BUSY };
static int pad_press(char **tok, int n, char *msg, size_t msgsize, int *pressed)
{
	unsigned bits[PAD_MAX_KEYS], ms[PAD_MAX_KEYS];
	*pressed = 0;
	if (!cfg.remote_pad) return PAD_OFF;
	if (n < 1 || n > PAD_MAX_KEYS) { snprintf(msg, msgsize, n < 1 ? "usage: PAD key[:ms] ... (A B X Y Z START UP DOWN LEFT RIGHT L R)" : "at most %d keys in one command", PAD_MAX_KEYS); return PAD_USAGE; }
	for (int i = 0; i < n; i++) {
		const char *why = "";
		bits[i] = pad_key(tok[i], &ms[i], &why);
		if (!bits[i]) { snprintf(msg, msgsize, "%.40s: %s", tok[i], why); return PAD_USAGE; }
	}
	int zero = 0;
	if (!atomic_compare_exchange_strong(&pad_busy, &zero, 1)) { snprintf(msg, msgsize, "another PAD command is still pressing keys"); return PAD_BUSY; }
	for (int i = 0; i < n; i++) {
		atomic_store(&vpad_mask, bits[i]);
		for (unsigned t = 0; t < ms[i]; t += 10) usleep(10000);
		atomic_store(&vpad_mask, 0);
		(*pressed)++;
		if (i + 1 < n) usleep(PAD_GAP_MS * 1000);
	}
	atomic_store(&pad_busy, 0);
	return PAD_OK;
}

static void cmd_pad(term *t, int argc, char **argv)
{
	char msg[96];
	int pressed = 0;
	int r = pad_press(argv + 1, argc - 1, msg, sizeof(msg), &pressed);
	if (r == PAD_OFF) term_err(t, "pad: %s\n", pad_off_text);
	else if (r != PAD_OK) term_err(t, "pad: %s\n", msg);
	else term_printf(t, "%d key%s pressed\n", pressed, pressed == 1 ? "" : "s");
}

/* SITE PAD <key>[:ms] ...: split rest at spaces */
static void site_pad(session *s, char *rest)
{
	char *tok[PAD_MAX_KEYS + 1], msg[96];
	int n = 0, pressed = 0;
	for (char *p = strtok(rest, " "); p && n <= PAD_MAX_KEYS; p = strtok(NULL, " ")) tok[n++] = p;
	int r = pad_press(tok, n, msg, sizeof(msg), &pressed);
	if (r == PAD_OFF) reply(s, "550 %s", pad_off_text);
	else if (r == PAD_BUSY) reply(s, "450 %s", msg);
	else if (r != PAD_OK) reply(s, "501 %s", msg);
	else reply(s, "200 %d key%s pressed", pressed, pressed == 1 ? "" : "s");
}
