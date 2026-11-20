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
#ifdef __APPLE2__
#include <apple2.h>
#include <conio.h>
#endif /* __APPLE2__ */
#if WWW_CONF_WITH_WGET
#include "program-handler.h"
#endif /* WWW_CONF_WITH_WGET */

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
/* <gr> is 1 (full lo-res), <gr2> is 2 (mixed), <dgr> is 3 (double lo-res).
   0 means the page stays text. gr_showing holds the mode on screen. */
static unsigned char gr_pending;
static unsigned char gr_showing;
static unsigned char gr_armed;
static unsigned char home_page;
static struct etimer gr_timer;

#define GR_SOFT(addr) ((*(volatile uint8_t *)(addr)) = 0)

static void gr_leave(void);
static void gr_enter(void);
static void gr_poll(void);
static void redraw_window(void);

static void
gr_leave(void)
{
  if(gr_showing) {
    if(gr_showing == 3) {
      GR_SOFT(0xC05F); /* AN3 on: double resolution off */
    }
    GR_SOFT(0xC051); /* TXTSET */
#ifdef WITH_80COL
    videomode(VIDEOMODE_80COL);
#else /* WITH_80COL */
    GR_SOFT(0xC00C); /* 80COL off */
#endif /* WITH_80COL */
    gr_showing = 0;
  }
  gr_pending = 0;
  gr_armed = 0;
}

static void
gr_enter(void)
{
  unsigned char mode;

  mode = gr_pending;
  gr_pending = 0;
  if(mode < 1 || mode > 3) {
    return;
  }
  GR_SOFT(0xC010); /* clear the keyboard strobe */
  GR_SOFT(0xC054); /* page 1 */
  GR_SOFT(0xC056); /* lo-res, not hi-res */
  if(mode == 3) {
    /* Double lo-res: 80-column video with AN3 off. On a IIc, $C05E only
       reaches AN3 while IOUDIS is on; the IIe ignores $C07E. */
    GR_SOFT(0xC07E);
    GR_SOFT(0xC00D); /* 80COL on */
    GR_SOFT(0xC05E); /* AN3 off: double resolution on */
  } else {
#ifdef WITH_80COL
    /* Lo-res is the 40-column page in main memory. Drop 80-column video
       or the picture is read from the wrong half of the screen. */
    GR_SOFT(0xC00C);
#endif /* WITH_80COL */
  }
  if(mode == 2) {
    GR_SOFT(0xC053); /* mixed: bottom four rows stay text */
  } else {
    GR_SOFT(0xC052); /* full graphics */
  }
  GR_SOFT(0xC050); /* TXTCLR */
  gr_showing = mode;
  gr_armed = 0;
  etimer_set(&gr_timer, CLOCK_SECOND / 8);
}

static void
gr_poll(void)
{
  unsigned char key;
  unsigned char down;

  if(!gr_showing) {
    return;
  }
  key = *(volatile uint8_t *)0xC000;
#ifdef WITH_MOUSE
  down = mouse_buttons() != 0;
#else /* WITH_MOUSE */
  down = 0;
#endif /* WITH_MOUSE */
  /* Ignore a button or key that was already down when the page flipped. */
  if(!gr_armed) {
    if(!down && (key & 0x80) == 0) {
      gr_armed = 1;
    }
    return;
  }
  if(down || (key & 0x80)) {
    GR_SOFT(0xC010);
    gr_leave();
    redraw_window();
  }
}
#endif /* __APPLE2__ */

