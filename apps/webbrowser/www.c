/*
 * Copyright (c) 2002, Adam Dunkels.
 * All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above
 *    copyright notice, this list of conditions and the following
 *    disclaimer in the documentation and/or other materials provided
 *    with the distribution.
 * 3. The name of the author may not be used to endorse or promote
 *    products derived from this software without specific prior
 *    written permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS
 * OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
 * WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY
 * DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE
 * GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 * INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY,
 * WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING
 * NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS
 * SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 *
 * This file is part of the Contiki desktop environment
 *
 *
 */

#include <string.h>
#include <stddef.h>
#include <stdlib.h>

#include "ctk/ctk.h"
#include "ctk/ctk-textentry-cmdline.h"
#include "contiki-net.h"
#include "lib/petsciiconv.h"
#include "sys/arg.h"
#include "sys/log.h"
#ifdef WWW_CONF_HOMEPAGE_FILE
#include "cfs/cfs.h"
#endif /* WWW_CONF_HOMEPAGE_FILE */
#ifdef __APPLE2__
#include <apple2.h>
#include <conio.h>
#if CTK_CONF_MOUSE_SUPPORT
#include "ctk/ctk-mouse.h"
#endif /* CTK_CONF_MOUSE_SUPPORT */
#endif /* __APPLE2__ */
#if WWW_CONF_WITH_WGET
#include "program-handler.h"
#endif /* WWW_CONF_WITH_WGET */

#include "ctk/ctk-draw.h"
#include "webclient.h"
#include "htmlparser.h"
#include "http-strings.h"

#include "www.h"

#include "sys/etimer.h"
#ifdef __APPLE2__
#ifdef WITH_MOUSE
#include <mouse.h>
#endif /* WITH_MOUSE */
#endif /* __APPLE2__ */

/* Explicitly declare itoa as it is non-standard and not necessarily in stdlib.h */
char *itoa(int value, char *str, int base);

#ifdef __APPLE2__
/* <gr> is 1 (full lo-res), <gr2> is 2 (mixed), <dgr> is 3 (double lo-res),
   <gr16> is 4 (full lo-res, rows of 40 raw bytes).
   0 means the page stays text. gr_showing holds the mode on screen. */
static unsigned char gr_pending;
static unsigned char gr_showing;
static unsigned char gr_armed;
static unsigned char gr_pressed;
static unsigned char home_page;
/* <gr2> right before <dgr> or <gr16>: the picture has MIX_ROWS text rows, and
   the rest of the page is normal text, with links and forms, in the last four
   lines of the screen. */
static unsigned char mixed;
#define MIX_ROWS 20
/* A link on a mixed page was followed: its picture and text stay on the screen
   until the next page arrives. gr_held is 1 then, and gr_showing has the mode
   of the picture again, which gr_kept remembers. */
static unsigned char gr_held;
static unsigned char gr_kept;
/* A y position below the screen: the widget is not drawn. */
#define OFFSCREEN 64
#ifdef WITH_80COL
#define PAGE_X 0
#else /* WITH_80COL */
/* The four lines below a double lo-res picture are in the middle of 80. */
#define PAGE_X webpagelabel.x
#endif /* WITH_80COL */
static struct etimer gr_timer;

#define GR_SOFT(addr) ((*(volatile uint8_t *)(addr)) = 0)

static void gr_leave(void);
static void gr_enter(void);
static unsigned char gr_poll(void);
static void redraw_window(void);
static void gr_release(void);
static void dgr_draw(void);
#ifndef WITH_80COL
static unsigned char dgr_color;
static unsigned char dgr_first;
#endif /* WITH_80COL */

/* The pointer saves the screen byte under it and puts it back when it
   moves, so it is hidden while anything is written to the screen. */
#if CTK_CONF_MOUSE_SUPPORT
#define GR_MOUSE_HIDE() ctk_mouse_hide()
#define GR_MOUSE_SHOW() ctk_mouse_show()
#else /* CTK_CONF_MOUSE_SUPPORT */
#define GR_MOUSE_HIDE()
#define GR_MOUSE_SHOW()
#endif /* CTK_CONF_MOUSE_SUPPORT */

/* Stop CTK from drawing into the picture: no rollover highlights, no
   status updates, no clicks or keys taken. The pointer still moves. */
static void
gr_silence(void)
{
  ctk_mode_set(CTK_MODE_EXTERNAL);
}

static void
gr_leave(void)
{
  if(gr_showing || mixed) {
    GR_SOFT(0xC05F); /* AN3 on: double resolution off */
    GR_SOFT(0xC051); /* TXTSET */
#ifdef WITH_80COL
    videomode(VIDEOMODE_80COL);
#else /* WITH_80COL */
    GR_SOFT(0xC000); /* 80STORE off */
    GR_SOFT(0xC00C); /* 80COL off */
    *(unsigned char *)0x21 = 40; /* WNDWDTH */
#endif /* WITH_80COL */
    /* The picture is still in screen memory; the window redraw does not
       cover every cell. */
    GR_MOUSE_HIDE();
    clrscr();
    GR_MOUSE_SHOW();
    gr_showing = 0;
    mixed = 0;
  }
  ctk_mode_set(CTK_MODE_NORMAL);
}

/* Look for a key or the button from now on: gr_poll(). */
static void
gr_watch(void)
{
  gr_silence();
  gr_armed = 0;
  gr_pressed = 0;
  etimer_set(&gr_timer, CLOCK_SECOND / 8);
}

/* Show the picture that gr_pending, which is not 0, announced. */
static void
gr_enter(void)
{
  gr_kept = gr_pending;
  gr_pending = 0;
  GR_SOFT(0xC010); /* clear the keyboard strobe */
  GR_SOFT(0xC054); /* page 1 */
  GR_SOFT(0xC056); /* lo-res, not hi-res */
  if(gr_kept == 3) {
    /* Double lo-res: 80-column video with AN3 off. On a IIc, $C05E only
       reaches AN3 while IOUDIS is on; the IIe ignores $C07E. */
    GR_SOFT(0xC07E);
    GR_SOFT(0xC00D); /* 80COL on */
    GR_SOFT(0xC05E); /* AN3 off: double resolution on */
  } else {
#ifdef WITH_80COL
    /* Lo-res is the 40-column page in main memory. Drop 80-column video
       or the picture is read from the wrong half of the screen. <gr16>
       fills main memory, and its four text lines need 80 columns. */
    if(!mixed) {
      GR_SOFT(0xC00C);
    }
#endif /* WITH_80COL */
  }
  if(gr_kept == 2 || mixed) {
    GR_SOFT(0xC053); /* mixed: bottom four rows stay text */
  } else {
    GR_SOFT(0xC052); /* full graphics */
  }
  GR_SOFT(0xC050); /* TXTCLR */
  gr_showing = gr_kept;
  gr_watch();
}

/* 1 when a key is pressed or the mouse button is released. Acting on the
   release keeps CTK from seeing it as a click on the restored window. */
static unsigned char
gr_poll(void)
{
  static unsigned char key;
  static unsigned char down;

  if(!gr_showing) {
    return 0;
  }
  key = *(volatile uint8_t *)0xC000;
#ifdef WITH_MOUSE
  /* Esc is enough to leave a mixed page while it loads. */
  down = !mixed && mouse_buttons() != 0;
#else /* WITH_MOUSE */
  down = 0;
#endif /* WITH_MOUSE */
  /* Ignore a button or key that was already down when the page flipped.
     $C010 forgets the key and tells if one is still down. */
  if(!gr_armed) {
    if(!down && (*(volatile uint8_t *)0xC010 & 0x80) == 0) {
      gr_armed = 1;
    }
    return 0;
  }
  if(key & 0x80) {
    GR_SOFT(0xC010);
    /* The keys of a mixed page may be pressed again while it loads. */
    return !mixed || key == (CH_ESC | 0x80);
  }
  if(down) {
    gr_pressed = 1;
  } else if(gr_pressed) {
    return 1;
  }
  return 0;
}
#endif /* __APPLE2__ */

