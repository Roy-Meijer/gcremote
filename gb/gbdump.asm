; gbdump: Game Boy side of the Game Boy Player cartridge backup (version 2).
; The GBA switches to Game Boy Color mode with the slot empty and starts this at $8000.
; Work RAM does not work after that switch on the Player, so everything lives in video RAM
; (code runs there only while the screen is off) and high RAM (the key loop, while it is on).
; Once a cartridge is in, it shows the save RAM and then the whole ROM block by block, over and over,
; until it is taken out. The GameCube collects blocks until it has all of them (picture lines: source/gbdecode.h).
; The keys do reach the Game Boy: between two pictures it looks for KEYS_WRITE, and then takes a block
; of save RAM through the keys (see write_mode); a write of no bytes asks for a block instead (see seek).
; While a block is shown, the GameCube holds buttons once
; it has the block (Start, with A and B for the block number mod 4 and Select for a save block) and the
; next block comes at once; without them a block stays up BLOCK_STEPS (~3 s, so a short pause on the
; GameCube costs no block). Two blocks in a row never have
; the same buttons, also where the save ends and the ROM starts.

DEF rP1   EQU $FF00
DEF rLCDC EQU $FF40
DEF rSCY  EQU $FF42
DEF rSCX  EQU $FF43
DEF rLY   EQU $FF44
DEF rVBK  EQU $FF4F
DEF rKEY1 EQU $FF4D
DEF rIE   EQU $FFFF
DEF rBCPS EQU $FF68
DEF rBCPD EQU $FF69

DEF LCDC_ON EQU $81             ; on, tiles $8800 mode, map $9800, BG on

DEF TILES  EQU $8800            ; slot 0 ruler, slots 1-171 lines, 172 blank
DEF BLANK  EQU 172
DEF INFO   EQU $9C00            ; 256 bytes, picture lines 64-71
DEF v_seq   EQU $9D00           ; 2
DEF v_state EQU $9D04
DEF v_kind  EQU $9D05           ; 0 ROM, 1 save RAM, 2 nothing
DEF v_type  EQU $9D06
DEF v_romc  EQU $9D07
DEF v_ramc  EQU $9D08
DEF v_y     EQU $9D09
DEF v_ok    EQU $9D0A           ; cartridge seen in a row
DEF v_pass  EQU $9D0B
DEF v_n     EQU $9D0C           ; 2, blocks in this part
DEF v_sum   EQU $9D0E           ; 4, the two sums of the block shown
DEF v_wblk  EQU $9D12           ; save block of the last write
DEF v_to    EQU $9D13           ; 2, time-out counter while a write is received
DEF v_nb    EQU $9D15           ; high nibble of a byte on its way
DEF v_wlen  EQU $9D16           ; bytes of the write / 16
DEF KEYS_WRITE EQU $5A          ; keys held (buttons << 4 | directions) that ask for a write: key register $A5
DEF IDLE_STEPS  EQU 50          ; picture time in steps of ~16 ms
DEF BLOCK_STEPS EQU 180         ; at most, when the GameCube does not say it has the block


MACRO NEXT_TILE                 ; de += 15: from the high byte of a tile row to the next tile
    ld a, e
    add 15
    ld e, a
    ld a, d
    adc 0
    ld d, a
ENDM

MACRO PUT_SUM                   ; a = byte just written: sum1 (b) += a, sum2 (c) += sum1
    add b
    ld b, a
    add c
    ld c, a
ENDM

; Real start: the GBA starts the CPU here, copied to $8000.
SECTION "entry", ROM0[$0]
    xor a
    ldh [rLCDC], a
    jp vstart

; Emulator start only: copy the first 2 KB to $8000 and run from there, like the GBA does.
SECTION "header", ROM0[$100]
    nop
    jp launch
    ds $4C, 0

SECTION "launch", ROM0[$150]
launch:
    ldh a, [rLY]
    cp 144
    jr c, launch
    xor a
    ldh [rLCDC], a
    ld hl, $8000
    ld de, 0
