/* Host-test shim for the SD library: a card slot holds a card when a directory
 * called "<name>:" exists in the cwd. main.c builds paths like "sda:/Games/x",
 * which on Linux are plain relative paths. Creating or removing that directory
 * while the server runs plays the part of inserting or pulling a card. */
#ifndef SHIM_FAT_H
#define SHIM_FAT_H
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include "gctypes.h"

typedef struct DISC_INTERFACE_STRUCT DISC_INTERFACE;
struct DISC_INTERFACE_STRUCT {
	bool (*startup)(DISC_INTERFACE *);
	bool (*isInserted)(DISC_INTERFACE *);
	const char *name;
};
typedef struct { int unused; } DvmFsDriver;
static const DvmFsDriver g_exfatFsDriver;
static const DvmFsDriver g_vfatFsDriver;

static inline bool shim_dir_exists(const char *name)
{
	char p[64];
	struct stat st;
	snprintf(p, sizeof(p), "%s:", name);
	return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}
static inline bool dvmRegisterFsDriver(const DvmFsDriver *d) { (void)d; return true; }
static inline unsigned dvmProbeMountDiscIface(const char *name, DISC_INTERFACE *io, unsigned pages, unsigned spp)
{
	(void)pages; (void)spp;
	return io && io->startup(io) && io->isInserted(io) && shim_dir_exists(name) ? 1 : 0;
}
static inline bool fatUnmount(const char *name)
{
	static const char *known[] = { "sda", "sdb", "sd2", "gcl", "mmca", "mmcb", "mmc2" };
	int ok = 0;
	for (unsigned i = 0; i < sizeof(known) / sizeof(known[0]); i++) ok |= !strcmp(name, known[i]);
	if (!ok) return false;                     /* no extra partitions in the shim */
	printf("fatUnmount %s\n", name);
	return true;
}
#endif