void
htmlparser_graphics(unsigned char mode)
{
#ifdef __APPLE2__
#ifndef WITH_80COL
  unsigned char color;

  /* <gr> or <gr2> right before <dgr> announces 16 colors. */
  color = mode == 3 && (gr_pending == 1 || gr_pending == 2);
#endif /* WITH_80COL */
  if(mode != 2 && (gr_pending != 2 || mode != gr_showing)) {
    gr_release();
  }
  if(mode >= 3 && gr_pending == 2) {
    mixed = 1;
  }
  gr_pending = mode;
  if(mode >= 3 && (gr_held || !gr_showing)) {
    /* The picture is drawn from the page buffer without a window, and
       its digits must not get word gaps. Show it now and fill in rows
       as they arrive. */
    home_page = 1;
    gr_silence();
#ifndef WITH_80COL
    dgr_color = 0;
    dgr_first = 0;
#endif /* WITH_80COL */
    if(!gr_held) {
      dgr_draw();
    }
    gr_held = 0; /* the new rows replace the old ones */
#ifndef WITH_80COL
    dgr_color = color;
#endif /* WITH_80COL */
    gr_enter();
  }
#else /* __APPLE2__ */
  (void)mode;
#endif /* __APPLE2__ */
}
/*-----------------------------------------------------------------------------------*/
void
htmlparser_home(void)
{
#ifdef __APPLE2__
  home_page = 1;
#endif /* __APPLE2__ */
}
/*-----------------------------------------------------------------------------------*/
#ifdef __APPLE2__
static void home_draw(void);
#endif /* __APPLE2__ */

/* The array that holds the current URL. */
static char url[WWW_CONF_MAX_URLLEN + 1];

/* The array that holds the web page text. */
static char webpage[WWW_CONF_WEBPAGE_WIDTH *
		    WWW_CONF_WEBPAGE_HEIGHT + 1];

/* The keys of the top line buttons, when no text is being edited. */
#define KEY_BACK    0x02 /* Ctrl-B, or Esc */
#define KEY_FORWARD 0x17 /* Ctrl-W */
#define KEY_RELOAD  0x12 /* Ctrl-R: Go */

/* The CTK widgets for the main window. */
static struct ctk_window mainwindow;

/* A button of the top line: show_buttons() puts it in the window. */
#define TOP_BUTTON(x, w, text) \
  NULL, &mainwindow, x, 0, CTK_WIDGET_BUTTON, w, 1, \
  CTK_WIDGET_FLAG_INITIALIZER(0) text

#if WWW_CONF_HISTORY_SIZE > 0
static struct ctk_button backbutton =
  {TOP_BUTTON(0, 4, "Back")};
static struct ctk_button forwardbutton =
  {TOP_BUTTON(7, 7, "Forward")};
static struct ctk_button downbutton =
  {TOP_BUTTON(17, 4, "Down")};
#else /* WWW_CONF_HISTORY_SIZE > 0 */
static struct ctk_button downbutton =
  {TOP_BUTTON(0, 4, "Down")};
#endif /* WWW_CONF_HISTORY_SIZE > 0 */
static struct ctk_button gobutton =
  {TOP_BUTTON(WWW_CONF_WEBPAGE_WIDTH - 4, 2, "Go")};

#ifdef __APPLE2__
/* The buttons below the picture of a mixed page after an error. Return is the first
   and Esc the second, see ERROR_VIEW. */
static struct ctk_button refreshbutton =
  {CTK_BUTTON(0, MIX_ROWS + 2, 9, "Try Again")};
static struct ctk_button exitbutton =
  {CTK_BUTTON(13, MIX_ROWS + 2, 15, "Exit to browser")};
#endif /* __APPLE2__ */

/* Only end_error() puts the status line there. */
#define ERROR_VIEW (statustext.y == MIX_ROWS)

static struct ctk_separator sep1 =
  {CTK_SEPARATOR(0, 2, WWW_CONF_WEBPAGE_WIDTH)};

static char editurl[WWW_CONF_MAX_URLLEN + 1];
static struct ctk_textentry urlentry =
  {CTK_TEXTENTRY(0, 1, WWW_CONF_WEBPAGE_WIDTH - 2,
		 1, editurl, WWW_CONF_MAX_URLLEN)};
static struct ctk_label webpagelabel =
  {CTK_LABEL(0, 3, WWW_CONF_WEBPAGE_WIDTH,
	     WWW_CONF_WEBPAGE_HEIGHT, webpage)};

/* The flashing text of the page, if w is not 0. It is a part of webpage and is
   only drawn by itself to flash. */
static struct ctk_label blinklabel =
  {CTK_LABEL(0, 0, 0, 1, NULL)};
static struct etimer blink_timer;

#ifdef WITH_PETSCII
static char statustexturl[WWW_CONF_WEBPAGE_WIDTH];
#endif /* WITH_PETSCII */
static struct ctk_label statustext =
  {CTK_LABEL(0, WWW_CONF_WEBPAGE_HEIGHT + 4,
	     WWW_CONF_WEBPAGE_WIDTH, 1, "")};
static struct ctk_separator sep2 =
  {CTK_SEPARATOR(0, WWW_CONF_WEBPAGE_HEIGHT + 3,
		 WWW_CONF_WEBPAGE_WIDTH)};

#if WWW_CONF_WITH_WGET || defined(WWW_CONF_WGET_EXEC)
#if CTK_CONF_WINDOWS
static struct ctk_window wgetdialog;
static struct ctk_label wgetlabel1 =
  {CTK_LABEL(1, 1, 34, 1, "This web page cannot be displayed.")};
static struct ctk_label wgetlabel2 =
  {CTK_LABEL(1, 3, 35, 1, "Would you like to download instead?")};
static struct ctk_button wgetnobutton =
  {CTK_BUTTON(1, 5, 6, "Cancel")};
static struct ctk_button wgetyesbutton =
  {CTK_BUTTON(11, 5, 24, "Close browser & download")};
#else /* CTK_CONF_WINDOWS */
static struct ctk_button wgetnobutton =
  {CTK_BUTTON((WWW_CONF_WEBPAGE_WIDTH - 38) / 2 + 1,
	      11, 6, "Cancel")};
static struct ctk_button wgetyesbutton =
  {CTK_BUTTON((WWW_CONF_WEBPAGE_WIDTH - 38) / 2 + 11,
	      11, 24, "Close browser & download")};
#endif /* CTK_CONF_WINDOWS */
#endif /* WWW_CONF_WITH_WGET || WWW_CONF_WGET_EXEC */

#if WWW_CONF_HISTORY_SIZE > 0
/* The visited URLs, in a ring: history_back entries for the Back button end before
   history_next, and history_forward entries for the Forward button start there.
   The current URL is not among them. */
static char history[WWW_CONF_HISTORY_SIZE][WWW_CONF_MAX_URLLEN];
static char *history_next = history[0];
static unsigned char history_back;
static unsigned char history_forward;
#endif /* WWW_CONF_HISTORY_SIZE > 0 */

struct linkattrib {
  struct ctk_hyperlink hyperlink;
  unsigned char key; /* follows the link, see htmlparser.h */
  char url[1];
};

struct inputattrib;

struct formattrib {
  struct inputattrib *nextptr;
  char action[1];
};

struct inputattrib {
  struct inputattrib *nextptr;
  struct formattrib *formptr;
  struct ctk_widget widget;
};

struct textattrib {
  struct inputattrib *nextptr;
  struct formattrib *formptr;
  struct ctk_textentry textentry;
  char name[1];
};

struct submitattrib {
  struct inputattrib *nextptr;
  struct formattrib *formptr;
  struct ctk_button button;
  char name[1];
};

static char pageattribs[WWW_CONF_PAGEATTRIB_SIZE];
static char *pageattribptr;

#if WWW_CONF_FORMS
static struct formattrib *formptr;
static struct inputattrib *currptr;
#endif /* WWW_CONF_FORMS */

#define ISO_nl    0x0a
#define ISO_space 0x20
#define ISO_hash  0x23
#define ISO_ampersand 0x26
#define ISO_plus  0x2b
#define ISO_slash 0x2f
#define ISO_eq    0x3d
#define ISO_questionmark 0x3f

/* The state of the rendering code. */
static char *webpageptr;
static unsigned char x, y;
static unsigned char loading;
static unsigned char more; /* 1: the page did not fit, Down shows the rest */
static unsigned char linkkey;
static unsigned short firsty, pagey;
static unsigned char newlines;

/* 1: a flushed word is followed by one space. <a> turns this off so the
   tag does not invent a gap of its own. */
static unsigned char wordgap = 1;

static unsigned char count;
/* A gap moves through the dots while data arrives. */
#define RECEIVING_DOTS 18
static char receivingmsg[] = "Receiving web page....";

PROCESS(www_process, "Web browser");

AUTOSTART_PROCESSES(&www_process);

static void formsubmit(struct inputattrib *trigger);

/*-----------------------------------------------------------------------------------*/
/* Saves the code of passing the window each time. */
static void
add_widget(void *widget)
{
  CTK_WIDGET_ADD(&mainwindow, widget);
}
/*-----------------------------------------------------------------------------------*/
/* make_window()
 *
 * Creates the web browser's window.
 */