.copy
    ld a, [de]
    inc de
    ld [hl+], a
    ld a, h
    cp $88
    jr nz, .copy
    jp $8000

SECTION "prog", ROM0[$200]
LOAD "vprog", VRAM[$8200]
vstart:
    di
    ld sp, $FFFE
    xor a
    ldh [rSCX], a
    ldh [rSCY], a

    ld a, $80                   ; all 8 palettes: blue, red, green, white
    ldh [rBCPS], a
    ld c, 8
.pals
    ld hl, palette
    ld b, 8
.pal
    ld a, [hl+]
    ldh [rBCPD], a
    dec b
    jr nz, .pal
    dec c
    jr nz, .pals

    ld hl, attr_zero            ; map attributes all 0, from high RAM: bank 1 hides this code
    ld c, $80
.az
    ld a, [hl+]
    ldh [c], a
    inc c
    ld a, c
    cp $80 + attr_zero_end - attr_zero
    jr nz, .az
    call $FF80
    ld hl, $8000 + hram_src     ; then the key loop over it
    ld c, LOW(hwait)
.hram2
    ld a, [hl+]
    ldh [c], a
    inc c
    ld a, c
    cp LOW(hwait_end)
    jr nz, .hram2
    ld hl, $9C00                ; info staging and variables
    ld bc, $0200
    call zero
    ld hl, TILES + BLANK * 16
    ld bc, 16
    call zero

    ld hl, TILES                ; ruler tile: every row $0F $33 = colours 0 0 2 2 1 1 3 3
    ld b, 8
.ruler
    ld a, $0F
    ld [hl+], a
    ld a, $33
    ld [hl+], a
    dec b
    jr nz, .ruler

    ld hl, $9800                ; map rows 0-8: ruler, then slots r*19+1.. (index = 128 + slot)
    ld d, 129
    ld b, 9
.mrow
    ld a, 128
    ld [hl+], a
    ld c, 19
.mcol
    ld a, d
    ld [hl+], a
    inc d
    dec c
    jr nz, .mcol
    ld a, l
    add 12
    ld l, a
    ld a, h
    adc 0
    ld h, a
    dec b
    jr nz, .mrow
    ld bc, 9 * 32               ; rows 9-17 blank
.mblank
    ld a, LOW(128 + BLANK)
    ld [hl+], a
    dec bc
    ld a, b
    or c
    jr nz, .mblank

    ld b, 4                     ; the first ~half second after the switch drops video RAM writes
.settle
    ld hl, 60000
.settle2
    dec hl
    ld a, h
    or l
    jr nz, .settle2
    dec b
    jr nz, .settle

    xor a                       ; double speed: drawing a picture takes half the time (Pan Docs, FF4D)
    ldh [rIE], a
    ld a, $30
    ldh [rP1], a
    ld a, 1
    ldh [rKEY1], a
    stop
    ldh a, [rKEY1]
    bit 7, a
    jr z, idle                  ; still normal speed: the picture steps stay as they are
    ld a, LOW(4800)             ; twice the count: a picture step stays ~16 ms
    ldh [hshow.steps + 1], a
    ld a, HIGH(4800)
    ldh [hshow.steps + 2], a

idle:
    xor a
    ld [v_ok], a
    ld [v_pass], a
.look
    call cart_check
    ld [v_state], a
    or a
    jr z, .out
    ld a, [v_ok]
    inc a
.out
    ld [v_ok], a
    cp 3                        ; seen three times in a row: start
    jr nc, pass
    ld a, $FF
    ld [v_seq], a
    ld [v_seq+1], a
    ld a, 2
    ld [v_kind], a
    call show
    ld bc, IDLE_STEPS << 8      ; c 0: no button ends it early
    call hshow
    jr .look

; One pass: the save RAM (seq $8000 + block), then the ROM (seq = block), 2 KB per block.
pass:
    ld a, [$0147]
    ld [v_type], a
    ld a, [$0148]
    cp 9
    jr c, .romc
    ld a, 8
