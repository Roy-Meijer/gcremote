/* Host-test shim: an MMCE is "inserted" while a directory "mmca:" (mmcb:, mmc2:) exists. */
#ifndef SHIM_MMCE_H
#define SHIM_MMCE_H
#include "../sdcard/gcsd.h"
static DISC_INTERFACE __io_mmcea = { shim_io_present, shim_io_present, "mmca" };
static DISC_INTERFACE __io_mmceb = { shim_io_present, shim_io_present, "mmcb" };
static DISC_INTERFACE __io_mmce2 = { shim_io_present, shim_io_present, "mmc2" };
#endif