static void
make_window(void)
{
  add_widget(&urlentry);
  add_widget(&sep1);
  add_widget(&webpagelabel);
  CTK_WIDGET_SET_FLAG(&webpagelabel, CTK_WIDGET_FLAG_MONOSPACE);
  add_widget(&sep2);
  add_widget(&statustext);

  pageattribptr = pageattribs;
}
/*-----------------------------------------------------------------------------------*/
/* redraw_window():
 *
 * Convenience function that calls upon CTK to redraw the browser
 * window. */
static void
redraw_window(void)
{
  ctk_window_redraw(&mainwindow);
}
/*-----------------------------------------------------------------------------------*/
#if WWW_CONF_HISTORY_SIZE > 0
/* Exchanges the current URL and the entry at history_next. */
static void
history_swap(void)
{
#if defined(__APPLE2__) && WWW_CONF_MAX_URLLEN < 256
  /* A quarter of the size of the C code. */
  __asm__("lda %v", history_next);
  __asm__("sta ptr1");
  __asm__("lda %v+1", history_next);
  __asm__("sta ptr1+1");
  __asm__("ldy #%b", (unsigned char)WWW_CONF_MAX_URLLEN);
 next:
  __asm__("dey");
  __asm__("ldx %v,y", url);
  __asm__("lda (ptr1),y");
  __asm__("sta %v,y", url);
  __asm__("txa");
  __asm__("sta (ptr1),y");
  __asm__("tya");
  __asm__("bne %g", next);
#else /* __APPLE2__ */
  unsigned short i;
  char c;
  register char *entry;

  entry = history_next;
  i = WWW_CONF_MAX_URLLEN;
  do {
    --i;
    c = url[i];
    url[i] = entry[i];
    entry[i] = c;
  } while(i != 0);
#endif /* __APPLE2__ */
}
/*-----------------------------------------------------------------------------------*/
static void
history_advance(void)
{
  history_next += WWW_CONF_MAX_URLLEN;
  if(history_next == history[0] + sizeof(history)) {
    history_next = history[0];
  }
  if(history_back != WWW_CONF_HISTORY_SIZE) {
    ++history_back;
  }
}
#endif /* WWW_CONF_HISTORY_SIZE > 0 */
/*-----------------------------------------------------------------------------------*/
static struct ctk_widget *buttons;

static void
add_button(struct ctk_button *button)
{
  button->next = buttons;
  buttons = (struct ctk_widget *)button;
}
/*-----------------------------------------------------------------------------------*/
/* show_buttons():
 *
 * Redraws the window with only those buttons in the top line that do something
 * now: Back and Forward if the history has such a page, and when no page loads Go,
 * and Down if the page goes on. They
 * follow the URL in the list of widgets, after everything that belongs to the
 * page. */
static void
show_buttons(void)
{
  buttons = NULL;
#if WWW_CONF_HISTORY_SIZE > 0
  if(history_back != 0) {
    add_button(&backbutton);
  }
  if(history_forward != 0) {
    add_button(&forwardbutton);
  }
#endif /* WWW_CONF_HISTORY_SIZE > 0 */
  if(!loading) {
    if(more) {
      add_button(&downbutton);
      CTK_WIDGET_FOCUS(&mainwindow, &downbutton);
    }
    add_button(&gobutton);
  }
  urlentry.next = buttons;

#if CTK_CONF_WINDOWS
  ctk_desktop_redraw(NULL);
#else /* CTK_CONF_WINDOWS */
  ctk_mouse_hide();
#ifdef __APPLE2__
  if(!mixed) /* else this line is in the picture */
#endif /* __APPLE2__ */
  {
    /* The buttons come back at once, not after the page. */
    ctk_draw_clear(0, 1);
    ctk_draw_window(&mainwindow, CTK_FOCUS_WINDOW, 0, 1, 0);
  }
  redraw_window();
  ctk_mouse_show();
#endif /* CTK_CONF_WINDOWS */
}
/*-----------------------------------------------------------------------------------*/
static char *
add_pageattrib(unsigned size)
{
  char *ptr;

  if(pageattribptr + size > pageattribs + sizeof(pageattribs)) {
    /* Let everything after this fail too: the inputs of a form that did
       not fit have nothing to belong to. */
    pageattribptr = pageattribs + sizeof(pageattribs);
    return NULL;
  }
  ptr = pageattribptr;
  pageattribptr += size;
  return ptr;
}
/*-----------------------------------------------------------------------------------*/
#if WWW_CONF_FORMS
static void
add_forminput(struct inputattrib *inputptr)
{
  inputptr->nextptr = NULL;
  currptr->nextptr = inputptr;
  currptr = inputptr;
}
#endif /* WWW_CONF_FORMS */
/*-----------------------------------------------------------------------------------*/
static void
clear_page(void)
{
  blinklabel.w = 0;
  ctk_window_clear(&mainwindow);
  make_window();
  memset(webpage, 0, WWW_CONF_WEBPAGE_WIDTH * WWW_CONF_WEBPAGE_HEIGHT);
  show_buttons();
}
/*-----------------------------------------------------------------------------------*/
static void
show_url(void)
{
  memcpy(editurl, url, WWW_CONF_MAX_URLLEN);
#ifdef WITH_PETSCII
  strncpy(editurl, "http://", 7);
#endif /* WITH_PETSCII */
  petsciiconv_topetscii(editurl + 7, WWW_CONF_MAX_URLLEN - 7);
  CTK_WIDGET_REDRAW(&urlentry);
}
/*-----------------------------------------------------------------------------------*/
#ifdef __APPLE2__
/* What arrives is not a picture like the one still on the screen. */
static void
gr_release(void)
{
  if(gr_held) {
    gr_held = 0;
    gr_leave();
    redraw_window();
  }
}
#endif /* __APPLE2__ */
/*-----------------------------------------------------------------------------------*/
static void
start_loading(void)
{
#ifdef __APPLE2__
  gr_pending = 0;
  if(mixed) {
    gr_showing = gr_kept;
    gr_held = 1;
    gr_watch();
  } else {
    gr_leave();
  }
#endif /* __APPLE2__ */
  loading = 1;
  more = 0;
#ifdef __APPLE2__
  home_page = 0;
#endif /* __APPLE2__ */
  x = y = 0;
  pagey = 0;
  newlines = 0;
  webpageptr = webpage;
#ifdef __APPLE2__
  /* mix_text() moves these. */
#ifndef WITH_80COL
  webpagelabel.x = 0;
#endif /* WITH_80COL */
  webpagelabel.y = 3;
  webpagelabel.h = WWW_CONF_WEBPAGE_HEIGHT;
  statustext.y = WWW_CONF_WEBPAGE_HEIGHT + 4;
#endif /* __APPLE2__ */

  clear_page();
}
/*-----------------------------------------------------------------------------------*/
static void
show_statustext(char *text)
{
  ctk_label_set_text(&statustext, text);
  CTK_WIDGET_REDRAW(&statustext);
}
/*-----------------------------------------------------------------------------------*/
#ifdef __APPLE2__
/* Draw the loaded page at the top-left of a cleared 40-column screen.
   '#' is both blocks black. 'w' is both blocks white. 'q' is top white,
   bottom black, which no normal character stores. 'p' is left to cputc:
   top black, bottom white. */
static void
home_draw(void)
{
  static unsigned char y;
  static unsigned char i;
  static unsigned char c;
  register char *line;

#ifdef WITH_80COL
  videomode(VIDEOMODE_40COL);
#endif /* WITH_80COL */
  clrscr();
  for(y = 0; y < WWW_CONF_WEBPAGE_HEIGHT && y < 24; ++y) {
    line = webpage + (unsigned short)y * WWW_CONF_WEBPAGE_WIDTH;
    gotoxy(0, y);
    for(i = 0; i < 40 && line[i] != 0; ++i) {
      c = (unsigned char)line[i];
      if(c == '#') {
	*(unsigned char *)0x32 = 0x00;
	cputc(' ');
	*(unsigned char *)0x32 = 0xff;
      } else if(c == 'w') {
	cputc(0x7f);
      } else if(c == 'q') {
	*(unsigned char *)0x32 = 0x0f;
	cputc('/');
	*(unsigned char *)0x32 = 0xff;
      } else {
	cputc((char)c);
      }
    }
  }
}
/* Write the page buffer to text page 1 as double lo-res. Even screen
   columns live in aux memory and odd ones in main, both at the same
   address. Aux colors are main colors rotated one bit, which leaves
   black ($0) and white ($F) unchanged. Only the 40 visible bytes of each
   row are written so the screen holes stay intact. */
/* The picture is not kept: the first page line holds only the row being
   received, so all 24 text rows can be used. */
