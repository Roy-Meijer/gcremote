/* The few GBA registers and BIOS calls the payload needs (instead of libgba). */
#ifndef GBA_H
#define GBA_H
#include <stdint.h>
#include <string.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef int32_t s32;
typedef volatile uint16_t vu16;
typedef volatile uint32_t vu32;

#define REG_BASE      0x04000000
#define REG_DISPCNT   (*(vu16 *)(REG_BASE + 0x000))
#define REG_VCOUNT    (*(vu16 *)(REG_BASE + 0x006))     /* read only: the scanline, 160..227 is the vertical blank */
#define REG_SNDSTAT   (*(vu16 *)(REG_BASE + 0x084))
#define REG_SNDBIAS   (*(vu16 *)(REG_BASE + 0x088))
#define REG_TM0CNT_L  (*(vu16 *)(REG_BASE + 0x100))     /* timer 0: 1024 cycles a tick */
#define REG_TM0CNT_H  (*(vu16 *)(REG_BASE + 0x102))
#define REG_TM1CNT_L  (*(vu16 *)(REG_BASE + 0x104))     /* timer 1: counts timer 0's overflows */
#define REG_TM1CNT_H  (*(vu16 *)(REG_BASE + 0x106))
#define REG_DMA3SAD   (*(vu32 *)(REG_BASE + 0x0d4))
#define REG_DMA3DAD   (*(vu32 *)(REG_BASE + 0x0d8))
#define REG_DMA3CNT   (*(vu32 *)(REG_BASE + 0x0dc))
#define REG_HS_CTRL   (*(vu16 *)(REG_BASE + 0x140))     /* JOYCNT */
#define REG_JOYRE     (*(vu32 *)(REG_BASE + 0x150))
#define REG_JOYTR     (*(vu32 *)(REG_BASE + 0x154))
#define REG_JOYSTAT   (*(vu16 *)(REG_BASE + 0x158))
#define REG_IME       (*(vu16 *)(REG_BASE + 0x208))
#define VRAM          ((vu16 *)0x06000000)

/* BIOS SoundBias/MidiKey2Freq trick that reads BIOS bytes (Dark Fader) */
static inline u32 MidiKey2Freq(const void *wa, u8 mk, u8 fp)
{
	register u32 r0 asm("r0") = (u32)wa;
	register u32 r1 asm("r1") = mk;
	register u32 r2 asm("r2") = fp;
	asm volatile("swi 0x1f" : "+r"(r0), "+r"(r1), "+r"(r2) : : "r3", "memory");
	return r0;
}
#endif
