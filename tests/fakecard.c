/* Host-test memory card: a card is in slot A while the file "mca.present" exists in the
 * current directory (B: "mcb.present"). 16 Mbit: 256 blocks of 8 KB of which 251 hold saves,
 * 127 directory entries, like a real Memory Card 251. Contents live in memory only. Strict: reads/writes must be whole
 * 512-byte sectors and inside the file, as on the console. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "ogc/card.h"

#define BLOCKS 256
#define ENTRIES 127
typedef struct { int used; card_dir d; card_stat st; u8 attr; u8 *data; } fentry_t;
static struct { int mounted; fentry_t f[ENTRIES]; } card[2];

static int present(s32 chn) { return access(chn ? "mcb.present" : "mca.present", F_OK) == 0; }
static int used_blocks(s32 chn) { int b = 0; for (int i = 0; i < ENTRIES; i++) if (card[chn].f[i].used) b += card[chn].f[i].d.filelen / 8192; return b; }

/* like libogc2: a new file gets these codes, whatever the card_dir says */
static char gamecode[4] = { '\xff', '\xff', '\xff', '\xff' }, company[2] = { '\xff', '\xff' };
s32 CARD_SetGamecode(const char *g) { memset(gamecode, 0xff, 4); if (g && strlen(g) <= 4) memcpy(gamecode, g, strlen(g) < 4 ? strlen(g) + 1 : 4); return 0; }
s32 CARD_SetCompany(const char *c) { memset(company, 0xff, 2); if (c && strlen(c) <= 2) memcpy(company, c, strlen(c) < 2 ? strlen(c) + 1 : 2); return 0; }
s32 CARD_Init(const char *g, const char *c) { CARD_SetGamecode(g); CARD_SetCompany(c); return 0; }
s32 CARD_Probe(s32 chn) { return present(chn) ? 1 : 0; }
s32 CARD_ProbeEx(s32 chn, s32 *mem, s32 *sect) { if (!present(chn)) return CARD_ERROR_NOCARD; if (mem) *mem = 16; if (sect) *sect = 8192; return 0; }
s32 CARD_Mount(s32 chn, void *w, cardcallback cb) { (void)w; (void)cb; if (!present(chn)) return CARD_ERROR_NOCARD; card[chn].mounted = 1; return 0; }
s32 CARD_Unmount(s32 chn) { card[chn].mounted = 0; return 0; }

static s32 find_from(s32 chn, int start, card_dir *dir)
{
	if (!card[chn].mounted || !present(chn)) return CARD_ERROR_NOCARD;
	for (int i = start; i < ENTRIES; i++)
		if (card[chn].f[i].used) { *dir = card[chn].f[i].d; dir->chn = chn; dir->fileno = i; return 0; }
	return CARD_ERROR_NOFILE;
}
s32 CARD_FindFirst(s32 chn, card_dir *dir, bool showall) { (void)showall; return find_from(chn, 0, dir); }
s32 CARD_FindNext(card_dir *dir) { return find_from(dir->chn, dir->fileno + 1, dir); }

static fentry_t *entry(s32 chn, s32 n) { return chn >= 0 && chn < 2 && n >= 0 && n < ENTRIES && card[chn].f[n].used && card[chn].mounted ? &card[chn].f[n] : NULL; }
s32 CARD_GetStatus(s32 chn, s32 n, card_stat *st) { fentry_t *e = entry(chn, n); if (!e) return CARD_ERROR_NOFILE; *st = e->st; return 0; }
s32 CARD_SetStatus(s32 chn, s32 n, card_stat *st) { fentry_t *e = entry(chn, n); if (!e) return CARD_ERROR_NOFILE; e->st = *st; return 0; }
s32 CARD_GetAttributes(s32 chn, s32 n, u8 *a) { fentry_t *e = entry(chn, n); if (!e) return CARD_ERROR_NOFILE; *a = e->attr; return 0; }
s32 CARD_SetAttributes(s32 chn, s32 n, u8 a) { fentry_t *e = entry(chn, n); if (!e) return CARD_ERROR_NOFILE; e->attr = a; return 0; }

s32 CARD_OpenEntry(s32 chn, card_dir *d, card_file *f) { fentry_t *e = entry(chn, d->fileno); if (!e) return CARD_ERROR_NOFILE; f->chn = chn; f->filenum = d->fileno; f->len = e->d.filelen; f->offset = 0; return 0; }
s32 CARD_Close(card_file *f) { (void)f; return 0; }
s32 CARD_Read(card_file *f, void *buf, u32 len, u32 off)
{
	fentry_t *e = entry(f->chn, f->filenum);
	if (!e) return CARD_ERROR_NOFILE;
	if (len % 512 || off % 512 || off + len > e->d.filelen) { fprintf(stderr, "MISUSE: CARD_Read %u at %u\n", len, off); return CARD_ERROR_IOERROR; }
	memcpy(buf, e->data + off, len);
	return 0;
}
s32 CARD_Write(card_file *f, const void *buf, u32 len, u32 off)
{
	fentry_t *e = entry(f->chn, f->filenum);
	if (!e) return CARD_ERROR_NOFILE;
	if (len % 8192 || off % 8192 || off + len > e->d.filelen) { fprintf(stderr, "MISUSE: CARD_Write %u at %u\n", len, off); return CARD_ERROR_IOERROR; }
	memcpy(e->data + off, buf, len);
	return 0;
}
s32 CARD_CreateEntry(s32 chn, card_dir *d, card_file *f)
{
	if (!card[chn].mounted || !present(chn)) return CARD_ERROR_NOCARD;
	for (int i = 0; i < ENTRIES; i++)
		if (card[chn].f[i].used && !memcmp(card[chn].f[i].d.filename, d->filename, CARD_FILENAMELEN) &&
		    !memcmp(card[chn].f[i].d.gamecode, d->gamecode, 4) && !memcmp(card[chn].f[i].d.company, d->company, 2)) return CARD_ERROR_EXIST;
	if (used_blocks(chn) + d->filelen / 8192 > BLOCKS - 5) return CARD_ERROR_INSSPACE;
	for (int i = 0; i < ENTRIES; i++) {
		if (card[chn].f[i].used) continue;
		fentry_t *e = &card[chn].f[i];
		memset(e, 0, sizeof(*e));
		e->used = 1;
		e->d = *d;
		e->d.fileno = i;
		memset(e->d.gamecode, 0, 4);
		memset(e->d.company, 0, 2);
		if ((u8)gamecode[0] != 0xff) { memcpy(e->d.gamecode, gamecode, 4); memcpy(e->d.company, company, 2); }
		e->data = calloc(1, d->filelen);
		memcpy(e->st.filename, d->filename, CARD_FILENAMELEN);
		memcpy(e->st.gamecode, e->d.gamecode, 4);
		memcpy(e->st.company, e->d.company, 2);
		e->st.len = d->filelen;
		f->chn = chn; f->filenum = i; f->len = d->filelen; f->offset = 0;
		return 0;
	}
	return CARD_ERROR_NOENT;
}
s32 CARD_DeleteEntry(s32 chn, card_dir *d)
{
	fentry_t *e = entry(chn, d->fileno);
	if (!e) return CARD_ERROR_NOFILE;
	free(e->data);
	memset(e, 0, sizeof(*e));
	return 0;
}