/* Two bits per cell, bit 1 top and bit 0 bottom, to a lo-res byte. */
static const unsigned char dgr_cell[4] = {0x00, 0xf0, 0x0f, 0xff};
static unsigned char dgr_y;
static unsigned char dgr_last;
static unsigned char dgr_pass;

/* Draw the first page line to text rows y..last-1. The caller hides the
   pointer. This is assembly as it has to fit below the heap the network
   driver needs.
   Black and white, up to 40 hex digits: pass 0 writes the right cell of
   each digit (bits 1-0) to main memory, pass 1 the left cell (bits 3-2)
   to aux. A 0 byte or a non-hex character is white.
   16 colors, a full line of 80 bytes: each is the screen byte of one
   column (low nibble top block, high nibble bottom) xor $55. The page
   has the even columns in aux color order already. The 40-column browser
   gets the same bytes as two lines of 40: dgr_color is set, and dgr_first
   is 0 for the left half of the row and 20 for the right half.
   <gr16>, 40 bytes: each is the screen byte of one lo-res column, xor $55.
   Only main memory is shown then; what pass 1 leaves in aux is not seen. */
static void
dgr_rows(unsigned char y, unsigned char last)
{
  static unsigned char store;

  dgr_y = y;
  dgr_last = last;
  /* With 80STORE on, PAGE2 picks aux memory for $400-$7FF. */
  store = *(volatile uint8_t *)0xC018 & 0x80;
  GR_SOFT(0xC001); /* 80STORE on */
  row:
    __asm__("lda %v", dgr_y);
    __asm__("cmp %v", dgr_last);
    __asm__("bcs %g", end);
    /* Text row base address to ptr1, as the Monitor's BASCALC. */
    __asm__("lsr a");
    __asm__("and #3");
    __asm__("ora #4");
    __asm__("sta ptr1+1");
    __asm__("lda %v", dgr_y);
    __asm__("and #$18");
    __asm__("bcc %g", bas);
    __asm__("adc #$7F");
  bas:
    __asm__("sta ptr1");
    __asm__("asl a");
    __asm__("asl a");
    __asm__("ora ptr1");
    __asm__("sta ptr1");
    /* A mouse interrupt must not draw into aux while PAGE2 is on. */
    __asm__("php");
    __asm__("sei");
    __asm__("stz %v", dgr_pass);
  pass:
#ifdef WITH_80COL
    __asm__("ldy #0");
#else /* WITH_80COL */
    __asm__("ldy %v", dgr_first);
#endif /* WITH_80COL */
  next:
#ifdef WITH_80COL
    __asm__("lda %v+79", webpage);
    __asm__("beq %g", digit);
    __asm__("tya");
    __asm__("asl a");
    __asm__("ldx %v", dgr_pass);
    __asm__("bne %g", even);
    __asm__("inc a");
  even:
    __asm__("tax");
    __asm__("lda %v,x", webpage);
  raw:
    __asm__("eor #$55");
    __asm__("bra %g", store_cell);
#else /* WITH_80COL */
    __asm__("lda %v", dgr_color);
    __asm__("beq %g", digit);
    __asm__("tya");
    __asm__("asl a");
    __asm__("cpy #20");
    __asm__("bcc %g", left);
    __asm__("sbc #40");
  left:
    __asm__("ldx %v", dgr_pass);
    __asm__("bne %g", even);
    __asm__("inc a");
  even:
    __asm__("tax");
    __asm__("lda %v,x", webpage);
  raw:
    __asm__("eor #$55");
    __asm__("bra %g", store_cell);
#endif /* WITH_80COL */
  digit:
    __asm__("lda %v,y", webpage);
    __asm__("beq %g", white);
    __asm__("ldx %v", gr_showing);
    __asm__("cpx #4");       /* <gr16>: the screen byte itself */
    __asm__("beq %g", raw);
    __asm__("ora #$20");     /* A-F to a-f; digits stay */
    __asm__("sec");
    __asm__("sbc #$30");     /* '0'..'9' to 0..9 */
    __asm__("cmp #10");
    __asm__("bcc %g", put);
    __asm__("sbc #$27");     /* 'a'..'f' to 10..15, carry set by cmp */
    __asm__("cmp #10");
    __asm__("bcc %g", white);
    __asm__("cmp #16");
    __asm__("bcc %g", put);
  white:
    __asm__("lda #$0F");
  put:
    __asm__("ldx %v", dgr_pass);
    __asm__("beq %g", low);
    __asm__("lsr a");
    __asm__("lsr a");
  low:
    __asm__("and #3");
    __asm__("tax");
    __asm__("lda %v,x", dgr_cell);
  store_cell:
    __asm__("sta (ptr1),y");
    __asm__("iny");
#ifndef WITH_80COL
    __asm__("lda %v", dgr_color);
    __asm__("beq %g", full);
    __asm__("cpy #20");      /* the left half ends here */
    __asm__("beq %g", half);
  full:
#endif /* WITH_80COL */
    __asm__("cpy #40");
    __asm__("bne %g", next);
#ifndef WITH_80COL
  half:
#endif /* WITH_80COL */
    __asm__("lda %v", dgr_pass);
    __asm__("bne %g", done);
    __asm__("inc %v", dgr_pass);
    __asm__("sta $C055");    /* PAGE2: aux */
    __asm__("bra %g", pass);
  done:
    __asm__("sta $C054");    /* PAGE1: main */
    __asm__("plp");
    __asm__("inc %v", dgr_y);
    __asm__("jmp %g", row);
  end:
  if(!store) {
    GR_SOFT(0xC000); /* 80STORE off */
  }
}

static void
dgr_draw(void)
{
  GR_MOUSE_HIDE();
  dgr_rows(0, mixed ? MIX_ROWS : 24);
  GR_MOUSE_SHOW();
}

/* The picture of a mixed page is complete: the rest of the page is text, and
   CTK handles the mouse and the keys again. The bars stay hidden. */
static void
mix_text(void)
{
#ifndef WITH_80COL
  unsigned char *line;

  if(gr_showing == 4) {
    mixed = 2; /* the <br> of the last row is still to come */
  } else if(*(unsigned char *)0x21 != 80) { /* not set by the page before */
    /* Double lo-res makes the text lines 80 columns wide, and cputc follows:
       put the 40 columns of the page in the middle. */
    __asm__("php");
    __asm__("sei");
    GR_SOFT(0xC001); /* 80STORE on, stays on for cputc */
    for(line = (unsigned char *)0x650; line < (unsigned char *)0x800; line += 0x80) {
      GR_SOFT(0xC055); /* aux */
      memset(line, 0xa0, 40);
      GR_SOFT(0xC054);
      memset(line, 0xa0, 40);
    }
    __asm__("plp");
    *(unsigned char *)0x21 = 80; /* WNDWDTH */
  }
  if(gr_showing == 3) {
    webpagelabel.x = 20;
  }
#endif /* WITH_80COL */
  gr_showing = 0;
  home_page = 0;
  y = 0;
  ctk_mode_set(CTK_MODE_NORMAL);
  ctk_window_clear(&mainwindow);
  add_widget(&webpagelabel);
  webpagelabel.y = MIX_ROWS;
  webpagelabel.h = 4;
  statustext.y = OFFSCREEN;
}

/* A picture row is complete: show it and start the next one in its place. */
static void
dgr_row_done(unsigned char y)
{
  if(gr_showing >= 3) {
#ifndef WITH_80COL
    dgr_first = 0;
    if(dgr_color) {
      if(y & 1) {
	dgr_first = 20;
      }
      y >>= 1;
      if(webpage[WWW_CONF_WEBPAGE_WIDTH - 1] == 0) {
	y = 24; /* not a whole line: nothing to draw */
      }
    }
#endif /* WITH_80COL */
    if(y < 24) {
      GR_MOUSE_HIDE();
      dgr_rows(y, y + 1);
      GR_MOUSE_SHOW();
    }
    webpageptr = webpage;
    memset(webpage, 0, WWW_CONF_WEBPAGE_WIDTH);
  }
}
#endif /* __APPLE2__ */
/*-----------------------------------------------------------------------------------*/
void
htmlparser_blink(unsigned char on)
{
  if(on) {
    blinklabel.x = PAGE_X + x;
    blinklabel.y = webpagelabel.y + y;
    blinklabel.text = webpageptr;
  } else if(blinklabel.y == (unsigned char)(webpagelabel.y + y)) {
    blinklabel.w = PAGE_X + x - blinklabel.x;
  }
}
/*-----------------------------------------------------------------------------------*/
/* Turns the flashing text from normal to inverse or back. The codes are those
   of add_char() in htmlparser.c; MouseText stays. */
