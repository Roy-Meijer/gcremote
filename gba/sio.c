/*
 * GBA side inside a Game Boy Player: sent by gcremote as a Normal-mode multiboot program.
 * The GameCube is the serial master; every step is one 32-bit exchange (source/gbpsio.h). Before each
 * answer the GBA offers SIO_READY, so the GameCube knows it is in step again.
 */
#include "cart.h"
#include "../source/gbpsio.h"

#define REG_SIODATA32 (*(vu32 *)(REG_BASE + 0x120))
#define REG_SIOCNT    (*(vu16 *)(REG_BASE + 0x128))
#define REG_RCNT      (*(vu16 *)(REG_BASE + 0x134))
#define SIO_SO_HIGH   0x0008
#define SIO_START     0x0080
#define SIO_32BIT     0x1000

/* our data line is low only while we wait for a word: the GameCube clocks one when it sees that.
 * The line level written together with the start bit is put out when the word is through (GBATEK). */
static u32 xchg(u32 out)
{
	REG_SIODATA32 = out;
	REG_SIOCNT = SIO_32BIT;
	REG_SIOCNT = SIO_32BIT | SIO_START | SIO_SO_HIGH;
	while (REG_SIOCNT & SIO_START);
	return REG_SIODATA32;
}

/* Game Boy Color mode by software, after AntonioND's gba-switch-to-gbc (MIT) and GB Cart Doctor.
 * The registers get the values the BIOS sets before it enters that mode; the Game Boy program goes
 * into IWRAM, one byte per word: that is the Game Boy's video memory at 0x8000. With the boot ROM
 * off and the slot empty the Game Boy CPU starts at address 0 and slides to 0x8000. */
#define R16(o) (*(vu16 *)(REG_BASE + (o)))
#define R32(o) (*(vu32 *)(REG_BASE + (o)))
static void to_gbc(const u8 *prog, u32 n)
{
	u32 i;
	REG_IME = 0;
	R16(0x002) = 0;
	R16(0x008) = 0; R16(0x00A) = 0; R16(0x00E) = 0;
	R16(0x020) = 0x0100; R16(0x022) = 0; R16(0x024) = 0; R16(0x026) = 0x0100;
	R16(0x030) = 0x0100; R16(0x032) = 0; R16(0x034) = 0; R16(0x036) = 0x0100;
	R32(0x038) = 0; R32(0x03C) = 0;
	R16(0x040) = 0; R16(0x042) = 0; R16(0x044) = 0; R16(0x046) = 0; R16(0x048) = 0; R16(0x04A) = 0;
	R16(0x04C) = 0; R16(0x050) = 0; R16(0x052) = 0; R16(0x054) = 0;
	for (i = 0x010; i < 0x020; i += 2) R16(i) = 0;
	R16(0x060) = 0; R16(0x062) = 0; R16(0x064) = 0; R16(0x068) = 0; R16(0x06C) = 0;
	R16(0x070) = 0; R16(0x072) = 0; R16(0x074) = 0; R16(0x078) = 0; R16(0x07C) = 0;
	R16(0x080) = 0; R16(0x084) = 0;
	for (i = 0x0B0; i < 0x0E0; i += 4) R32(i) = 0;
	for (i = 0x100; i < 0x110; i += 4) R32(i) = 0;
	R16(0x132) = 0;
	R16(0x128) = 0;                                        /* serial port as after a reset */
	R16(0x134) = 0x8000;
	*(vu16 *)0x05000000 = 0x0000;
	*(vu16 *)0x05000002 = 0x7FFF;
	R16(0x00C) = 0x4180;
	R32(0x028) = 0xFFFFD800;
	R32(0x02C) = 0xFFFFF800;
	R16(0x082) = 0x88C2;
	R16(0x088) = 0xC200;
	volatile u8 *iw = (volatile u8 *)0x03000000;
	for (i = 0; i < 0x4000; i++) iw[i] = 0;
	for (i = 0; i < n; i++) iw[i * 4] = prog[i];
	R16(0x200) = 0;
	R16(0x202) = 0xFFFF;
	*(vu16 *)0x06007FFC = 0x0408;                          /* DISPCNT: only BIOS code may set bit 3 */
	/* the last steps run from VRAM: EWRAM and IWRAM change hands with the switch */
	extern const u16 gbc_stub[], gbc_stub_end[];
	for (i = 0; i < (u32)(gbc_stub_end - gbc_stub); i++) *(vu16 *)(0x06007000 + 2 * i) = gbc_stub[i];
	((void (*)(void))0x06007001)();
	for (;;);
}

