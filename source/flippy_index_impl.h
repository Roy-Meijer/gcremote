/* Complete FlippyDrive directory snapshots, protected by st_lock. */
#define FLIPPY_INDEX_LIMIT (1024u * 1024u)
#define FLIPPY_SCAN_MS 8000
#define FLIPPY_SCAN_DIR_ENTRIES 2048

typedef struct {
	u64 size;
	u32 name;
	u16 date;
	u8 isdir;
} flippy_index_entry;

typedef struct flippy_index_dir {
	struct flippy_index_dir *next;
	size_t bytes;
	unsigned used;
	int count;
	flippy_index_entry files[];
} flippy_index_dir;

static flippy_index_dir *flippy_dirs, **flippy_dir_tail = &flippy_dirs;
static size_t flippy_index_bytes;
static unsigned flippy_index_clock, flippy_index_gen;

static char *flippy_index_strings(flippy_index_dir *d) { return (char *)(d->files + d->count); }

static flippy_index_dir *flippy_index_find(const char *path)
{
	for (flippy_index_dir *d = flippy_dirs; d; d = d->next) {
		if (!strcasecmp(flippy_index_strings(d), path)) {
			d->used = ++flippy_index_clock;
			return d;
		}
	}
	return NULL;
}

static void flippy_index_remove(flippy_index_dir **link)
{
	flippy_index_dir *d = *link;
	*link = d->next;
	if (!*link) flippy_dir_tail = link;
	flippy_index_bytes -= d->bytes;
	free(d);
}

static void flippy_index_clear(void)
{
	while (flippy_dirs) flippy_index_remove(&flippy_dirs);
	flippy_index_gen++;
}

static void flippy_index_parent(const char *path, char parent[PATH_MAX_LEN])
{
	const char *end = strrchr(path, '/');
	size_t len = end && end > path ? (size_t)(end - path) : 1;
	memcpy(parent, path, len);
	parent[len] = 0;
}

static void flippy_index_invalidate(const char *path)
{
	char parent[PATH_MAX_LEN];
	flippy_index_parent(path, parent);
	size_t len = strlen(path);
	for (flippy_index_dir **link = &flippy_dirs; *link;) {
		const char *cached = flippy_index_strings(*link);
		if (!strcasecmp(cached, parent) ||
		    (!strncasecmp(cached, path, len) && (cached[len] == '/' || !cached[len])))
			flippy_index_remove(link);
		else link = &(*link)->next;
	}
	flippy_index_gen++;
}

/* -1 means no cached answer. Absence is authoritative only in a complete snapshot. */
static int flippy_index_stat(const char *path, s64 *size, int *isdir)
{
	char parent[PATH_MAX_LEN];
	flippy_index_parent(path, parent);
	flippy_index_dir *d = flippy_index_find(parent);
	if (!d) return -1;
	const char *name = strrchr(path, '/') + 1, *strings = flippy_index_strings(d);
	for (int i = 0; i < d->count; i++) {
		const flippy_index_entry *e = &d->files[i];
		if (!strcasecmp(name, strings + e->name)) {
			*size = (s64)e->size;
			*isdir = e->isdir;
			return 1;
		}
	}
	return 0;
}