static void
blink(void)
{
  static unsigned char i;
  static unsigned char c;
  static char *ptr;

  ptr = blinklabel.text;
  for(i = blinklabel.w; i != 0; --i) {
    c = *ptr;
    if(c < 0x20 || (c > 0x60 && c < 0x80)) {
      c ^= 0x60; /* lowercase */
    } else if(c < 0x40 || (c >= 0xa0 && c < 0xc0)) {
      c ^= 0x80; /* digits and punctuation */
    } else if(c < 0xa0) {
      c ^= 0xc0; /* capitals */
    }
    *ptr = c;
    ++ptr;
  }
  blinklabel.window = &mainwindow;
  CTK_WIDGET_REDRAW(&blinklabel);
  etimer_restart(&blink_timer);
}
/*-----------------------------------------------------------------------------------*/
/* Nothing more arrives, whether the page is complete or not. */
static void
end_page(char *status)
{
  loading = 0;
#ifdef __APPLE2__
  gr_release();
  if(gr_showing >= 3) {
    /* Picks up the last row, which may not have ended with a newline. */
    dgr_row_done(y);
    return;
  }
  if(home_page) {
    if(gr_pending) {
      gr_silence();
    }
    GR_MOUSE_HIDE();
    home_draw();
    GR_MOUSE_SHOW();
    if(gr_pending) {
      gr_enter();
    }
    return;
  }
#endif /* __APPLE2__ */
  if(blinklabel.w != 0) {
    etimer_set(&blink_timer, CLOCK_SECOND / 4); /* the shortest */
  }
  show_statustext(status);
  petsciiconv_topetscii(webpageptr - x, x);
  /* No focus: keys must not reach the URL until it is clicked. */
  CTK_WIDGET_FOCUS(&mainwindow, NULL);
  show_buttons();
#ifdef __APPLE2__
  /* The text page is the lo-res page. Flip after the window is drawn. */
  if(gr_pending) {
    gr_enter();
  }
#endif /* __APPLE2__ */
  log_message("Page attribs free: ", itoa(pageattribs + sizeof(pageattribs) - pageattribptr,
                                          pageattribs + sizeof(pageattribs) - 5, 10));
}
/*-----------------------------------------------------------------------------------*/
/* The page does not come. A mixed page keeps its picture, and its four lines show
   the error and two buttons. */
static void
end_error(char *text)
{
#ifdef __APPLE2__
  if(mixed) {
    gr_held = 0;
    gr_showing = gr_kept; /* for mix_text() */
    mix_text();
    memset(webpage, 0, WWW_CONF_WEBPAGE_WIDTH * 4);
    blinklabel.w = 0;
    statustext.y = MIX_ROWS;
    webpagelabel.y = MIX_ROWS + 1;
    webpagelabel.h = 3;
    add_widget(&statustext);
    add_widget(&exitbutton);
    add_widget(&refreshbutton);
  }
#endif /* __APPLE2__ */
  end_page(text);
}
/*-----------------------------------------------------------------------------------*/
/* open_url():
 *
 * Called when the URL present in the global "url" variable should be
 * opened. It will call the hostname resolver as well as the HTTP
 * client requester.
 */
static void
open_url(void)
{
  static unsigned char i;
  static char host[32];
  char *file;
  register char *urlptr;
  static uip_ipaddr_t addr;

  /* Only one page loads at a time. A connection left over from the last
     one can hold its slot for minutes, and there are just two. */
  webclient_drop();

  /* Trim off any spaces in the end of the url. */
  urlptr = url + strlen(url);
  while(urlptr > url) {
    if(*(urlptr - 1) == ' ') {
      *--urlptr = 0;
    } else {
      break;
    }
  }

  /* Don't even try to go further if the URL is empty. */
  if(urlptr == url) {
    end_page("");
    return;
  }

  /* See if the URL starts with http://, otherwise prepend it. */
  if(strncmp(url, http_http, 7) != 0) {
    while(urlptr >= url) {
      *(urlptr + 7) = *urlptr;
      --urlptr;
    }
    strncpy(url, http_http, 7);
  }

  /* What Go opens again, whatever comes now. */
  show_url();

  /* Find host part of the URL. */
  urlptr = &url[7];
  for(i = 0; i < sizeof(host); ++i) {
    if(*urlptr == 0 ||
       *urlptr == '/' ||
       *urlptr == ' ' ||
       *urlptr == ':') {
      host[i] = 0;
      break;
    }
    host[i] = *urlptr;
    ++urlptr;
  }

  /* XXX: Here we should find the port part of the URL, but this isn't
     currently done because of laziness from the programmer's side
     :-) */
  
  /* Find file part of the URL. */
  while(*urlptr != '/' && *urlptr != 0) {
    ++urlptr;
  }
  if(*urlptr == '/') {
    file = urlptr;
  } else {
    file = "/";
  }

#if UIP_UDP
  /* Try to lookup the hostname. If it fails, we initiate a hostname
     lookup and print out an informative message on the statusbar. */
  if(uiplib_ipaddrconv(host, &addr) == 0) {
    uip_ipaddr_t *addrptr;
    if(resolv_lookup(host, &addrptr) != RESOLV_STATUS_CACHED) {
      resolv_query(host);
      show_statustext("Resolving host...");
      return;
    }
    uip_ipaddr_copy(&addr, addrptr);
  }
#else /* UIP_UDP */
  uiplib_ipaddrconv(host, &addr);
#endif /* UIP_UDP */

  /* The hostname we present in the hostname table, so we send out the
     initial GET request. */
  if(webclient_get(host, 80, file) == 0) {
    end_error("Cannot connect");
  } else {
    show_statustext("Connecting...");
  }
}
/*-----------------------------------------------------------------------------------*/
/* Opens the URL in "url" and shows it from the given line on. */
static void
open_page(unsigned short first)
{
  firsty = first;
  start_loading();
  open_url();
}
/*-----------------------------------------------------------------------------------*/
/* set_link(link):
 *
 * Will format a link from the current web pages so that it suits the
 * open_url() function.
 */
static void
set_link(char *link)
{
  register char *urlptr;

  if(strncmp(link, http_http, 7) == 0) {
    /* The link starts with http://. We just copy the contents of the
       link into the url string and jump away. */
    strncpy(url, link, WWW_CONF_MAX_URLLEN);
  } else if(*link == ISO_slash &&
	    *(link + 1) == ISO_slash) {
    /* The link starts with //, so we'll copy it into the url
       variable, starting after the http (which already is present in
       the url variable since we were able to open the web page on
       which this link was found in the first place). */
    strncpy(&url[5], link, WWW_CONF_MAX_URLLEN);
  } else if(*link == ISO_slash) {
    /* The link starts with a slash, so it is a non-relative link
       within the same web site. We find the start of the filename of
       the current URL and paste the contents of this link there, and
       head off to the new URL. */
    for(urlptr = &url[7];
	*urlptr != 0 && *urlptr != ISO_slash;
	++urlptr);
    strncpy(urlptr, link, WWW_CONF_MAX_URLLEN - (urlptr - url));
  } else {
    /* A fully relative link is found. We find the last slash in the
       current URL and paste the link there. */

    /* XXX: we should really parse any ../ in the link as well. */
    for(urlptr = url + strlen(url);
	urlptr != url && *urlptr != ISO_slash;
	--urlptr);
    ++urlptr;
    strncpy(urlptr, link, WWW_CONF_MAX_URLLEN - (urlptr - url));
  }
}
/*-----------------------------------------------------------------------------------*/
#if WWW_CONF_HISTORY_SIZE > 0
/* log_back():
 *
 * Copies the current URL from the url variable and into the log for
 * the back button.
 */
static void
log_back(void)
{
  if(*url != 0) {
    memcpy(history_next, url, WWW_CONF_MAX_URLLEN);
    history_advance();
    history_forward = 0;
  }
}
#endif /* WWW_CONF_HISTORY_SIZE > 0 */
/*-----------------------------------------------------------------------------------*/
static void
quit(void)
{
#ifdef __APPLE2__
  gr_leave();
#endif /* __APPLE2__ */
  ctk_window_close(&mainwindow);
  process_exit(&www_process);
  LOADER_UNLOAD();
}
/*-----------------------------------------------------------------------------------*/
/* www_process():
 *
 * The program's signal dispatcher function. Is called whenever a signal arrives.
 */