void
htmlparser_graphics(unsigned char mode)
{
#ifdef __APPLE2__
  if(mode >= 1 && mode <= 3) {
    gr_pending = mode;
  }
  if(mode == 3) {
    /* The picture is drawn from the page buffer without a window, and
       its digits must not get word gaps. */
    home_page = 1;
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

/* The CTK widgets for the main window. */
static struct ctk_window mainwindow;

#if WWW_CONF_HISTORY_SIZE > 0
static struct ctk_button backbutton =
  {CTK_BUTTON(0, 0, 4, "Back")};
static struct ctk_button downbutton =
  {CTK_BUTTON(10, 0, 4, "Down")};
#else /* WWW_CONF_HISTORY_SIZE > 0 */
static struct ctk_button downbutton =
  {CTK_BUTTON(0, 0, 4, "Down")};
#endif /* WWW_CONF_HISTORY_SIZE > 0 */
static struct ctk_button stopbutton =
  {CTK_BUTTON(WWW_CONF_WEBPAGE_WIDTH - 16, 0, 4, "Stop")};
static struct ctk_button gobutton =
  {CTK_BUTTON(WWW_CONF_WEBPAGE_WIDTH - 4, 0, 2, "Go")};

static struct ctk_separator sep1 =
  {CTK_SEPARATOR(0, 2, WWW_CONF_WEBPAGE_WIDTH)};

static char editurl[WWW_CONF_MAX_URLLEN + 1];
static struct ctk_textentry urlentry =
  {CTK_TEXTENTRY(0, 1, WWW_CONF_WEBPAGE_WIDTH - 2,
		 1, editurl, WWW_CONF_MAX_URLLEN)};
static struct ctk_label webpagelabel =
  {CTK_LABEL(0, 3, WWW_CONF_WEBPAGE_WIDTH,
	     WWW_CONF_WEBPAGE_HEIGHT, webpage)};

static char statustexturl[WWW_CONF_WEBPAGE_WIDTH];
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
/* The char arrays that hold the history of visited URLs. */
static char history[WWW_CONF_HISTORY_SIZE][WWW_CONF_MAX_URLLEN];
static unsigned char history_last;
#endif /* WWW_CONF_HISTORY_SIZE > 0 */

struct linkattrib {
  struct ctk_hyperlink hyperlink;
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
static unsigned short firsty, pagey;
static unsigned char newlines;

/* 1: a flushed word is followed by one space. <a> turns this off so the
   tag does not invent a gap of its own. */
static unsigned char wordgap = 1;

static unsigned char count;
static char receivingmsgs[4][23] = {
  "Receiving web page ...",
  "Receiving web page. ..",
  "Receiving web page.. .",
  "Receiving web page... "
};

PROCESS(www_process, "Web browser");

AUTOSTART_PROCESSES(&www_process);

static void formsubmit(struct inputattrib *trigger);

/*-----------------------------------------------------------------------------------*/
/* make_window()
 *
 * Creates the web browser's window.
 */
static void
make_window(void)
{
#if WWW_CONF_HISTORY_SIZE > 0
  CTK_WIDGET_ADD(&mainwindow, &backbutton);
#endif /* WWW_CONF_HISTORY_SIZE > 0 */
  CTK_WIDGET_ADD(&mainwindow, &downbutton);
  CTK_WIDGET_ADD(&mainwindow, &stopbutton);
  CTK_WIDGET_ADD(&mainwindow, &gobutton);
  CTK_WIDGET_ADD(&mainwindow, &urlentry);
  CTK_WIDGET_ADD(&mainwindow, &sep1);
  CTK_WIDGET_ADD(&mainwindow, &webpagelabel);
  CTK_WIDGET_SET_FLAG(&webpagelabel, CTK_WIDGET_FLAG_MONOSPACE);
  CTK_WIDGET_ADD(&mainwindow, &sep2);
  CTK_WIDGET_ADD(&mainwindow, &statustext);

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
static char *
add_pageattrib(unsigned size)
{
  char *ptr;

  if(pageattribptr + size > pageattribs + sizeof(pageattribs)) {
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
  ctk_window_clear(&mainwindow);
  make_window();
  memset(webpage, 0, WWW_CONF_WEBPAGE_WIDTH * WWW_CONF_WEBPAGE_HEIGHT);
  redraw_window();
}
/*-----------------------------------------------------------------------------------*/
static void
show_url(void)
{
  memcpy(editurl, url, WWW_CONF_MAX_URLLEN);
  strncpy(editurl, "http://", 7);
  petsciiconv_topetscii(editurl + 7, WWW_CONF_MAX_URLLEN - 7);
  CTK_WIDGET_REDRAW(&urlentry);
}
/*-----------------------------------------------------------------------------------*/
static void
start_loading(void)
{
#ifdef __APPLE2__
  gr_leave();
#endif /* __APPLE2__ */
  loading = 1;
#ifdef __APPLE2__
  home_page = 0;
#endif /* __APPLE2__ */
  x = y = 0;
  pagey = 0;
  newlines = 0;
  webpageptr = webpage;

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
  unsigned char y;
  unsigned char i;
  unsigned char c;
  char *line;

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
static unsigned char dgr_auxrow[40];

static unsigned char
dgr_hex(unsigned char c)
{
  if(c >= '0' && c <= '9') {
    return c - '0';
  }
  c |= 0x20;
  if(c >= 'a' && c <= 'f') {
    return c - 'a' + 10;
  }
  return 0x0f;
}

static void
dgr_draw(void)
{
  /* Two bits per cell, bit 1 top and bit 0 bottom, to a lo-res byte. */
  static const unsigned char cell[4] = {0x00, 0xf0, 0x0f, 0xff};
  static unsigned char *row;
  static char *line;
  static unsigned char y, i, v, store;

  /* With 80STORE on, PAGE2 picks aux memory for $400-$7FF. */
  store = *(volatile uint8_t *)0xC018 & 0x80;
  GR_SOFT(0xC001); /* 80STORE on */
  for(y = 0; y < 24; ++y) {
    row = (unsigned char *)(0x400 + ((y & 7) << 7) + (y >> 3) * 40);
    line = (y < WWW_CONF_WEBPAGE_HEIGHT)
      ? webpage + (unsigned short)y * WWW_CONF_WEBPAGE_WIDTH : NULL;
    for(i = 0; i < 40; ++i) {
      v = 0x0f;
      if(line != NULL) {
	if(line[i] == 0) {
	  line = NULL;
	} else {
	  v = dgr_hex((unsigned char)line[i]);
	}
      }
      dgr_auxrow[i] = cell[v >> 2];
      row[i] = cell[v & 3];
    }
    /* A mouse interrupt must not draw into aux while PAGE2 is on. */
    __asm__("php");
    __asm__("sei");
    GR_SOFT(0xC055);
    for(i = 0; i < 40; ++i) {
      row[i] = dgr_auxrow[i];
    }
    GR_SOFT(0xC054);
    __asm__("plp");
  }
  if(!store) {
    GR_SOFT(0xC000); /* 80STORE off */
  }
}
#endif /* __APPLE2__ */
/*-----------------------------------------------------------------------------------*/
static void
end_page(char *status, void *focus)
{
#ifdef __APPLE2__
  if(gr_pending == 3) {
    dgr_draw();
    gr_enter();
    return;
  }
  if(home_page) {
    home_draw();
    if(gr_pending) {
      gr_enter();
    }
    return;
  }
#endif /* __APPLE2__ */
  show_statustext(status);
  petsciiconv_topetscii(webpageptr - x, x);
  CTK_WIDGET_FOCUS(&mainwindow, focus);
  redraw_window();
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
/* open_url():
 *
 * Called when the URL present in the global "url" variable should be
 * opened. It will call the hostname resolver as well as the HTTP
 * client requester.
 */
static void
open_url(void)
{
  unsigned char i;
  static char host[32];
  char *file;
  register char *urlptr;
  static uip_ipaddr_t addr;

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
    show_statustext("Out of memory error");
  } else {
    show_statustext("Connecting...");
  }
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
  if(strncmp(url, history[(int)history_last], WWW_CONF_MAX_URLLEN) != 0) {
    memcpy(history[(int)history_last], url, WWW_CONF_MAX_URLLEN);
    ++history_last;
    if(history_last >= WWW_CONF_HISTORY_SIZE) {
      history_last = 0;
    }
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
#if WWW_CONF_WITH_WGET
  static char *argptr;
#endif /* WWW_CONF_WITH_WGET */

  w = (struct ctk_widget *)data;

  PROCESS_BEGIN();

  /* Create the main window. */
  memset(webpage, 0, sizeof(webpage));
  ctk_window_new(&mainwindow, WWW_CONF_WEBPAGE_WIDTH,
		 WWW_CONF_WEBPAGE_HEIGHT+5, "Web browser");
  make_window();
#ifdef WWW_CONF_HOMEPAGE
  strncpy(editurl, WWW_CONF_HOMEPAGE, sizeof(editurl));
#endif /* WWW_CONF_HOMEPAGE */
  CTK_WIDGET_FOCUS(&mainwindow, &urlentry);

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

  while(1) {

    PROCESS_WAIT_EVENT();

#ifdef __APPLE2__
    if(gr_showing) {
      if(ev == tcpip_event) {
	webclient_appcall(data);
      } else if(ev == ctk_signal_window_close ||
		ev == PROCESS_EVENT_EXIT) {
	gr_leave();
	quit();
      } else {
	gr_poll();
	if(gr_showing) {
	  etimer_reset(&gr_timer);
	}
      }
      continue;
    }
#endif /* __APPLE2__ */

    if(ev == tcpip_event) {
      webclient_appcall(data);
    } else if(ev == ctk_signal_widget_activate) {
      if(w == (struct ctk_widget *)&gobutton ||
	 w == (struct ctk_widget *)&urlentry) {
	start_loading();
	firsty = 0;
#if WWW_CONF_HISTORY_SIZE > 0
	log_back();
#endif /* WWW_CONF_HISTORY_SIZE > 0 */
	memcpy(url, editurl, WWW_CONF_MAX_URLLEN);
	petsciiconv_toascii(url, WWW_CONF_MAX_URLLEN);
	open_url();
	CTK_WIDGET_FOCUS(&mainwindow, &gobutton);
#if WWW_CONF_HISTORY_SIZE > 0
      } else if(w == (struct ctk_widget *)&backbutton) {
	firsty = 0;
	start_loading();
	--history_last;
	/* Note: history_last is unsigned ! */
	if(history_last > WWW_CONF_HISTORY_SIZE) {
	  history_last = WWW_CONF_HISTORY_SIZE - 1;
	}
	memcpy(url, history[(int)history_last], WWW_CONF_MAX_URLLEN);
	*history[(int)history_last] = 0;
	open_url();
	CTK_WIDGET_FOCUS(&mainwindow, &backbutton);
#endif /* WWW_CONF_HISTORY_SIZE > 0 */
      } else if(w == (struct ctk_widget *)&downbutton) {
	firsty = pagey + WWW_CONF_WEBPAGE_HEIGHT - 2;
	start_loading();
	open_url();
	CTK_WIDGET_FOCUS(&mainwindow, &downbutton);
      } else if(w == (struct ctk_widget *)&stopbutton) {
	loading = 0;
	webclient_close();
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
      firsty = 0;
#if WWW_CONF_HISTORY_SIZE > 0
      log_back();
#endif /* WWW_CONF_HISTORY_SIZE > 0 */
      set_link(w->widget.hyperlink.url);
      show_url();
      open_url();
      start_loading();
      CTK_WIDGET_FOCUS(&mainwindow, &stopbutton);
    } else if(ev == ctk_signal_hyperlink_hover) {
      if(CTK_WIDGET_TYPE((struct ctk_widget *)data) == CTK_WIDGET_HYPERLINK) {
	strncpy(statustexturl, w->widget.hyperlink.url,
		sizeof(statustexturl));
	petsciiconv_topetscii(statustexturl, sizeof(statustexturl));
	show_statustext(statustexturl);
      }
#if UIP_UDP
    } else if(ev == resolv_event_found) {
      /* Either found a hostname, or not. */
      if((char *)data != NULL &&
	 resolv_lookup((char *)data, NULL) == RESOLV_STATUS_CACHED) {
	open_url();
      } else {
	show_statustext("Host not found");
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
  char *urlptr;

  memset(url, 0, WWW_CONF_MAX_URLLEN);
  
  if(strncmp(file, http_http, 7) == 0) {
    strncpy(url, file, sizeof(url));
  } else {
    strncpy(url, http_http, 7);
    urlptr = url + 7;
    strcpy(urlptr, host);
    urlptr += strlen(host);
    strcpy(urlptr, file);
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
  show_statustext("Connection reset by peer");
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
  show_statustext("Connection timed out");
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
  end_page("Stopped", &downbutton);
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
      count = (count + 1) & 3;
      show_statustext(receivingmsgs[count]);
      htmlparser_parse(data, len);
      redraw_window();
    } else {
      uip_abort();
#if WWW_CONF_WITH_WGET || defined(WWW_CONF_WGET_EXEC)
#if CTK_CONF_WINDOWS
      ctk_dialog_open(&wgetdialog);
#else /* CTK_CONF_WINDOWS */
      strcpy(webpage + WWW_CONF_WEBPAGE_WIDTH * 5,
	     (80 - WWW_CONF_WEBPAGE_WIDTH) / 2 +
	     "                       This web page cannot be displayed.");
      strcpy(webpage + WWW_CONF_WEBPAGE_WIDTH * 6,
	     (80 - WWW_CONF_WEBPAGE_WIDTH) / 2 +
	     "                       Would you like to download instead?");
      CTK_WIDGET_ADD(&mainwindow, &wgetnobutton);
      CTK_WIDGET_ADD(&mainwindow, &wgetyesbutton);
      CTK_WIDGET_FOCUS(&mainwindow, &wgetyesbutton);
      redraw_window();
#endif /* CTK_CONF_WINDOWS */
#endif /* WWW_CONF_WITH_WGET || WWW_CONF_WGET_EXEC */
    }
  } else {
    /* Clear remaining parts of page. */
    loading = 0;
  }

  if(data == NULL) {
    loading = 0;
    end_page("Done", &urlentry);
  }
}
/*-----------------------------------------------------------------------------------*/
static void
add_pagewidget(char *text, unsigned char size, char *attrib, unsigned char type,
	       unsigned char border)
{
  char *wptr;
  static unsigned char maxwidth;

  newlines = 0;

  if(!loading) {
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
    if(!loading) {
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
    unsigned char attriblen = strlen(attrib);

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
	CTK_HYPERLINK_NEW(&linkptr->hyperlink, x, y + 3, size, wptr, linkptr->url);
	strcpy(linkptr->url, attrib);
	CTK_WIDGET_SET_FLAG(&linkptr->hyperlink, CTK_WIDGET_FLAG_MONOSPACE);
	CTK_WIDGET_ADD(&mainwindow, &linkptr->hyperlink);
      }
      break;
    }
#if WWW_CONF_FORMS
    case CTK_WIDGET_BUTTON: {
      struct submitattrib *submitptr =
	(struct submitattrib *)add_pageattrib(sizeof(struct submitattrib) /* incl 1 attrib char */ + attriblen);
      if(submitptr != NULL) {
	CTK_BUTTON_NEW((struct ctk_button *)&submitptr->button, x, y + 3, size, wptr);
	add_forminput((struct inputattrib *)submitptr);
	submitptr->formptr = formptr;
	strcpy(submitptr->name, attrib);
	CTK_WIDGET_SET_FLAG(&submitptr->button, CTK_WIDGET_FLAG_MONOSPACE);
	CTK_WIDGET_ADD(&mainwindow, &submitptr->button);
      }
      break;
    }
    case CTK_WIDGET_TEXTENTRY: {
      struct textattrib *textptr =
	(struct textattrib *)add_pageattrib(sizeof(struct textattrib) /* incl 1 attrib char */ + attriblen
					    + (size ? WWW_CONF_MAX_INPUTVALUELEN : strlen(text)) + 1);
      if(textptr != NULL) {
	CTK_TEXTENTRY_NEW((struct ctk_textentry *)&textptr->textentry, x, y + 3, size, 1,
	  textptr->name + attriblen + 1, WWW_CONF_MAX_INPUTVALUELEN);
	add_forminput((struct inputattrib *)textptr);
	textptr->formptr = formptr;
	petsciiconv_topetscii(text, strlen(text));
	strcpy(textptr->textentry.text, text);
	strcpy(textptr->name, attrib);
	if(size) {
	  CTK_WIDGET_SET_FLAG(&textptr->textentry, CTK_WIDGET_FLAG_MONOSPACE);
	  CTK_WIDGET_ADD(&mainwindow, &textptr->textentry);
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

  webpageptr += (WWW_CONF_WEBPAGE_WIDTH - x);
  ++y;
  x = 0;

#ifdef WITH_PETSCII
  wptr = webpageptr - WWW_CONF_WEBPAGE_WIDTH;
  petsciiconv_topetscii(wptr, WWW_CONF_WEBPAGE_WIDTH);
#endif /* WITH_PETSCII */

  if(y == WWW_CONF_WEBPAGE_HEIGHT) {
    loading = 0;
    webclient_close();
  }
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
  unsigned char extra;

  newlines = 0;
  extra = wordgap;
#ifdef __APPLE2__
  if(home_page) {
    extra = 0;
  }
#endif /* __APPLE2__ */

  if(loading) {
    if(wordlen + extra > WWW_CONF_WEBPAGE_WIDTH - x) {
      htmlparser_newline();
    }

    if(loading) {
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
  unsigned char lead;
  unsigned char end;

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

#if WWW_CONF_HISTORY_SIZE > 0
  log_back();
#endif /* WWW_CONF_HISTORY_SIZE > 0 */

  show_url();
  open_url();
  start_loading();
}
#endif /* WWW_CONF_FORMS */
/*-----------------------------------------------------------------------------------*/
