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

int main(void)
{
	u32 i, known = 0, savesize = 0, sum;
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
				savesize = gamesize < 0 ? 0 : SaveSize(save_data, gamesize);
				memcpy(header, (const void *)0x080000A0, sizeof(header));
				known = gamesize >= 0;
			}
			xchg(SIO_READY);
			xchg(gamesize);
			xchg(savesize);
			for (i = 0; i < 0xC0; i += 4) xchg(*(vu32 *)(0x08000000 + i));
			break;
		case SIO_DUMP:
			xchg(SIO_READY);
			for (i = 0, sum = 0; i < (u32)gamesize; i += 4) { u32 w = *(vu32 *)(0x08000000 + i); sum += w; xchg(w); }
			xchg(sum);
			break;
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
		case SIO_BIOS:
			xchg(SIO_READY);
			for (i = 0, sum = 0; i < 0x4000; i += 4) { u32 w = bios_word(i); sum += w; xchg(w); }
			xchg(sum);
			break;
		}
		REG_IME = ime;
	}
}