PROCESS_THREAD(www_process, ev, data)
{
  static struct ctk_widget *w;
#ifdef WWW_CONF_HOMEPAGE_FILE
  static int file;
#endif /* WWW_CONF_HOMEPAGE_FILE */
#if WWW_CONF_WITH_WGET
  static char *argptr;
#endif /* WWW_CONF_WITH_WGET */

  w = (struct ctk_widget *)data;

  PROCESS_BEGIN();

  /* Create the main window. */
  ctk_window_new(&mainwindow, WWW_CONF_WEBPAGE_WIDTH,
		 WWW_CONF_WEBPAGE_HEIGHT+5, "Web browser");
  clear_page();
#ifdef WWW_CONF_HOMEPAGE
  strncpy(editurl, WWW_CONF_HOMEPAGE, sizeof(editurl));
#endif /* WWW_CONF_HOMEPAGE */
#ifdef WWW_CONF_HOMEPAGE_FILE
  file = cfs_open(WWW_CONF_HOMEPAGE_FILE, CFS_READ);
  if(file >= 0) {
    cfs_read(file, editurl, WWW_CONF_MAX_URLLEN);
    cfs_close(file);
    /* The URL ends at the first space or line end. webpageptr is free
       until a page loads. */
    for(webpageptr = editurl; *webpageptr > ' '; ++webpageptr);
    *webpageptr = 0;
  }
#endif /* WWW_CONF_HOMEPAGE_FILE */

#if WWW_CONF_WITH_WGET || defined(WWW_CONF_WGET_EXEC)
#if CTK_CONF_WINDOWS
  /* Create download dialog.*/
  ctk_dialog_new(&wgetdialog, 38, 7);
  CTK_WIDGET_ADD(&wgetdialog, &wgetlabel1);
  CTK_WIDGET_ADD(&wgetdialog, &wgetlabel2);
  CTK_WIDGET_ADD(&wgetdialog, &wgetnobutton);
  CTK_WIDGET_ADD(&wgetdialog, &wgetyesbutton);
#endif /* CTK_CONF_WINDOWS */
#endif /* WWW_CONF_WITH_WGET || WWW_CONF_WGET_EXEC */

  ctk_window_open(&mainwindow);

  if(*editurl != 0) {
    /* Open the default URL as if "Go" had been clicked. */
    process_post(&www_process, ctk_signal_widget_activate, &gobutton);
  } else {
    CTK_WIDGET_EDIT(&urlentry);
  }

  while(1) {

    PROCESS_WAIT_EVENT();

#ifdef __APPLE2__
    if(gr_showing && ev != tcpip_event && ev != resolv_event_found) {
      if(ev == ctk_signal_window_close ||
		ev == PROCESS_EVENT_EXIT) {
	quit();
      } else if(gr_poll()) {
	/* Leave the picture through the Back button below. */
	if(!mixed) {
	  gr_leave();
	}
	ev = ctk_signal_widget_activate;
	w = (struct ctk_widget *)&backbutton;
      } else {
	etimer_reset(&gr_timer);
	continue;
      }
      if(ev != ctk_signal_widget_activate) {
	continue;
      }
    }
#endif /* __APPLE2__ */

    if(ev == ctk_signal_keypress) {
      linkkey = (unsigned char)(size_t)data;
      w = NULL;
      if(linkkey == KEY_RELOAD
#ifdef __APPLE2__
	 || (linkkey == CH_ENTER && ERROR_VIEW)
#endif /* __APPLE2__ */
	 ) {
	w = (struct ctk_widget *)&gobutton;
#if WWW_CONF_HISTORY_SIZE > 0
      } else if(linkkey == KEY_FORWARD && history_forward != 0) {
	w = (struct ctk_widget *)&forwardbutton;
      } else if((linkkey == KEY_BACK || linkkey == CH_ESC) &&
		(history_back != 0
#ifdef __APPLE2__
		 || mixed /* the top line is not there */
#endif /* __APPLE2__ */
		 )) {
	w = (struct ctk_widget *)&backbutton;
#ifdef __APPLE2__
	if(ERROR_VIEW) {
	  w = (struct ctk_widget *)&exitbutton;
	}
#endif /* __APPLE2__ */
#endif /* WWW_CONF_HISTORY_SIZE > 0 */
      }
      if(w != NULL) {
	ev = ctk_signal_widget_activate;
      }
    }

    if(ev == PROCESS_EVENT_TIMER && blinklabel.w != 0) {
      blink();
    }

    /* The accesskey of a link. Not while loading: a key held down repeats. */
    if(ev == ctk_signal_keypress && !loading) {
      if(linkkey & 0x40) {
	linkkey |= 0x20; /* caps lock */
      }
      for(w = mainwindow.active; w != NULL; w = w->next) {
	if(w->type == CTK_WIDGET_HYPERLINK &&
	   ((struct linkattrib *)w)->key == linkkey) {
	  ev = ctk_signal_hyperlink_activate;
	  break;
	}
      }
    }

    if(ev == tcpip_event) {
      webclient_appcall(data);
    } else if(ev == ctk_signal_widget_activate) {
      if(w == (struct ctk_widget *)&gobutton ||
#ifdef __APPLE2__
	 w == (struct ctk_widget *)&refreshbutton ||
#endif /* __APPLE2__ */
	 w == (struct ctk_widget *)&urlentry) {
#if WWW_CONF_HISTORY_SIZE > 0
	if(strcmp(url, editurl) != 0) { /* else the page is only reloaded */
	  log_back();
	}
#endif /* WWW_CONF_HISTORY_SIZE > 0 */
	memcpy(url, editurl, WWW_CONF_MAX_URLLEN);
	petsciiconv_toascii(url, WWW_CONF_MAX_URLLEN);
	open_page(0);
#if WWW_CONF_HISTORY_SIZE > 0
      } else if(w == (struct ctk_widget *)&backbutton) {
	if(history_back != 0) {
	  --history_back;
	  ++history_forward;
	  if(history_next == history[0]) {
	    history_next += sizeof(history);
	  }
	  history_next -= WWW_CONF_MAX_URLLEN;
	  history_swap();
	} else {
	  *url = 0; /* leaves a picture that was the first page */
	}
	open_page(0);
      } else if(w == (struct ctk_widget *)&forwardbutton) {
	--history_forward;
	history_swap();
	history_advance();
	open_page(0);
#endif /* WWW_CONF_HISTORY_SIZE > 0 */
      } else if(w == (struct ctk_widget *)&downbutton) {
	open_page(pagey + WWW_CONF_WEBPAGE_HEIGHT - 2);
#ifdef __APPLE2__
      } else if(w == (struct ctk_widget *)&exitbutton) {
	/* The empty browser window, with the same error. */
	gr_leave();
	start_loading();
	end_page(statustext.text);
#endif /* __APPLE2__ */
#if WWW_CONF_WITH_WGET || defined(WWW_CONF_WGET_EXEC)
      } else if(w == (struct ctk_widget *)&wgetnobutton) {
#if CTK_CONF_WINDOWS
	ctk_dialog_close();
#else /* CTK_CONF_WINDOWS */
	clear_page();
#endif /* CTK_CONF_WINDOWS */
      } else if(w == (struct ctk_widget *)&wgetyesbutton) {
#if CTK_CONF_WINDOWS
	ctk_dialog_close();
#else /* CTK_CONF_WINDOWS */
	clear_page();
#endif /* CTK_CONF_WINDOWS */
#if WWW_CONF_WITH_WGET
	quit();
	argptr = arg_alloc((char)WWW_CONF_MAX_URLLEN);
	if(argptr != NULL) {
	  strncpy(argptr, url, WWW_CONF_MAX_URLLEN);
	}
	program_handler_load("wget.prg", argptr);
#else /* WWW_CONF_WITH_WGET */
	petsciiconv_topetscii(url, sizeof(url));
	/* Clear screen */
	ctk_restore();
	WWW_CONF_WGET_EXEC(url);
	redraw_window();
	show_statustext("Cannot exec wget");
#endif /* WWW_CONF_WITH_WGET */
#endif /* WWW_CONF_WITH_WGET || WWW_CONF_WGET_EXEC */
#if WWW_CONF_FORMS
      } else {
	/* Assume form widget. */
	formsubmit((struct inputattrib *)
		   (((char *)w) - offsetof(struct inputattrib, widget)));
#endif /* WWW_CONF_FORMS */
      }
    } else if(ev == ctk_signal_hyperlink_activate) {
#if WWW_CONF_HISTORY_SIZE > 0
      log_back();
#endif /* WWW_CONF_HISTORY_SIZE > 0 */
      set_link(w->widget.hyperlink.url);
      open_page(0);
    } else if(ev == ctk_signal_hyperlink_hover) {
      if(CTK_WIDGET_TYPE((struct ctk_widget *)data) == CTK_WIDGET_HYPERLINK) {
#ifdef WITH_PETSCII
	strncpy(statustexturl, w->widget.hyperlink.url,
		sizeof(statustexturl));
	petsciiconv_topetscii(statustexturl, sizeof(statustexturl));
	show_statustext(statustexturl);
#else /* WITH_PETSCII */
	/* No copy needed. The link stays in memory until the next page
	   connects, which sets a new status text first. */
	show_statustext(w->widget.hyperlink.url);
#endif /* WITH_PETSCII */
      }
#if UIP_UDP
    } else if(ev == resolv_event_found) {
      /* Either found a hostname, or not. */
      if((char *)data != NULL &&
	 resolv_lookup((char *)data, NULL) == RESOLV_STATUS_CACHED) {
	open_url();
      } else {
	end_error("Host not found");
      }
#endif /* UIP_UDP */
    } else if(ev == ctk_signal_window_close ||
	      ev == PROCESS_EVENT_EXIT) {
      quit();
    }
  }
  PROCESS_END();
}
/*-----------------------------------------------------------------------------------*/
/* set_url():
 *
 * Constructs an URL from the arguments and puts it into the global
 * "url" variable and the visible "editurl" (which is shown in the URL
 * text entry widget in the browser window).
 */
