/*
 * exiguard.h - the console's EXI bus, looked at with limits (start path, see DEVELOPING.md "Start").
 * libogc2 waits without end in a few places while a device is being started; the library is pinned and not changed,
 * so gcremote looks first, with a deadline, and only then calls the library. Console build only.
 */
#ifndef EXIGUARD_H
#define EXIGUARD_H

#include <stdbool.h>
#include <gccore.h>
#include <ogc/disc_io.h>

/* Quiets a Broadband Adapter (or a clone) in serial port 1 before any other device is looked at: its interrupt
 * line is shared with the memory card slot A callback, an adapter that holds it asserted froze the console.
 * Returns the EXI ID of what is in serial port 1 (0 = nothing answered); only a Broadband Adapter's ID is quieted. */
u32 exig_quiet_serial_port1(void);

/* 1 when the adapter in serial port 1 kept interrupting although it was quieted: its handler was taken away again.
 * Nothing in slot A that registers an EXI callback (memory card, MMCE) may be started then: that would unmask the
 * shared line again with no one to answer it. */
int exig_serial_port1_noisy(void);

/* Waits at most ms for the device in EXI channel chan (0 slot A, 1 slot B, 2 serial port 2) to be present and settled.
 * 1 = ready, 0 = nothing there, or still not settled when the time ran out. */
int exig_wait_present(int chan, u32 ms);

/* Startup of a Gecko-type SD adapter and of an MMCE with a time limit. SD in slot A is only looked for on
 * device 0: device 2 of channel 0 is the Broadband Adapter's chip select. disc is the library's own interface. */
bool exig_sd_startup(DISC_INTERFACE *disc);
bool exig_mmce_startup(DISC_INTERFACE *disc);

/* The library's isInserted waits without end for a device that is present but does not settle */
bool exig_sd_inserted(DISC_INTERFACE *disc);

#endif