.romc
    ld [v_romc], a
    ld a, [$0149]
    cp 6
    jr c, .ramc
    xor a
.ramc
    ld [v_ramc], a
    ld hl, ram_blocks
    add l
    ld l, a
    ld a, h
    adc 0
    ld h, a
    ld a, [hl]
    ld b, a
    ld a, [v_type]              ; MBC2: 512 bytes inside the chip
    cp 5
    jr z, .mbc2
    cp 6
    jr nz, .have
.mbc2
    ld b, 1
.have
    ld a, b
    or a
    jr z, .rom
    ld [v_n], a
    xor a
    ld [v_n+1], a
    ld [v_seq], a
    ld a, $80
    ld [v_seq+1], a
    ld a, 1
    ld [v_kind], a
    ld a, 3
    ld [v_state], a
    call part
    jp c, idle
.rom
    ld a, [v_romc]
    ld hl, 16                   ; 2 KB blocks = 16 << code
    or a
    jr z, .total
.shift
    add hl, hl
    dec a
    jr nz, .shift
.total
    ld a, l
    ld [v_n], a
    ld a, h
    ld [v_n+1], a
    xor a
    ld [v_seq], a
    ld [v_seq+1], a
    ld [v_kind], a
    ld a, 2
    ld [v_state], a
    call part
    jp c, idle
    ld hl, v_pass
    inc [hl]
    jp pass

; Show v_n blocks from v_seq on; carry set if the cartridge went away.
part:
    call cart_check
    or a
    scf
    ret z
    call show
    ld a, [v_seq+1]             ; the buttons that say the GameCube has this block (as read_keys has them):
    and $80                     ; Select for a save block,
    rrca
    ld c, a
    ld a, [v_seq]               ; A and B for its number mod 4,
    and 3
    swap a
    or c
    or $80                      ; Start always
    ld c, a
    ld b, BLOCK_STEPS
    call hshow
    call read_keys              ; does the GameCube ask for a write?
    cp KEYS_WRITE
    jr nz, .go
    call read_keys
    cp KEYS_WRITE
    jp z, write_mode
.go
    ld hl, v_seq
    inc [hl]
    jr nz, .inc
    inc hl
    inc [hl]
.inc
    ld hl, v_n
    ld a, [hl]
    sub 1
    ld [hl+], a
    ld a, [hl]
    sbc 0
    ld [hl-], a
    or [hl]
    jr nz, part
    ret                         ; carry clear

; Draw the picture (screen is off): 64 lines of block data, 8 lines of info.
show:
    xor a
    ld hl, v_sum
    ld [hl+], a
    ld [hl+], a
    ld [hl+], a
    ld [hl], a
    ld a, [v_kind]              ; a block: its two sums, from a read of its own
    cp 2
    jr nc, .info
    call src_begin
    call sum_block
    call src_end
.info
    call fill_info
    call src_begin
    xor a
    ld [v_y], a
.data
    call line
    ld a, [v_y]
    inc a
    ld [v_y], a
    cp 64
    jr nz, .data
    call src_end
    ld hl, INFO
.infolines
    call line
    ld a, [v_y]
    inc a
    ld [v_y], a
    cp 72
    jr nz, .infolines
    ret

; One picture line from 32 bytes at hl (hl += 32), line number v_y.
; Bytes: [ruler tile] y, seq lo, seq hi, 32 data, sum1, sum2, ~y = tile columns 1-19.
line:
    ld a, [v_y]
    ld b, a
    and 7
    add a
    ld e, a
    ld d, HIGH(TILES)           ; de = TILES + (y & 7) * 2
    push hl
    ld hl, 16                   ; column 1
    add hl, de
    ld a, b
    rrca
    rrca
    rrca
    and $1F                     ; tile row
    jr z, .rowdone
    ld de, 19 * 16
.rowadd
    add hl, de
    dec a
    jr nz, .rowadd