static void
set_url(char *host, uint16_t port, char *file)
{
  memset(url, 0, WWW_CONF_MAX_URLLEN);
  
  if(strncmp(file, http_http, 7) == 0) {
    strncpy(url, file, sizeof(url));
  } else {
    strcpy(url, http_http);
    strcpy(url + 7, host);
    strcpy(url + 7 + strlen(host), file);
  }

  show_url();
}
/*-----------------------------------------------------------------------------------*/
/* webclient_aborted():
 *
 * Callback function. Called from the webclient when the HTTP
 * connection was abruptly aborted.
 */
void
webclient_aborted(void)
{
  end_error("Connection reset by peer");
}
/*-----------------------------------------------------------------------------------*/
/* webclient_timedout():
 *
 * Callback function. Called from the webclient when the HTTP
 * connection timed out.
 */
void
webclient_timedout(void)
{
  end_error("Connection timed out");
}
/*-----------------------------------------------------------------------------------*/
/* webclient_closed():
 *
 * Callback function. Called from the webclient when the HTTP
 * connection was closed after a request from the "webclient_close()"
 * function.
 */
void
webclient_closed(void)
{
  /* Only room() closes the connection: the page goes on. */
  more = 1;
  end_page("More below");
}
/*-----------------------------------------------------------------------------------*/
/* webclient_connected():
 *
 * Callback function. Called from the webclient when the HTTP
 * connection is connected.
 */
void
webclient_connected(void)
{
  start_loading();

  show_statustext("Request sent...");
  set_url(webclient_hostname(), webclient_port(), webclient_filename());

  htmlparser_init();
}
/*-----------------------------------------------------------------------------------*/
/* webclient_datahandler():
 *
 * Callback function. Called from the webclient module when HTTP data
 * has arrived.
 */
void
webclient_datahandler(char *data, uint16_t len)
{
  if(len > 0) {
    if(strstr(webclient_mimetype(), http_html + 1) != 0) {
      (receivingmsg + RECEIVING_DOTS)[count] = '.';
      count = (count + 1) & 3;
      (receivingmsg + RECEIVING_DOTS)[count] = ' ';
      show_statustext(receivingmsg);
      htmlparser_parse(data, len);
#ifdef __APPLE2__
      /* The text of a mixed page replaces the old one at once: end_page(). */
      if(!mixed)
#endif /* __APPLE2__ */
      redraw_window();
    } else {
      uip_abort();
      loading = 0;
#ifdef __APPLE2__
      gr_release();
#endif /* __APPLE2__ */
#if WWW_CONF_WITH_WGET || defined(WWW_CONF_WGET_EXEC)
#if CTK_CONF_WINDOWS
      ctk_dialog_open(&wgetdialog);
#else /* CTK_CONF_WINDOWS */
      /* A row is drawn up to the first 0: blanks before the text. */
      memset(webpage + WWW_CONF_WEBPAGE_WIDTH * 5, ' ', WWW_CONF_WEBPAGE_WIDTH * 2);
      strcpy(webpage + WWW_CONF_WEBPAGE_WIDTH * 5 + (WWW_CONF_WEBPAGE_WIDTH - 34) / 2,
	     "This web page cannot be displayed.");
      strcpy(webpage + WWW_CONF_WEBPAGE_WIDTH * 6 + (WWW_CONF_WEBPAGE_WIDTH - 34) / 2,
	     "Would you like to download instead?");
      add_widget(&wgetnobutton);
      add_widget(&wgetyesbutton);
      CTK_WIDGET_FOCUS(&mainwindow, &wgetyesbutton);
      show_buttons();
#endif /* CTK_CONF_WINDOWS */
#endif /* WWW_CONF_WITH_WGET || WWW_CONF_WGET_EXEC */
    }
  }

  if(data == NULL) {
    end_page("Done");
  }
}
/*-----------------------------------------------------------------------------------*/
/* 1 if there is room for more of the page. A full page is only left when something
   else arrives for it: the Down button must not lead to an empty page. */
