/*
 * Copyright (c) 2007, Swedish Institute of Computer Science.
 * All rights reserved. 
 *
 * Redistribution and use in source and binary forms, with or without 
 * modification, are permitted provided that the following conditions 
 * are met: 
 * 1. Redistributions of source code must retain the above copyright 
 *    notice, this list of conditions and the following disclaimer. 
 * 2. Redistributions in binary form must reproduce the above copyright 
 *    notice, this list of conditions and the following disclaimer in the 
 *    documentation and/or other materials provided with the distribution. 
 * 3. Neither the name of the Institute nor the names of its contributors 
 *    may be used to endorse or promote products derived from this software 
 *    without specific prior written permission. 
 *
 * THIS SOFTWARE IS PROVIDED BY THE INSTITUTE AND CONTRIBUTORS ``AS IS'' AND 
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE 
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE 
 * ARE DISCLAIMED.  IN NO EVENT SHALL THE INSTITUTE OR CONTRIBUTORS BE LIABLE 
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL 
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS 
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) 
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT 
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY 
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF 
 * SUCH DAMAGE. 
 *
 * This file is part of the Contiki operating system.
 * 
 * Author: Oliver Schmidt <ol.sc@web.de>
 *
 */

#ifndef CONTIKI_CONF_H_
#define CONTIKI_CONF_H_

#include "6502def.h"

#define CTK_CONF_MENU_KEY         CH_ESC
#define CTK_CONF_WINDOWSWITCH_KEY 0x17  /* Ctrl-W */
#define CTK_CONF_WIDGETUP_KEY     0x01  /* Ctrl-A */
#define CTK_CONF_WIDGETDOWN_KEY   '\t'  /* Tab or Ctrl-I */

/* The mouse range. The cc65 default of 280 x 192 makes the pointer race over
   the screen, so use 28 x 40 counts for each 40-column cell. The callbacks
   in lib/mouse-cursor.S draw the pointer and have to match. */
#define MOUSE_CONF_XMAX      1119
#define MOUSE_CONF_YMAX      959
#define MOUSE_CONF_CALLBACKS mouse_wide_callbacks
#if WITH_80COL
#define MOUSE_CONF_XTOC(x) ((x) / 14)
#else
/* The text below a double lo-res picture has 80 columns (RD80VID). */
#define MOUSE_CONF_XTOC(x) ((*(volatile unsigned char *)0xC01F & 0x80) ? \
                            (x) / 14 : (x) / 28)
#endif
#define MOUSE_CONF_YTOC(y) ((y) / 40)

#if WITH_80COL
#define IRC_CONF_WIDTH  80
#else
#define IRC_CONF_WIDTH  40
#endif
#define IRC_CONF_HEIGHT 23

/* The uIP defaults (20, 10 and 8) take over 250 bytes that no program here
   needs. At most one port is listened on; UDP is for DNS and DHCP. The ARP
   table holds hosts on the local network, mostly just the router. */
#ifndef UIP_CONF_MAX_LISTENPORTS
#define UIP_CONF_MAX_LISTENPORTS 2
#endif
#ifndef UIP_CONF_UDP_CONNS
#define UIP_CONF_UDP_CONNS 2
#endif
/* The addresses of host names to remember, 44 bytes each. */
#ifndef UIP_CONF_RESOLV_ENTRIES
#define UIP_CONF_RESOLV_ENTRIES 2
#endif
#ifndef UIP_CONF_ARPTAB_SIZE
#define UIP_CONF_ARPTAB_SIZE 4
#endif

#ifndef TELNETD_CONF_MAX_IDLE_TIME
#define TELNETD_CONF_MAX_IDLE_TIME 300
#endif

#if WITH_80COL
#define WWW_CONF_WEBPAGE_WIDTH  80
#else
#define WWW_CONF_WEBPAGE_WIDTH  40
#endif
/* Links and forms of a page: 16 links of 60 characters. The default of 2000
   leaves too little memory for the network driver. */
#define WWW_CONF_PAGEATTRIB_SIZE 1200
#define WWW_CONF_WEBPAGE_HEIGHT 19
#define WWW_CONF_HISTORY_SIZE    4
/* Ten buffers have this size. The default is 255. */
#define WWW_CONF_MAX_URLLEN      245
#define WWW_CONF_WGET_EXEC(url) exec("wget", url)
/* Text file with the URL to open at startup. It may be missing. */
#define WWW_CONF_HOMEPAGE_FILE  "homepage.cfg"

#endif /* CONTIKI_CONF_H_ */