.rowdone
    ld d, h
    ld e, l
    pop hl
    ld a, [v_y]
    ld b, a
    ld c, a
    ld [de], a
    inc de
    ld a, [v_seq]
    ld [de], a
    PUT_SUM
    NEXT_TILE
    ld a, [v_seq+1]
    ld [de], a
    inc de
    PUT_SUM
    ld a, [hl+]
    ld [de], a
    PUT_SUM
    NEXT_TILE
REPT 15
    ld a, [hl+]
    ld [de], a
    inc de
    PUT_SUM
    ld a, [hl+]
    ld [de], a
    PUT_SUM
    NEXT_TILE
ENDR
    ld a, [hl+]
    ld [de], a
    inc de
    PUT_SUM
    ld a, b
    ld [de], a
    NEXT_TILE
    ld a, c
    ld [de], a
    inc de
    ld a, [v_y]
    cpl
    ld [de], a
    ret

; Point hl at block v_seq of the ROM or save RAM (mapper set up), or at $0000 when idle.
src_begin:
    ld hl, 0
    ld a, [v_kind]
    cp 1
    jr z, ram_begin
    ret nc
    ld a, [v_seq+1]
    ld d, a
    ld a, [v_seq]
    ld e, a
    and 7
    add a
    add a
    add a
    ld h, a                     ; offset inside the bank: (seq & 7) * $800
    srl d
    rr e
    srl d
    rr e
    srl d
    rr e                        ; de = bank
    ld a, d
    or e
    ret z
    ld a, [v_type]
    dec a
    cp 3
    jr c, .mbc1
    ld a, d                     ; MBC3, MBC5 and the rest
    ld [$3000], a
    ld a, e
    ld [$2100], a
    ld a, h
    add $40
    ld h, a
    ret
.mbc1
    ld a, e
    rlca
    rlca
    rlca
    and 3
    ld b, a                     ; upper two bank bits
    ld a, e
    and $1F
    jr z, .mbc1_low
    ld a, e
    ld [$2100], a
    ld a, b
    ld [$4000], a
    ld a, h
    add $40
    ld h, a
    ret
.mbc1_low                       ; banks $20/$40/$60 only show at $0000 in mode 1
    ld a, 1
    ld [$6000], a
    ld a, b
    ld [$4000], a
    ret

ram_begin:
    ld a, [v_seq]
    ld e, a
    and 3
    add a
    add a
    add a
    add $A0
    ld h, a                     ; $A000 + (seq & 3) * $800
    srl e
    srl e                       ; RAM bank
    ld a, [v_type]
    cp $1C                      ; rumble carts: bit 3 is the motor
    jr c, .norumble
    cp $1F
    jr nc, .norumble
    ld a, e
    and 7
    ld e, a
.norumble
    ld a, $0A
    ld [$0000], a               ; RAM on
    ld a, [v_type]
    dec a
    cp 3
    jr nc, .bank
    ld a, 1
    ld [$6000], a
.bank
    ld a, e
    ld [$4000], a
    ret

src_end:
    ld a, [v_kind]
    cp 1
    jr nz, .rom
    xor a
    ld [$0000], a               ; RAM off
.rom
    ld a, [v_type]
    dec a
    cp 3
    ret nc
    xor a
    ld [$6000], a
    ld [$4000], a
    ret

fill_info:
    ld hl, INFO
    ld a, 'G'
    ld [hl+], a
    ld a, 6                     ; version
    ld [hl+], a
    ld a, [v_state]
    ld [hl+], a
    ld a, [v_pass]
    ld [hl+], a
    ld a, [v_seq]
    ld [hl+], a
    ld a, [v_seq+1]
    ld [hl+], a
    ld a, [v_n]                 ; blocks left in this part
    ld [hl+], a
    ld a, [v_n+1]
    ld [hl+], a
    ld de, v_sum
    ld b, 4