static unsigned char
room(void)
{
#ifdef __APPLE2__
  if(gr_showing < 3)
#endif /* __APPLE2__ */
  if(loading && y == webpagelabel.h) {
    loading = 0;
    webclient_close();
  }
  return loading;
}
/*-----------------------------------------------------------------------------------*/
static void
add_pagewidget(char *text, unsigned char size, char *attrib, unsigned char type,
	       unsigned char border)
{
  char *wptr;
  static unsigned char maxwidth;

  newlines = 0;
#ifdef __APPLE2__
  gr_release();
#endif /* __APPLE2__ */

  if(!room()) {
    return;
  }

  maxwidth = (type == CTK_WIDGET_HYPERLINK)
    ? WWW_CONF_WEBPAGE_WIDTH
    : (size ? WWW_CONF_WEBPAGE_WIDTH - (1 + 2 * border)
	    : WWW_CONF_WEBPAGE_WIDTH);

  /* If the text of the link is too long so that it does not fit into
     the width of the current window, counting from the current x
     coordinate, we first try to jump to the next line. */
  if(size + x > maxwidth) {
    htmlparser_newline();
    if(!room()) {
      return;
    }
  }

  /* If the text of the link still is too long, we just chop it off!
     XXX: this is not really the right thing to do, we should probably
     either make a link into a multiline link, or add multiple
     buttons. But this will do for now. */
  if(size > maxwidth) {
    text[maxwidth] = 0;
    size = maxwidth;
  }

  if(firsty == pagey) {
    static unsigned char attriblen;

    attriblen = strlen(attrib);

    wptr = webpageptr;
    /* To save memory, we'll copy the widget text to the web page
       drawing area and reference it from there. */
    wptr[0] = 0;
    wptr += border;
    memcpy(wptr, text, size);
    wptr[size] = 0;
    /* Hyperlinks sit tight against the next character. Buttons still
       keep a gap after the closing bracket. */
    if(type != CTK_WIDGET_HYPERLINK) {
      wptr[size + border] = ' ';
    }

    switch(type) {
    case CTK_WIDGET_HYPERLINK: {
      struct linkattrib *linkptr =
	(struct linkattrib *)add_pageattrib(sizeof(struct linkattrib) /* incl 1 attrib char */ + attriblen);
      if(linkptr != NULL) {
	CTK_HYPERLINK_NEW(&linkptr->hyperlink, PAGE_X + x, y + webpagelabel.y, size, wptr, linkptr->url);
	strcpy(linkptr->url, attrib);
	linkptr->key = htmlparser_linkkey;
	CTK_WIDGET_SET_FLAG(&linkptr->hyperlink, CTK_WIDGET_FLAG_MONOSPACE);
	add_widget(&linkptr->hyperlink);
      }
      break;
    }
#if WWW_CONF_FORMS
    case CTK_WIDGET_BUTTON: {
      struct submitattrib *submitptr =
	(struct submitattrib *)add_pageattrib(sizeof(struct submitattrib) /* incl 1 attrib char */ + attriblen);
      if(submitptr != NULL) {
	CTK_BUTTON_NEW((struct ctk_button *)&submitptr->button, PAGE_X + x, y + webpagelabel.y, size, wptr);
	add_forminput((struct inputattrib *)submitptr);
	submitptr->formptr = formptr;
	strcpy(submitptr->name, attrib);
	CTK_WIDGET_SET_FLAG(&submitptr->button, CTK_WIDGET_FLAG_MONOSPACE);
	add_widget(&submitptr->button);
      }
      break;
    }
    case CTK_WIDGET_TEXTENTRY: {
      struct textattrib *textptr =
	(struct textattrib *)add_pageattrib(sizeof(struct textattrib) /* incl 1 attrib char */ + attriblen
					    + (size ? WWW_CONF_MAX_INPUTVALUELEN : strlen(text)) + 1);
      if(textptr != NULL) {
	CTK_TEXTENTRY_NEW((struct ctk_textentry *)&textptr->textentry, PAGE_X + x, y + webpagelabel.y, size, 1,
	  textptr->name + attriblen + 1, WWW_CONF_MAX_INPUTVALUELEN);
	add_forminput((struct inputattrib *)textptr);
	textptr->formptr = formptr;
	petsciiconv_topetscii(text, strlen(text));
	strcpy(textptr->textentry.text, text);
	strcpy(textptr->name, attrib);
	if(size) {
	  CTK_WIDGET_SET_FLAG(&textptr->textentry, CTK_WIDGET_FLAG_MONOSPACE);
	  add_widget(&textptr->textentry);
	}
      }
      break;
    }
#endif /* WWW_CONF_FORMS */
    }
  }
  /* Buttons reserve the bracket cells and one gap. A hyperlink is
     exactly as wide as its label. */
  if(size && type != CTK_WIDGET_HYPERLINK) {
    size += 1 + 2 * border;
  }
  x += size;

  if(firsty == pagey) {
    webpageptr += size;
  }

  if(x == WWW_CONF_WEBPAGE_WIDTH) {
    htmlparser_newline();
  }
}
/*-----------------------------------------------------------------------------------*/
void
htmlparser_newline(void)
{
#ifdef WITH_PETSCII
  char *wptr;
#endif /* WITH_PETSCII */

#ifdef __APPLE2__
  gr_release();
#endif /* __APPLE2__ */
#if defined(__APPLE2__) && !defined(WITH_80COL)
  /* A full <gr16> row has already ended the line, so its <br> is spare. */
  if(gr_showing == 4 && x == 0) {
    return;
  }
  if(mixed == 2) {
    mixed = 1;
    return;
  }
#endif /* __APPLE2__ && !WITH_80COL */
  if(++newlines > 2) {
    return;
  }

  if(pagey < firsty) {
    ++pagey;
    x = 0;
    return;
  }

  if(!loading) {
    return;
  }
#ifdef __APPLE2__
  if(gr_showing < 3)
#endif /* __APPLE2__ */
  if(y == webpagelabel.h) {
    return; /* full: see room() */
  }

  webpageptr += (WWW_CONF_WEBPAGE_WIDTH - x);
  ++y;
  x = 0;
#ifdef __APPLE2__
  dgr_row_done(y - 1);
#ifdef WITH_80COL
  if(mixed && gr_showing && y == MIX_ROWS) {
#else /* WITH_80COL */
  if(mixed && gr_showing && y == (dgr_color ? 2 * MIX_ROWS : MIX_ROWS)) {
#endif /* WITH_80COL */
    mix_text();
  }
#endif /* __APPLE2__ */

#ifdef WITH_PETSCII
  wptr = webpageptr - WWW_CONF_WEBPAGE_WIDTH;
  petsciiconv_topetscii(wptr, WWW_CONF_WEBPAGE_WIDTH);
#endif /* WITH_PETSCII */

#ifdef __APPLE2__
#ifdef WITH_80COL
  if(gr_showing >= 3 && y == 24) {
#else /* WITH_80COL */
  /* A row of a color picture is two lines. */
  if(gr_showing >= 3 && y == (dgr_color ? 48 : 24)) {
#endif /* WITH_80COL */
    loading = 0;
    webclient_close();
  }
#endif /* __APPLE2__ */
}
/*-----------------------------------------------------------------------------------*/
void
htmlparser_set_wordgap(unsigned char on)
{
  wordgap = on;
}
/*-----------------------------------------------------------------------------------*/
void
htmlparser_word(char *word, unsigned char wordlen)
{
  static unsigned char extra;

  newlines = 0;
  extra = wordgap;
#ifdef __APPLE2__
  gr_release();
  if(home_page) {
    extra = 0;
  }
#endif /* __APPLE2__ */
  if(wordlen == WWW_CONF_WEBPAGE_WIDTH) {
    extra = 0; /* a whole line */
  }

  if(room()) {
    if(wordlen + extra > WWW_CONF_WEBPAGE_WIDTH - x) {
      htmlparser_newline();
    }

    if(room()) {
      if(pagey == firsty) {
	memcpy(webpageptr, word, wordlen);
	webpageptr += wordlen;
	if(extra) {
	  *webpageptr = ' ';
	  ++webpageptr;
	}
      }
      x += wordlen + extra;
      if(x == WWW_CONF_WEBPAGE_WIDTH) {
	htmlparser_newline();
      }
    }
  }
}
/*-----------------------------------------------------------------------------------*/
void
htmlparser_link(char *text, unsigned char textlen, char *url)
{
  static unsigned char lead;
  static unsigned char end;

  /* No link for https or fragment-only as we would't be able to handle it anyway. */
  if(url[0] == ISO_hash || strncmp(url, http_https, sizeof(http_https) - 1) == 0) {
    htmlparser_word(text, textlen);
    return;
  }

  /* Spaces written inside the tag are not part of the label, and they
     are not printed beside it either. */
  lead = 0;
  end = textlen;
  while(lead < end && text[lead] == ISO_space) {
    ++lead;
  }
  while(end > lead && text[end - 1] == ISO_space) {
    --end;
  }
  if(end > lead) {
    add_pagewidget(text + lead, (unsigned char)(end - lead), url,
		   CTK_WIDGET_HYPERLINK, 0);
  }
}
/*-----------------------------------------------------------------------------------*/
#if WWW_CONF_FORMS
void
htmlparser_form(char *action)
{
  formptr = (struct formattrib *)add_pageattrib(sizeof(struct formattrib) + strlen(action));
  if(formptr != NULL) {
    formptr->nextptr = NULL;
    currptr = (struct inputattrib *)formptr;
    strcpy(formptr->action, action);
  }
}
/*-----------------------------------------------------------------------------------*/
void
htmlparser_submitbutton(char *text, char *name)
{
  add_pagewidget(text, (unsigned char)strlen(text), name, CTK_WIDGET_BUTTON, 1);
}
/*-----------------------------------------------------------------------------------*/
void
htmlparser_inputfield(unsigned char type, unsigned char size, char *text, char *name)
{
  if(type == HTMLPARSER_INPUTTYPE_HIDDEN) {
    add_pagewidget(text,    0, name, CTK_WIDGET_TEXTENTRY, 0);
  } else {
    add_pagewidget(text, size, name, CTK_WIDGET_TEXTENTRY, 1);
  }
}
/*-----------------------------------------------------------------------------------*/
static void
add_query(char delimiter, char *string)
{
  static char *query;
  unsigned char length;

  if(delimiter == ISO_questionmark) {
    query = url + strlen(url);
  }

  length = strlen(string);
  if(query - url + WWW_CONF_MAX_URLLEN - 1 /* delimiter */ < length) {
    return;
  }

  *query++ = delimiter;
  strcpy(query, string);
  if(delimiter == ISO_eq) {
    char *space = query;

    petsciiconv_toascii(query, length);
    while((space = strchr(space, ISO_space)) != NULL) {
      *space = ISO_plus;
    }
  }
  query += length;
}
/*-----------------------------------------------------------------------------------*/
static void
formsubmit(struct inputattrib *trigger)
{
  struct inputattrib *input;
  struct formattrib *form = trigger->formptr;
  char delimiter = ISO_questionmark;

#if WWW_CONF_HISTORY_SIZE > 0
  log_back(); /* before the URL changes */
#endif /* WWW_CONF_HISTORY_SIZE > 0 */
  set_link(form->action);

  /* No button pressed so prepare to look for default button. */
  if(trigger->widget.type == CTK_WIDGET_TEXTENTRY) {
    trigger = NULL;
  }

  for(input = form->nextptr; input != NULL; input = input->nextptr) {
    char *name;
    char *value;

    if(input->widget.type == CTK_WIDGET_TEXTENTRY) {
      name  = ((struct textattrib *)input)->name;
      value = ((struct textattrib *)input)->textentry.text;
    } else {
      /* Consider first button as default button. */
      if(trigger == NULL) {
        trigger = input;
      }
      if(input != trigger) {
        continue;
      }
      name  = ((struct submitattrib *)input)->name;
      value = ((struct submitattrib *)input)->button.text;
    }

    add_query(delimiter, name);
    add_query(ISO_eq, value);
    delimiter = ISO_ampersand;
  }

  open_page(0);
}
#endif /* WWW_CONF_FORMS */
/*-----------------------------------------------------------------------------------*/
