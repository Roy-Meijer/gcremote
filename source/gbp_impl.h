/*
 * gbp_impl.h - Game Boy Player detection, included into main.c.
 * The GBP sits on the Hi-Speed Port: register r is reached with 32-byte ARAM DMA at r << 20
 * (0x10 test: reads back inverted, 0x14 control, 0x15/0x19 SIO, 0x1c keypad, 0x1d IRQ,
 * 0x11 video, 0x18 audio). See Dolphin's HSP_DeviceGBPlayer.cpp.
 */

#define GBP_REG_TEST    0x10
#define GBP_REG_CONTROL 0x14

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
	if (ok && control_out) { gbp_dma(0, GBP_REG_CONTROL, ctl); *control_out = ctl[31]; }
	ST_UNLOCK();
	return ok;
#endif
}

/* gbp debug: raw register dumps. The registers are read into a buffer under the lock and shown after it is given back: a client that
 * stops reading cannot hold the devices. */
static void gbp_debug(term *t)
{
#ifdef GCREMOTE_HOST
	term_puts(t, "not in the test build\n");
#else
	static u8 back[8][32] ATTRIBUTE_ALIGN(32);
	static const u8 regs[] = { 0x10, 0x14, 0x15, 0x19, 0x1c, 0x1d, 0x11, 0x18 };
	ST_LOCK();
	for (unsigned r = 0; r < sizeof(regs); r++) gbp_dma(0, regs[r], back[r]);
	ST_UNLOCK();
	for (unsigned r = 0; r < sizeof(regs); r++) {
		term_printf(t, "reg 0x%02x:", regs[r]);
		for (int i = 0; i < 32; i++) term_printf(t, " %02x", back[r][i]);
		term_puts(t, "\n");
	}
#endif
}

/* the cartridge worker is using the Player (a save change, a ROM read): the shell does not touch its registers meanwhile */
static int gba_worker_busy(void)
{
	return gba_dumping || gba_changing || gba_want_dump || atomic_load(&gba_req.state);
}

static void cmd_gbp(term *t, int argc, char **argv)
{
	if (gba_worker_busy()) { term_err(t, "The cartridge reader is busy: try again when it is done.\n"); return; }
	if (argc > 1 && !strcmp(argv[1], "debug")) { gbp_debug(t); return; }
	u8 ctl = 0;
	if (!gbp_detect(&ctl)) { term_err(t, "No Game Boy Player found.\n"); return; }
	{ char hx[12]; term_printf(t, LW_GBP " found (control register %s)\n", fmt_hex(hx, ctl, 2)); }
	char read[24];
	gb_read_text(read, sizeof(read));
	if (read[0]) term_printf(t, DEVN_GBPLAYER ": %s\n", read);
}