static flippy_index_dir *flippy_index_store(const char *path, const dirlist *dl)
{
	if (flippy_writers || (size_t)dl->n > FLIPPY_INDEX_LIMIT / sizeof(flippy_index_entry)) return NULL;
	size_t head = sizeof(flippy_index_dir) + (size_t)dl->n * sizeof(flippy_index_entry);
	size_t used = strlen(path) + 1, bytes = head + used;
	for (int i = 0; i < dl->n && bytes <= FLIPPY_INDEX_LIMIT; i++) bytes += strlen(dl->e[i].name) + 1;
	if (bytes > FLIPPY_INDEX_LIMIT || (flippy_index_warming && bytes > FLIPPY_INDEX_LIMIT - flippy_index_bytes)) return NULL;
	while (bytes > FLIPPY_INDEX_LIMIT - flippy_index_bytes) {
		flippy_index_dir **oldest = &flippy_dirs;
		for (flippy_index_dir **p = &flippy_dirs; *p; p = &(*p)->next)
			if (flippy_index_clock - (*p)->used > flippy_index_clock - (*oldest)->used) oldest = p;
		flippy_index_remove(oldest);
	}
	flippy_index_dir *d = malloc(bytes);
	if (!d) return NULL;
	d->next = NULL;
	d->bytes = bytes;
	d->used = ++flippy_index_clock;
	d->count = dl->n;
	char *strings = flippy_index_strings(d);
	memcpy(strings, path, used);
	for (int i = 0; i < dl->n; i++) {
		const fentry *e = &dl->e[i];
		d->files[i] = (flippy_index_entry){ e->size, (u32)used, (u16)((e->year - 1980) << 9 | e->mon << 5 | e->day), e->isdir };
		size_t len = strlen(e->name) + 1;
		memcpy(strings + used, e->name, len);
		used += len;
	}
	*flippy_dir_tail = d;
	flippy_dir_tail = &d->next;
	flippy_index_bytes += bytes;
	return d;
}

static int flippy_list_live(const char *path, dirlist *dl, u64 started)
{
	int r = flippy_opendir(&g_dir, path);
	if (r) return r;
	for (;;) {
		flippyfilestat *entry = NULL;
		r = flippy_readdir(&g_dir, &g_ent, &entry);
		if (r || entry != &g_ent) break;
		if (started && (dl->n >= FLIPPY_SCAN_DIR_ENTRIES || diff_msec(started, gettime()) >= FLIPPY_SCAN_MS)) { r = -2; break; }
		if (!g_ent.name[0] || !strcmp(g_ent.name, ".") || !strcmp(g_ent.name, "..") || !strcmp(g_ent.name, "?")) continue;
		int isdir = g_ent.type == FLIPPY_TYPE_DIR || (g_ent.attributes & FLIPPY_ATTRIBUTE_DIRECTORY);
		u32 date = g_ent.date;
		if (dirlist_add(dl, g_ent.name, isdir, g_ent.size, ((date >> 9) & 0x7f) + 1980, (date >> 5) & 0x0f, date & 0x1f) < 0) {
			r = -1;
			break;
		}
	}
	int closed = flippy_closedir(&g_dir);
	/* Some firmware retires the directory handle at EOF. The listing is complete if reads succeeded. */
	if (r) return r;
	return closed == FLIPPY_RESULT_INVALID_OBJECT ? 0 : closed;
}

static int flippy_list_cached(const char *path, dirlist *dl)
{
	flippy_index_dir *d = flippy_index_find(path);
	if (d) {
		const char *strings = flippy_index_strings(d);
		for (int i = 0; i < d->count; i++) {
			const flippy_index_entry *e = &d->files[i];
			if (dirlist_add(dl, strings + e->name, e->isdir, e->size,
			                (e->date >> 9) + 1980, (e->date >> 5) & 15, e->date & 31) < 0) return -1;
		}
		return 0;
	}
	int r = flippy_list_live(path, dl, 0);
	if (!r) flippy_index_store(path, dl);
	return r;
}

static int flippy_mkdir_cached(const char *path)
{
	if (!di_flippy_ok()) return FLIPPY_RESULT_LOCKED;
	int r = flippy_mkdir(path);
	if (!r) flippy_index_invalidate(path);
	return r;
}

static int flippy_unlink_cached(const char *path)
{
	if (!di_flippy_ok()) return FLIPPY_RESULT_LOCKED;
	int r = flippy_unlink(path);
	if (!r) flippy_index_invalidate(path);
	return r;
}

static int flippy_rename_cached(const char *from, const char *to)
{
	if (!di_flippy_ok()) return FLIPPY_RESULT_LOCKED;
	int r = flippy_rename(from, to);
	if (!r) { flippy_index_invalidate(from); flippy_index_invalidate(to); }
	return r;
}
