/* Starting another DOL from memory (dolrun.c), and checking one first (dolcheck.c). */
#ifndef GCREMOTE_DOLRUN_H
#define GCREMOTE_DOLRUN_H

/* NULL when the buffer holds a startable DOL, otherwise a short reason. */
const char *dol_check(const unsigned char *dol, unsigned int len);

/* Starts the DOL held in memory with argv[0] = path (may be NULL). Does not return when it works. */
int run_dol(unsigned char *dol, unsigned int len, const char *path);

#endif
