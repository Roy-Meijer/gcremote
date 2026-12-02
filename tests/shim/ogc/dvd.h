/* Host-test shim: the GC Loader is "inserted" while a directory "gcl:" exists. */
#ifndef SHIM_DVD_H
#define SHIM_DVD_H
#include "../sdcard/gcsd.h"
static DISC_INTERFACE __io_gcode = { shim_io_present, shim_io_present, "gcl" };
#endif