.sum
    ld a, [de]
    inc de
    ld [hl+], a
    dec b
    jr nz, .sum
    ld a, [v_romc]
    ld [hl+], a
    ld a, [v_ramc]
    ld [hl+], a
    push hl
    call cart_check
    pop hl
    ld [hl+], a
    ld a, [v_wblk]
    ld [hl+], a
    ld hl, INFO + 16            ; cartridge header $0100-$014F
    ld de, $0100
    ld b, $50
.hdr
    ld a, [de]
    inc de
    ld [hl+], a
    dec b
    jr nz, .hdr
    ret

; The two sums of the 2 KB block at hl into v_sum: s1 += byte, s2 += s1, 16 bits each, lowest byte first.
; About 12 cycles a byte (a CRC-32 took 47: 6 of the 17 frames a block took).
sum_block:
    ld d, h
    ld e, l
    ld bc, 0                    ; s1
    ld h, b
    ld l, c                     ; s2
.bytes
REPT 4
    ld a, [de]
    inc de
    add c
    ld c, a
    jr nc, :+
    inc b
:
    add hl, bc
ENDR
    ld a, e
    or a
    jr nz, .bytes
    ld a, d
    and 7
    jr nz, .bytes
    ld a, c
    ld [v_sum], a
    ld a, b
    ld [v_sum+1], a
    ld a, l
    ld [v_sum+2], a
    ld a, h
    ld [v_sum+3], a
    ret

; a = 1 if a cartridge with the Nintendo logo is in the slot
cart_check:
    ld hl, $0104
    ld de, logo
    ld b, 48
.loop
    ld a, [de]
    inc de
    cp [hl]
    inc hl
    jr nz, .no
    dec b
    jr nz, .loop
    ld a, 1
    ret
.no
    xor a
    ret

; The keys as the Game Boy sees them, 1 = held: a = buttons << 4 | directions (directions read first).
read_keys:
    ld a, $20
    ldh [rP1], a
    ldh a, [rP1]
    ldh a, [rP1]
    and $0F
    ld d, a
    ld a, $10
    ldh [rP1], a
    ldh a, [rP1]
    ldh a, [rP1]
    and $0F
    swap a
    or d
    cpl
    ld d, a
    ld a, $30
    ldh [rP1], a
    ld a, d
    ret

; Waits for the clock (Right) to change: a = the 4 data bits (the buttons). Carry set when nothing
; changed for about 1 s (2 s at normal speed). e = the clock as last seen.
nib:
    xor a
    ld [v_to], a
    ld [v_to+1], a
.poll
    call read_keys
    ld d, a
    and 1
    cp e
    jr nz, .got
    ld a, [v_to]
    inc a
    ld [v_to], a
    jr nz, .poll
    ld a, [v_to+1]
    inc a
    ld [v_to+1], a
    jr nz, .poll
    scf
    ret
.got
    ld e, a
    ld a, d
    swap a
    and $0F
    or a
    ret

; a = the next byte, as two nibbles (high first); carry set on a time-out.
get_byte:
    call nib
    ret c
    swap a
    ld [v_nb], a
    call nib
    ret c
    ld d, a
    ld a, [v_nb]
    or d
    ret

; a = the number of 2 KB blocks in the cartridge's save RAM
ram_total:
    ld a, [v_type]
    cp 5
    jr z, .one
    cp 6
    jr z, .one
    ld hl, ram_blocks
    ld a, [v_ramc]
    add l
    ld l, a
    ld a, h
    adc 0
    ld h, a
    ld a, [hl]
    ret
.one
    ld a, 1
    ret

zero:                           ; bc bytes at hl
    xor a
    ld [hl+], a
    dec bc
    ld a, b
    or c
    jr nz, zero
    ret

attr_zero:                      ; runs at $FF80: VBK 1, $9800-$9BFF = 0, VBK 0
    db $3E, $01, $E0, $4F, $21, $00, $98, $01, $00, $04
    db $AF, $22, $0B, $78, $B1, $20, $F9, $AF, $E0, $4F, $C9
attr_zero_end:
palette:
    dw $7C00, $001F, $03E0, $7FFF
