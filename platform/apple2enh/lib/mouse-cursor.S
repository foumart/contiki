;
; Text mouse cursor for a wide mouse range.
;
; Based on the cc65 default callbacks (libsrc/apple2/mcbdefault.s) by
; Oliver Schmidt, which only work for positions 0..279 / 0..191. Here a
; 40-column cell is 28 x 40 mouse counts, giving 0..1119 / 0..959. Keep in
; step with the MOUSE_CONF_ values in contiki-conf.h.
;
; Everything here must be interrupt safe as it is called from the mouse IRQ.
;
;---------------------------------------------------------------------
	.include     "apple2.inc"
	.export      _mouse_wide_callbacks

CURSOR	= $42			; Pointer MouseText character
XCELL	= 28			; Mouse counts per 40-column cell
YCELL	= 40			; Mouse counts per row
;---------------------------------------------------------------------
	.bss

backup:	.res	1
visible:.res	1
;---------------------------------------------------------------------
	.rodata

_mouse_wide_callbacks:
	.addr	hide
	.addr	show
	.addr	prep
	.addr	draw
	.addr	movex
	.addr	movey
;---------------------------------------------------------------------
	.data

getcursor:
	bit	RD80VID		; In 80 column mode?
	bpl	column		; No, skip bank switching
switch:	bit	LOWSCR		; Patched at runtime
column:	ldx	#$00		; Patched at runtime
getscr:	lda	$0400,x		; Patched at runtime
	cmp	#CURSOR
	rts

setcursor:
	lda	#CURSOR
setscr:	sta	$0400,x		; Patched at runtime
	bit	LOWSCR		; Doesn't hurt in 40 column mode
	rts
;---------------------------------------------------------------------
	.code

done:
	bit	LOWSCR		; Doesn't hurt in 40 column mode
return:	rts

; Hide the mouse cursor.
hide:
	dec	visible
	; Fall through

; Prepare to move the mouse cursor.
prep:
	jsr	getcursor	; Cursor visible at current position?
	bne	done		; No, we're done
	lda	backup		; Get character at cursor position
	jmp	setscr		; Draw character

; Show the mouse cursor.
show:
	inc	visible
	; Fall through

; Draw the mouse cursor.
draw:
	lda	visible
	beq	return
	jsr	getcursor	; Cursor visible at current position?
	beq	done		; Yes, we're done
	sta	backup		; Save character at cursor position
	jmp	setcursor	; Draw cursor

; Move the mouse cursor x position to the value in A/X.
movex:
	ldy	#$FF
@high:	sec
@low:	iny
	sbc	#XCELL
	bcs	@low
	dex
	bpl	@high
	sty	column+1

	; A = remainder - XCELL, carry clear
	adc	#XCELL / 2	; Left or right half of 40-column cell?
	ldx	#<LOWSCR	; Columns 1,3,5..79
	bcs	:+
	inx			; Columns 0,2,4..78
:	stx	switch+1
	rts

; Move the mouse cursor y position to the value in A/X.
movey:
	ldy	#$FF
@high:	sec
@low:	iny
	sbc	#YCELL
	bcs	@low
	dex
	bpl	@high

	tya			; 000ABCDE
	sta	getscr+1
	asl
	asl
	asl
	tax			; ABCDE000
	tya
	lsr			; 0000ABCD, carry = E
	and	#%00000011	; 000000CD
	ora	#>$0400		; 000001CD
	sta	getscr+2
	sta	setscr+2
	txa			; ABCDE000
	ror			; EABCDE00
	and	#%11100000	; EAB00000
	ora	getscr+1	; EABABCDE
	and	#%11111000	; EABAB000
	sta	getscr+1
	sta	setscr+1
	rts
