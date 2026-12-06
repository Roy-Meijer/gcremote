/* gbpsio.h - the words exchanged with gcremote's GBA program inside a Game Boy Player
 * (GameCube side: gbplink.c, GBA side: gba/sio.c) */
#ifndef GBPSIO_H
#define GBPSIO_H
#define SIO_READY      0x52454459u      /* "REDY": the GBA is in step and offers the answer next */
#define SIO_CMD        0x47420000u      /* "GB" + command */
#define SIO_INFO       1                /* -> ROM size (-1: no cartridge), save size, 0xC0 header bytes */
#define SIO_READ       2                /* <- offset, length; -> the length it sends, the ROM words, then two checks (a += w, b += a) */
#define SIO_SAVE_READ  3                /* -> save size, the save, the sum of its words */
#define SIO_SAVE_WRITE 4                /* <- the save; -> 0 when written */
#define SIO_SAVE_CLEAR 5                /* -> 0 when cleared */
#define SIO_BIOS       6                /* -> 16 KB BIOS, the sum of its words */
#define SIO_GBC        7                /* <- size, a Game Boy program; -> sum; <- the command again: switch to Game Boy Color mode */
#endif