ram_blocks:
    db 0, 1, 4, 16, 64, 32
logo:
    db $CE, $ED, $66, $66, $CC, $0D, $00, $0B, $03, $73, $00, $83, $00, $0C, $00, $0D
    db $00, $08, $11, $1F, $88, $89, $00, $0E, $DC, $CC, $6E, $E6, $DD, $DD, $D9, $99
    db $BB, $BB, $67, $63, $6E, $0E, $EC, $CC, $DD, $DC, $99, $9F, $BB, $B9, $33, $3E
ENDL
prog_end:
    ASSERT prog_end <= hram_src, "program part must end before the high RAM part"

; A write header with n = 0 asks for no write: the GameCube wants block (hi, ~hi follow) << 8 | v_wblk next, a ROM
; block as it is or $8000 + a save block. The pictures go on from that block, as if the pass had come to it; no
; state picture (a block it cannot be is ignored, as a bad header is).
SECTION "seek", ROM0[$170]
LOAD "seek_code", VRAM[$8170]
seek:
    call get_byte
    jp c, wfail
    ld b, a
    call get_byte
    jp c, wfail
    cpl
    cp b
    jp nz, wsync
    ld a, [v_wblk]
    ld c, a                     ; bc = the block asked for
    bit 7, b
    jr nz, .save
    ld a, [v_romc]              ; ROM blocks: 16 << code
    ld hl, 16
    or a
    jr z, .left
.shift
    add hl, hl
    dec a
    jr nz, .shift
.left
    ld a, l                     ; hl = the blocks from this one to the end
    sub c
    ld l, a
    ld a, h
    sbc b
    ld h, a
    jp c, wsync                 ; not a block of this cartridge
    or l
    jp z, wsync
    xor a                       ; v_kind 0: ROM, state 2
    ld d, 2
    jr .go
.save
    ld a, b
    cp $80
    jp nz, wsync
    call ram_total
    sub c
    jp c, wsync
    jp z, wsync
    ld l, a
    ld h, 0
    ld a, 1                     ; v_kind 1: save RAM, state 3
    ld d, 3
.go
    ld [v_kind], a
    ld a, d
    ld [v_state], a
    ld a, l
    ld [v_n], a
    ld a, h
    ld [v_n+1], a
    ld a, c
    ld [v_seq], a
    ld a, b
    ld [v_seq+1], a
    ld sp, $FFFE
    ld a, [v_kind]
    or a
    jr z, .rom
    call part                   ; the rest of the save, then the ROM as in a pass
    jp c, idle
    jp pass.rom
.rom
    call part
    jp c, idle
    ld hl, v_pass
    inc [hl]
    jp pass
seek_end:
ENDL
    ASSERT seek_end <= $8200, "seek must end before the program part"

; Picture loop, copied to high RAM: screen on for b steps of ~16 ms, then off again. After each step, c (not 0)
; are the buttons (buttons << 4, as read_keys has them) that end it early: the GameCube has the block. The
; buttons of KEYS_WRITE end it early too, so a write does not wait for the rest of the block's time.
SECTION "hram", ROM0[$7C0]
hram_src:
LOAD "hram_code", HRAM[$FF80]
hwait:
hshow:
    ld a, LCDC_ON
    ldh [rLCDC], a
.step
    ldh a, [rSCY]               ; picture 0 or 2 lines lower, so no line always sits across two capture pieces
    xor $FE
    ldh [rSCY], a
.steps
    ld hl, 2400                 ; 4800 at double speed
.wait
    dec hl
    ld a, h
    or l
    jr nz, .wait
    ld a, c
    or a
    jr z, .more
    ld a, $10                   ; the buttons
    ldh [rP1], a
    ldh a, [rP1]
    ldh a, [rP1]
    swap a
    cpl
    and $F0
    cp c
    jr z, .done
    cp KEYS_WRITE & $F0
.done
    ld a, $30
    ldh [rP1], a
    jr z, .vblank
