/*
 * exiguard.c - the console's EXI bus, looked at with limits. See exiguard.h.
 */
#include <stdbool.h>
#include <unistd.h>
#include <gccore.h>
#include <ogc/exi.h>
#include <ogc/mmce.h>
#include <ogc/timesupp.h>
#include <ogc/lwp_watchdog.h>
#include <sdcard/gcsd.h>
#include <sdcard/card_cmn.h>
#include <sdcard/card_io.h>
#include "exiguard.h"

#define BBA_ID_MASK    (~0xffu)
#define BBA_ID         0x04020200u

/* DISC_INTERFACE with the fields the startup has to set (the header makes them read-only for everybody else) */
typedef struct {
	uint32_t ioType, features;
	FN_MEDIUM_STARTUP startup;
	FN_MEDIUM_ISINSERTED isInserted;
	FN_MEDIUM_READSECTORS readSectors;
	FN_MEDIUM_WRITESECTORS writeSectors;
	FN_MEDIUM_ERASESECTORS eraseSectors;
	FN_MEDIUM_FLUSH flush;
	FN_MEDIUM_SHUTDOWN shutdown;
	sec_t numberOfSectors;
	uint32_t sectorsPerBlock, bytesPerSector;
} disc_rw;
_Static_assert(sizeof(disc_rw) == sizeof(DISC_INTERFACE), "DISC_INTERFACE layout");

static u32 ms_now(void) { return (u32)ticks_to_millisecs(gettime()); }

/* ---------- Broadband Adapter ---------- */

/* the same two ways libogc's own driver talks to the chip (gcif.c): a command register (two byte request) and a
 * normal register (four byte request). The caller holds the EXI lock of channel 0. */
static void bba_cmd_out8(u8 reg, u8 val)
{
	u16 req = (u16)(reg << 8) | 0x4000;
	if (!EXI_Select(EXI_CHANNEL_0, EXI_DEVICE_2, EXI_SPEED32MHZ)) return;
	EXI_ImmEx(EXI_CHANNEL_0, &req, sizeof(req), EXI_WRITE);
	EXI_ImmEx(EXI_CHANNEL_0, &val, sizeof(val), EXI_WRITE);
	EXI_Deselect(EXI_CHANNEL_0);
}

static void bba_out8(u8 reg, u8 val)
{
	u32 req = ((u32)reg << 8) | 0xC0000000;
	if (!EXI_Select(EXI_CHANNEL_0, EXI_DEVICE_2, EXI_SPEED32MHZ)) return;
	EXI_ImmEx(EXI_CHANNEL_0, &req, sizeof(req), EXI_WRITE);
	EXI_ImmEx(EXI_CHANNEL_0, &val, sizeof(val), EXI_WRITE);
	EXI_Deselect(EXI_CHANNEL_0);
}

static void bba_silence(void)
{
	bba_cmd_out8(0x02, 0x00);        /* all interrupts masked at the chip (BBA_CMD_IRMASKALL) */
	bba_cmd_out8(0x03, 0xE0);        /* the three pending bits cleared */
	bba_out8(0x08, 0x00);            /* BBA_IMR: no interrupt source */
	bba_out8(0x09, 0xFF);            /* BBA_IR: what is pending, cleared */
}

/* If the adapter raises its interrupt before the network is started there is no handler for it, and the line stays
 * asserted. This one answers it the way libogc's driver would, and is replaced by that driver when the network starts.
 * An adapter that ignores the writes (a clone) keeps the line asserted and this would be called without end: after
 * STORM_CALLS calls within STORM_MS it takes itself away again, which masks the line while nothing else in channel 0
 * has a callback (exig_serial_port1_noisy). */
#define STORM_CALLS 64
#define STORM_MS    100
static volatile int bba_noisy;
static u32 storm_t0, storm_n;

static s32 bba_quiet_handler(s32 chn, s32 dev)
{
	u32 now = ms_now();
	if (!storm_n || (u32)(now - storm_t0) > STORM_MS) { storm_t0 = now; storm_n = 0; }
	if (++storm_n >= STORM_CALLS) {
		bba_noisy = 1;
		EXI_RegisterEXICallback(EXI_CHANNEL_2, NULL);
		return 1;
	}
	if (!EXI_Lock(EXI_CHANNEL_0, EXI_DEVICE_2, bba_quiet_handler)) return 1;   /* called again when the channel is free */
	bba_silence();
	EXI_Unlock(EXI_CHANNEL_0);
	return 1;
}