asm(".pushsection .text.gbcstub,\"ax\",%progbits\n"
    ".align 2\n.global gbc_stub\n.global gbc_stub_end\n.thumb\n"
    "gbc_stub:\n"
    "  ldr r0, 1f\n  ldr r1, 2f\n  mov r2, #1\n  swi 0x0B\n"          /* CpuSet: DISPCNT = 0x0408 */
    "  ldr r3, 3f\n  ldr r4, 4f\n  str r4, [r3]\n"                       /* Game Boy boot ROM off */
    "  swi 0x02\n5: b 5b\n"
    ".align 2\n1: .word 0x06007FFC\n2: .word 0x04000000\n3: .word 0x04000800\n4: .word 0x0D000028\n"
    "gbc_stub_end:\n.popsection\n");

int main(void)
{
	u32 i, known = 0, savesize = 0, sum;
	int unclear = 0;                                       /* an EEPROM of 512 bytes or 8 KiB: gcremote names the size */
	s32 gamesize = -1;
	u8 header[0x20];
	REG_RCNT = 0;
	REG_SIOCNT = SIO_32BIT | SIO_SO_HIGH;
	REG_SNDSTAT = 0;
	REG_SNDBIAS = 0;
	REG_WAITCNT = 0x0317;
	for (;;) {
		xchg(SIO_READY);
		u32 cmd = xchg(0);
		if ((cmd & 0xFFFF0000) != SIO_CMD) continue;
		u32 ime = REG_IME;
		REG_IME = 0;
		switch (cmd & 0xFF) {
		case SIO_INFO:
			if (!known || memcmp(header, (const void *)0x080000A0, sizeof(header))) {
				gamesize = game_size();
				savesize = save_size(gamesize, &unclear);
				memcpy(header, (const void *)0x080000A0, sizeof(header));
				/* kept only when the GameCube would take it (gbplink.c live_info): a cartridge measured while it went in
				 * stayed "not found" until it was taken out (console, 6 Dec); now it is measured again on the next look */
				known = gamesize >= (1 << 20) && gamesize <= (32 << 20) && !(gamesize & (gamesize - 1)) &&
				        (savesize == 0 || savesize == 0x200 || savesize == 0x2000 || savesize == 0x8000 || savesize == 0x10000 || savesize == 0x20000);
			}
			xchg(SIO_READY);
			xchg(gamesize);
			xchg(savesize | (unclear ? SAVE_SIZE_UNCLEAR : 0));
			for (i = 0; i < 0xC0; i += 4) xchg(*(vu32 *)(0x08000000 + i));
			break;
		case SIO_READ: {                                       /* a part of the ROM: two running checks catch a lost or doubled word */
			xchg(SIO_READY);
			u32 off = xchg(0), len = xchg(0), a = 0, b = 0;
			if (gamesize < 0 || (off & 3) || (len & 3) || off > (u32)gamesize || len > (u32)gamesize - off) len = 0;
			xchg(len);
			for (i = 0; i < len; i += 4) { u32 w = *(vu32 *)(0x08000000 + off + i); a += w; b += a; xchg(w); }
			xchg(a);
			xchg(b);
			break;
		}
		case SIO_SAVE_READ:
			get_save(savesize);
			xchg(SIO_READY);
			xchg(savesize);
			for (i = 0, sum = 0; i < savesize; i += 4) { u32 w = *(vu32 *)(save_data + i); sum += w; xchg(w); }
			xchg(sum);
			break;
		case SIO_SAVE_WRITE:
		case SIO_SAVE_CLEAR:
			if ((cmd & 0xFF) == SIO_SAVE_WRITE) for (i = 0; i < savesize; i += 4) *(vu32 *)(save_data + i) = xchg(0);
			else memset(save_data, 0, savesize);
			put_save(savesize);
			xchg(SIO_READY);
			xchg(0);
			break;
		case SIO_SAVE_SIZE: {
			xchg(SIO_READY);
			u32 sz = xchg(0);
			if (unclear && (sz == 0x200 || sz == 0x2000)) savesize = sz;
			xchg(savesize);
			break;
		}
		case SIO_GBC: {
			xchg(SIO_READY);
			u32 n = xchg(0);
			if (n > 0x1000) n = 0x1000;
			for (i = 0, sum = 0; i < n; i += 4) { u32 w = xchg(0); sum += w; *(vu32 *)(save_data + i) = w; }
			xchg(sum);
			if (xchg(0) == (SIO_CMD | SIO_GBC)) to_gbc(save_data, n);
			break;
		}
		case SIO_BIOS:
			xchg(SIO_READY);
			for (i = 0, sum = 0; i < 0x4000; i += 4) { u32 w = bios_word(i); sum += w; xchg(w); }
			xchg(sum);
			break;
		}
		REG_IME = ime;
	}
}
