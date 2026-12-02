/*
 * gbp_impl.h - Game Boy Player detection, included into main.c.
 * The GBP sits on the Hi-Speed Port: register r is reached with 32-byte ARAM DMA at r << 20
 * (0x10 test: reads back inverted, 0x14 control, 0x15/0x19 SIO, 0x1c keypad, 0x1d IRQ,
 * 0x11 video, 0x18 audio). See Dolphin's HSP_DeviceGBPlayer.cpp.
 */

#define GBP_REG_TEST    0x10
#define GBP_REG_CONTROL 0x14

#ifndef GCREMOTE_HOST
static int gbp_ar_ready;

static void gbp_dma(int write, u32 reg, u8 *buf)
{
	if (!gbp_ar_ready) {
		AR_Init(NULL, 0);
		gbp_ar_ready = 1;
	}
	if (write) DCFlushRange(buf, 32);
	else DCInvalidateRange(buf, 32);
	AR_StartDMA(write ? AR_MRAMTOARAM : AR_ARAMTOMRAM, (u32)buf, reg << 20, 32);
	while (AR_GetDMAStatus());
	if (!write) DCInvalidateRange(buf, 32);
}
#endif

/* On real hardware the inverted echo only shows on the first read after a write and byte 0
 * is unreliable, so: a constant pattern, read once, bytes 1..31 checked, two patterns. */
static int gbp_detect(u8 *control_out)
{
#ifdef GCREMOTE_HOST
	return 0;
#else
	static u8 pattern[32] ATTRIBUTE_ALIGN(32), back[32] ATTRIBUTE_ALIGN(32), ctl[32] ATTRIBUTE_ALIGN(32);
	static const u8 tries[2] = { 0x5A, 0xC3 };
	int ok = 1;
	ST_LOCK();
	for (int k = 0; k < 2 && ok; k++) {
		memset(pattern, tries[k], 32);
		gbp_dma(1, GBP_REG_TEST, pattern);
		gbp_dma(0, GBP_REG_TEST, back);
		for (int i = 1; i < 32; i++) if (back[i] != (u8)~tries[k]) ok = 0;
	}
	if (ok && control_out) { gbp_dma(0, GBP_REG_CONTROL, ctl); *control_out = ctl[0]; }
	ST_UNLOCK();
	return ok;
#endif
}

/* gbp debug: raw register dumps */
static void gbp_debug(term *t)
{
#ifdef GCREMOTE_HOST
	term_puts(t, "not in the test build\n");
#else
	static u8 back[32] ATTRIBUTE_ALIGN(32);
	static const u8 regs[] = { 0x10, 0x14, 0x15, 0x19, 0x1c, 0x1d, 0x11, 0x18 };
	ST_LOCK();
	for (unsigned r = 0; r < sizeof(regs); r++) {
		gbp_dma(0, regs[r], back);
		term_printf(t, "reg 0x%02x:", regs[r]);
		for (int i = 0; i < 32; i++) term_printf(t, " %02x", back[i]);
		term_puts(t, "\n");
	}
	ST_UNLOCK();
#endif
}

static void cmd_gbp(term *t, int argc, char **argv)
{
	if (argc > 1 && !strcmp(argv[1], "debug")) { gbp_debug(t); return; }
	u8 ctl = 0;
	if (!gbp_detect(&ctl)) { term_err(t, "No Game Boy Player found.\n"); return; }
	term_printf(t, "Game Boy Player found (control register 0x%02x).\n", ctl);
}
