/* DOL loader, adapted from Swiss' SideStep (see sidestep.c). */
#ifndef GCREMOTE_SIDESTEP_H
#define GCREMOTE_SIDESTEP_H

/* NULL when the buffer holds a startable DOL, otherwise a short reason. */
const char *dol_check(const unsigned char *dol, unsigned int len);

/* Starts the DOL held in memory, passing argv[0] = path (may be NULL), the way Swiss does.
 * Does not return on success; returns 0 if refused. */
int run_dol(unsigned char *dol, unsigned int len, const char *path);

#endif