u32 exig_quiet_serial_port1(void)
{
	u32 id = 0;
	if (!EXI_GetID(EXI_CHANNEL_0, EXI_DEVICE_2, &id)) return 0;
	if ((id & BBA_ID_MASK) != BBA_ID) return id;
	if (EXI_Lock(EXI_CHANNEL_0, EXI_DEVICE_2, NULL)) {
		bba_silence();
		EXI_Unlock(EXI_CHANNEL_0);
	}
	EXI_RegisterEXICallback(EXI_CHANNEL_2, bba_quiet_handler);
	return id;
}

int exig_serial_port1_noisy(void) { return bba_noisy; }

/* ---------- limits ---------- */

int exig_wait_present(int chan, u32 ms)
{
	u32 t0 = ms_now();
	for (;;) {
		s32 r = EXI_ProbeEx(chan);
		if (r == 1) return 1;
		if (r < 0) return 0;                       /* nothing in it */
		if ((u32)(ms_now() - t0) >= ms) return 0;  /* present but not settled, or its ID cannot be read */
		usleep(10000);
	}
}

/* ---------- SD adapters ---------- */

/* libogc's gcsd startup, except that slot A only ever uses device 0 (it would otherwise go on to device 2 of the
 * channel, the Broadband Adapter, and send it SD commands) and that nothing waits without end. */
static bool sd_tables_ready;

bool exig_sd_startup(DISC_INTERFACE *odisc)
{
	disc_rw *disc = (disc_rw *)odisc;
	s32 chan = (char)disc->ioType - '0';
	if (disc->ioType < DEVICE_TYPE_GAMECUBE_SD(0) || disc->ioType > DEVICE_TYPE_GAMECUBE_SD(2)) return false;
	if (sdgecko_isInitialized(chan)) return true;
	if (!sd_tables_ready) { sdgecko_initIODefault(); sd_tables_ready = true; }

	u32 dev = sdgecko_getDevice(chan);
	if (chan == EXI_CHANNEL_0 && dev != EXI_DEVICE_0) { sdgecko_setDevice(chan, EXI_DEVICE_0); dev = EXI_DEVICE_0; }
	if (!exig_wait_present(chan, 1500)) return false;

	s32 ret = sdgecko_preIO(chan);
	if (ret != CARDIO_ERROR_READY && chan != EXI_CHANNEL_0) {
		sdgecko_setDevice(chan, dev == EXI_DEVICE_0 ? EXI_DEVICE_2 : EXI_DEVICE_0);
		ret = sdgecko_preIO(chan);
	}
	if (ret != CARDIO_ERROR_READY) { sdgecko_setDevice(chan, dev); return false; }

	if (chan == EXI_CHANNEL_0) {
		disc->features |= FEATURE_GAMECUBE_SLOTA;
		disc->features &= ~FEATURE_GAMECUBE_PORT1;
	}
	if (PERM_WRITE_PROTECT(chan) || TMP_WRITE_PROTECT(chan)) disc->features &= ~FEATURE_MEDIUM_CANWRITE;
	else disc->features |= FEATURE_MEDIUM_CANWRITE;
	switch (CSD_STRUCTURE(chan)) {
		case 0:  disc->numberOfSectors = ((C_SIZE(chan) + 1) << (C_SIZE_MULT(chan) + 2)) << (READ_BL_LEN(chan) - 9); break;
		case 1:  disc->numberOfSectors = (C_SIZE1(chan) + 1LL) << 10; break;
		case 2:  disc->numberOfSectors = (C_SIZE2(chan) + 1LL) << 10; break;
		default: disc->numberOfSectors = ~0; break;
	}
	return true;
}

bool exig_sd_inserted(DISC_INTERFACE *disc)
{
	s32 chan = (char)disc->ioType - '0';
	if (disc->ioType < DEVICE_TYPE_GAMECUBE_SD(0) || disc->ioType > DEVICE_TYPE_GAMECUBE_SD(2)) return false;
	if (!exig_wait_present(chan, 1500)) return false;
	return sdgecko_isInserted(chan);
}

bool exig_mmce_startup(DISC_INTERFACE *disc)
{
	s32 chan = (char)disc->ioType - '0';
	if (disc->ioType < DEVICE_TYPE_GAMECUBE_MMCE(0) || disc->ioType > DEVICE_TYPE_GAMECUBE_MMCE(2)) return false;
	if (!exig_wait_present(chan, 1500)) return false;
	return disc->startup ? disc->startup(disc) : false;
}