.more
    dec b
    jr nz, .step
.vblank
    ldh a, [rLY]
    cp 144
    jr c, .vblank
    xor a
    ldh [rLCDC], a
    ret
hwait_end:
ENDL
    ASSERT hwait_end <= $FFE8, "picture loop must end below the stack"
    ASSERT hram_src + hwait_end - hwait <= $800, "everything must fit in the 2 KB the launcher copies"

; The write routine lives in the unused first 256 bytes of the 2 KB (the GBA copies all of it to $8000;
; $0100-$014F is only the cartridge header the emulator test needs).
SECTION "wmode", ROM0[$8]
LOAD "wmode_code", VRAM[$8008]
; One block of the save RAM from the GameCube, 4 bits per step on the buttons, the clock on Right (it
; changes with every step). After the "ready" picture (state 7):
;   $F $F ...  $5 $A $3 $C  (sync)  block, ~block, n, ~n (bytes: n * 16 bytes follow)  the bytes
; Every byte goes into the cartridge at once. Then state 8 (written, v_wblk = the block) or 9 (it did
; not work), and the pictures start again with the save. Nothing here is trusted: the GameCube reads
; the whole save back and compares.
write_mode:
    ld a, 7
    ld [v_state], a
    ld a, 2
    ld [v_kind], a
    ld a, $FF
    ld [v_seq], a
    ld [v_seq+1], a
    call show
    ld bc, 20 << 8              ; ~330 ms: long enough for the GameCube to catch it; no button ends it early
    call hshow
wsync:
    call read_keys              ; the clock as it is now
    and 1
    ld e, a
    ld b, 3                     ; three time-outs of waiting for the sync word
.sync
    call nib
    jr nc, .s1
    dec b
    jr nz, .sync
    jp wfail
.s1
    cp $5
    jr nz, .sync
    call nib
    jp c, wfail
    cp $A
    jr nz, .sync
    call nib
    jp c, wfail
    cp $3
    jr nz, .sync
    call nib
    jp c, wfail
    cp $C
    jr nz, .sync
    call get_byte               ; block, then its complement
    jp c, wfail
    ld [v_wblk], a
    call get_byte
    jp c, wfail
    cpl
    ld c, a
    ld a, [v_wblk]
    cp c
    jp nz, wsync
    call get_byte               ; n, then its complement
    jp c, wfail
    ld [v_wlen], a
    call get_byte
    jp c, wfail
    cpl
    ld c, a
    ld a, [v_wlen]
    cp c
    jp nz, wsync
    or a
    jp z, seek                  ; no bytes: the GameCube asks for a block
    cp 129                      ; at most 2 KB
    jp nc, wsync
    call ram_total
    ld c, a
    ld a, [v_wblk]
    cp c
    jp nc, wsync                ; not a block of this cartridge
    ld a, 1
    ld [v_kind], a
    ld a, [v_wblk]
    ld [v_seq], a
    ld a, $80
    ld [v_seq+1], a
    push de                     ; e is the clock; src_begin uses de
    call src_begin              ; hl = the block in the cartridge, RAM on
    pop de
    ld a, [v_wlen]
    swap a
    ld c, a
    and $0F
    ld b, a
    ld a, c
    and $F0
    ld c, a                     ; bc = n * 16
.byte
    call get_byte
    jr c, .cut
    ld [hl+], a
    dec bc
    ld a, b
    or c
    jr nz, .byte
    call src_end
    ld a, 8
    jr wdone
.cut
    call src_end
wfail:
    ld a, 9
wdone:
    ld [v_state], a
    ld a, 2
    ld [v_kind], a
    ld a, $FF
    ld [v_seq], a
    ld [v_seq+1], a
    call show
    ld bc, 20 << 8              ; ~330 ms: long enough for the GameCube to catch it; no button ends it early
    call hshow
    ld sp, $FFFE
    jp pass
wmode_end:
ENDL
    ASSERT wmode_end <= $8100, "write mode must end before the cartridge header area"
