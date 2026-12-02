#ifndef SHIM_GCSD_H
#define SHIM_GCSD_H
#include "../fat.h"
static inline bool shim_io_present(DISC_INTERFACE *io) { return shim_dir_exists(io->name); }
static inline DISC_INTERFACE *get_io_gcsda(void) { static DISC_INTERFACE d = {shim_io_present, shim_io_present, "sda"}; return &d; }
static inline DISC_INTERFACE *get_io_gcsdb(void) { static DISC_INTERFACE d = {shim_io_present, shim_io_present, "sdb"}; return &d; }
static inline DISC_INTERFACE *get_io_gcsd2(void) { static DISC_INTERFACE d = {shim_io_present, shim_io_present, "sd2"}; return &d; }
#endif
