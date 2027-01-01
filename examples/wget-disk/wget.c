/*
 * WGET - download a link and write it to a floppy.
 *
 * The web browser starts this with exec("wget", url) for everything it
 * can't show. A 140 KB disk image (.dsk .do .po) is written straight onto
 * a formatted 5.25" floppy, any other file is saved under a ProDOS name.
 *
 * Uthernet II (W5100) only. The TCP/IP of the chip itself is used and not
 * the one of Contiki. The addresses and the slot come from CONTIKI.CFG.
 */

#include <conio.h>
#include <ctype.h>
#include <device.h>
#include <dio.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <apple2_filetype.h>
#include <apple2enh.h>

typedef unsigned char u8;
typedef unsigned int  u16;

#define TRACK_LEN    4096
#define BLOCK_LEN    512
#define TRACKS       35
#define IMAGE_LEN    143360UL
#define FLOPPY_BLKS  280
#define RETRIES      3

#define KEY_ESC      27
#define KEY_RETURN   13
#define KEY_LEFT     8
#define KEY_DEL      127

/* ------------------------------------------------------------- W5100 */

#define R_GATEWAY 0x0001
#define R_MASK    0x0005
#define R_MAC     0x0009
#define R_IP      0x000F
#define R_RMSR    0x001A
#define R_TMSR    0x001B
#define R_PTIMER  0x0028

#define S_MR      0x0400
#define S_CR      0x0401
#define S_IR      0x0402
#define S_SR      0x0403
#define S_PORT    0x0404
#define S_DIPR    0x040C
#define S_DPORT   0x0410
#define S_TX_FSR  0x0420
#define S_TX_WR   0x0424
#define S_RX_RSR  0x0426
#define S_RX_RD   0x0428
#define S_DNS     0x042A

#define TX_BASE   0x4000
#define RX_BASE   0x6000
#define BUF_LEN   0x2000          /* socket 0 has all of the 8 KB */
#define BUF_MASK  0x1FFF

#define CR_OPEN    0x01
#define CR_CONNECT 0x04
#define CR_DISCON  0x08
#define CR_CLOSE   0x10
#define CR_SEND    0x20
#define CR_RECV    0x40

#define IR_TIMEOUT 0x08

#define SR_CLOSED      0x00
#define SR_INIT        0x13
#define SR_ESTABLISHED 0x17
#define SR_CLOSE_WAIT  0x1C
#define SR_UDP         0x22

#define MR_TCP     0x01
#define MR_UDP     0x02
#define MR_DNS     0x08

static volatile u8 *w_mode, *w_hi, *w_lo, *w_data;

/* CONTIKI.CFG */
static struct {
  u8  ip[4], mask[4], gateway[4], dns[4];
  u16 slot;
  char driver[13];
} cfg;

static const u8 mac[6] = { 0x00, 0x08, 0xDC, 0x11, 0x11, 0x11 };

static u8   track[TRACK_LEN];
static u8   check[BLOCK_LEN];
static char head[1024];           /* HTTP request, then the reply's header */
static char host[64];
static char url[256];
static char *path;
static u16  port;
static u8   addr[4];
static u8   offload;              /* the card looks names up by itself */
static u16  seed;
static char numbuf[12];

/* The two halves of each ProDOS block among the sectors of a DOS order
   track, one hex digit pair per block. */
static const u8 sectors[8] = { 0x0E, 0xDC, 0xBA, 0x98, 0x76, 0x54, 0x32, 0x1F };

static void nl(void)
{
  cputs("\r\n");
}

static void say(const char *s)
{
  cputs(s);
  nl();
}

static void num(unsigned long n)
{
  cputs(ultoa(n, numbuf, 10));
}

/* The text windows of conio don't scroll: start afresh for each step. */
static void title(void)
{
  clrscr();
  revers(1);
  cputs(" WGET ");
  revers(0);
  say("  download to disk\r\n");
  if (*url) {
    say(url);
    nl();
  }
}

static u8 key(void)
{
  while (!kbhit()) {
    ++seed;
  }
  return cgetc() & 0x7F;
}

static u8 escape(void)
{
  ++seed;
  return kbhit() && (cgetc() & 0x7F) == KEY_ESC;
}

static void at(u16 reg)
{
  *w_hi = reg >> 8;
  *w_lo = (u8)reg;
}

static u8 get(u16 reg)
{
  at(reg);
  return *w_data;
}

static void set(u16 reg, u8 val)
{
  at(reg);
  *w_data = val;
}

static u16 get2(u16 reg)
{
  u8 hi;
  at(reg);
  hi = *w_data;
  return ((u16)hi << 8) | *w_data;
}

static void set2(u16 reg, u16 val)
{
  at(reg);
  *w_data = val >> 8;
  *w_data = (u8)val;
}

static void setn(u16 reg, const u8 *p, u8 n)
{
  at(reg);
  while (n) {
    *w_data = *p++;
    --n;
  }
}

/* The size registers change while they are read: read until two agree. */
static u16 stable(u16 reg)
{
  u16 a, b;
  b = get2(reg);
  do {
    a = b;
    b = get2(reg);
  } while (a != b);
  return a;
}

static void command(u8 cmd)
{
  set(S_CR, cmd);
  while (get(S_CR)) ;
}

static void copy_in(u8 *to, u16 n)
{
  register volatile u8 *d = w_data;
  register u8 *p = to;
  register u16 i = n;
  while (i) {
    *p = *d;
    ++p;
    --i;
  }
}

static void copy_out(const u8 *from, u16 n)
{
  register volatile u8 *d = w_data;
  register const u8 *p = from;
  register u16 i = n;
  while (i) {
    *d = *p;
    ++p;
    --i;
  }
}

/* Take up to max bytes that have arrived. Returns how many. */
static u16 receive(u8 *to, u16 max)
{
  u16 n = stable(S_RX_RSR);
  u16 rd, off, part;

  if (n > max) {
    n = max;
  }
  if (!n) {
    return 0;
  }
  rd = get2(S_RX_RD);
  off = rd & BUF_MASK;
  part = BUF_LEN - off;
  if (part > n) {
    part = n;
  }
  at(RX_BASE + off);
  copy_in(to, part);
  if (part < n) {
    at(RX_BASE);
    copy_in(to + part, n - part);
  }
  set2(S_RX_RD, rd + n);
  command(CR_RECV);
  return n;
}

/* Everything sent here is far smaller than the 8 KB buffer. */
static void transmit(const u8 *from, u16 n)
{
  u16 wr, off, part;

  while (stable(S_TX_FSR) < n) ;
  wr = get2(S_TX_WR);
  off = wr & BUF_MASK;
  part = BUF_LEN - off;
  if (part > n) {
    part = n;
  }
  at(TX_BASE + off);
  copy_out(from, part);
  if (part < n) {
    at(TX_BASE);
    copy_out(from + part, n - part);
  }
  set2(S_TX_WR, wr + n);
  command(CR_SEND);
}

static u8 open_socket(u8 mode, u8 status)
{
  command(CR_CLOSE);
  set(S_IR, 0xFF);
  set(S_MR, mode);
  set2(S_PORT, 0xC000 | (seed & 0x3FFF));
  ++seed;
  command(CR_OPEN);
  return get(S_SR) == status;
}

static u8 card_init(void)
{
  int  f;
  u8  *io;

  f = open("CONTIKI.CFG", O_RDONLY);
  if (f < 0) {
    say("CONTIKI.CFG not found.");
    return 0;
  }
  read(f, &cfg, sizeof(cfg));
  close(f);
  if (strnicmp(cfg.driver, "w5100", 5) || cfg.slot < 1 || cfg.slot > 7) {
    say("This needs an Uthernet II card\r\n(see CONTIKI.CFG).");
    return 0;
  }
  io = (u8 *)0xC084 + ((u8)cfg.slot << 4);
  w_mode = io;
  w_hi   = io + 1;
  w_lo   = io + 2;
  w_data = io + 3;

  *w_mode = 0x80;                 /* reset */
  for (f = 0; f < 1000 && (*w_mode & 0x80); ++f) ;
  *w_mode = 0x03;                 /* indirect, auto-increment */
  if (*w_mode != 0x03) {
    cputs("No Uthernet II in slot ");
    num(cfg.slot);
    nl();
    return 0;
  }
  /* 0x28 on the real chip, 0 on cards that also do the DNS lookup */
  offload = get(R_PTIMER) == 0;

  setn(R_GATEWAY, cfg.gateway, 4);
  setn(R_MASK, cfg.mask, 4);
  setn(R_MAC, mac, 6);
  setn(R_IP, cfg.ip, 4);
  set(R_RMSR, 0x03);
  set(R_TMSR, 0x03);
  return 1;
}

/* ------------------------------------------------------------- names */

/* "1.2.3.4" */
static u8 parse_ip(const char *s)
{
  u8  i, digits;
  u16 v;

  for (i = 0; i < 4; ++i) {
    v = 0;
    digits = 0;
    while (isdigit(*s)) {
      v = v * 10 + (*s++ - '0');
      if (++digits > 3) {
        return 0;
      }
    }
    if (!digits || v > 255 || *s != (i < 3 ? '.' : '\0')) {
      return 0;
    }
    ++s;
    addr[i] = (u8)v;
  }
  return 1;
}

/* Skip a name in a DNS reply. */
static u16 skip_name(u16 p, u16 n)
{
  while (p < n) {
    if (track[p] >= 0xC0) {
      return p + 2;
    }
    if (!track[p]) {
      return p + 1;
    }
    p += track[p] + 1;
  }
  return n;
}

static u8 dns_answer(u16 n, u8 id)
{
  u16 p, len;
  u8  answers;

  /* 8 bytes from the W5100: address, port, length */
  if (n < 8 + 12 || track[8] != 0x65 || track[9] != id ||
      !(track[10] & 0x80) || (track[11] & 0x0F)) {
    return 0;
  }
  answers = track[8 + 7];
  p = skip_name(8 + 12, n) + 4;
  while (answers && p < n) {
    p = skip_name(p, n);
    if (p + 10 > n) {
      break;
    }
    len = ((u16)track[p + 8] << 8) | track[p + 9];
    if (track[p + 1] == 1 && len == 4 && p + 14 <= n) {
      memcpy(addr, track + p + 10, 4);
      return 1;
    }
    p += 10 + len;
    --answers;
  }
  return 0;
}

static u8 lookup(void)
{
  u8  try, id, *q, *len;
  u16 n, wait;
  const char *s;

  for (try = 0; try < 4; ++try) {
    if (!open_socket(MR_UDP, SR_UDP)) {
      return 0;
    }
    id = (u8)seed;
    memset(track, 0, 12);
    track[0] = 0x65;
    track[1] = id;
    track[2] = 1;                 /* recursion wanted */
    track[5] = 1;                 /* one question */
    q = track + 12;
    s = host;
    do {
      len = q++;
      while (*s && *s != '.') {
        *q++ = *s++;
      }
      *len = (u8)(q - len - 1);
    } while (*s++);
    *q++ = 0;
    *q++ = 0; *q++ = 1;           /* A */
    *q++ = 0; *q++ = 1;           /* IN */

    setn(S_DIPR, cfg.dns, 4);
    set2(S_DPORT, 53);
    transmit(track, q - track);

    for (wait = 0; wait < 6000; ++wait) {
      if (escape()) {
        return 0;
      }
      if (get(S_IR) & IR_TIMEOUT) {
        break;
      }
      if (stable(S_RX_RSR)) {
        n = receive(track, 1024);
        if (dns_answer(n, id)) {
          command(CR_CLOSE);
          return 1;
        }
        break;
      }
    }
  }
  return 0;
}

/* -------------------------------------------------------------- HTTP */

/* http://host[:port]/path */
static u8 parse_url(void)
{
  char *p = url;
  u8 n = 0;

  if (!strnicmp(p, "http://", 7)) {
    p += 7;
  } else if (strstr(p, "://")) {
    say("Only http:// links can be downloaded.");
    return 0;
  }
  while (*p && *p != '/' && *p != ':' && *p != '?') {
    if (n == sizeof(host) - 1) {
      return 0;
    }
    host[n++] = *p++;
  }
  host[n] = '\0';
  port = 80;
  if (*p == ':') {
    port = atoi(++p);
    while (isdigit(*p)) {
      ++p;
    }
  }
  path = p;
  if ((p = strchr(path, '#')) != NULL) {
    *p = '\0';
  }
  return n && port;
}

static u8 open_link(void)
{
  u8 sr;
  u8 mode = MR_TCP;

  if (!parse_ip(host)) {
    if (offload) {
      mode = MR_TCP | MR_DNS;
      set(S_DNS, strlen(host));
      setn(S_DNS + 1, (u8 *)host, strlen(host));
    } else {
      cputs("Looking up ");
      say(host);
      if (!lookup()) {
        say("Name not found.");
        return 0;
      }
    }
  }
  cputs("Connecting to ");
  say(host);
  if (!open_socket(mode, SR_INIT)) {
    say("The network card doesn't answer.");
    return 0;
  }
  if (!(mode & MR_DNS)) {
    setn(S_DIPR, addr, 4);
  }
  set2(S_DPORT, port);
  command(CR_CONNECT);
  do {
    sr = get(S_SR);
    if (sr == SR_CLOSED || escape()) {
      say("No connection.");
      return 0;
    }
  } while (sr != SR_ESTABLISHED && sr != SR_CLOSE_WAIT);

  strcpy(head, "GET ");
  if (*path != '/') {
    strcat(head, "/");
  }
  strcat(head, path);
  strcat(head, " HTTP/1.0\r\nHost: ");
  strcat(head, host);
  if (port != 80) {
    strcat(head, ":");
    strcat(head, utoa(port, numbuf, 10));
  }
  strcat(head, "\r\nUser-Agent: Contiki-WGET/2.0\r\nConnection: close\r\n\r\n");
  transmit((u8 *)head, strlen(head));
  return 1;
}

/* Wait for bytes. Returns 0 once the server is done, or on ESC. */
static u16 wait_bytes(u8 *to, u16 max)
{
  u16 n;
  u8  sr;

  for (;;) {
    sr = get(S_SR);               /* before the size: no byte gets lost */
    n = receive(to, max);
    if (n || sr != SR_ESTABLISHED) {
      return n;
    }
    if (escape()) {
      return 0;
    }
  }
}

/* The header, byte by byte. *length is 0 if the server doesn't tell. */
static u8 read_header(unsigned long *length)
{
  u16 n = 0;
  u8  c;
  char *p;

  *length = 0;
  for (;;) {
    if (!wait_bytes(&c, 1)) {
      say("The server closed the connection.");
      return 0;
    }
    if (n < sizeof(head) - 1) {
      head[n++] = c;
    }
    head[n] = '\0';
    if (c != '\n') {
      continue;
    }
    /* one line is in: the first is the status, an empty one the end */
    if (n <= 2) {
      return 1;
    }
    if (!strncmp(head, "HTTP/", 5)) {
      p = strchr(head, ' ');
      if (!p || strncmp(p + 1, "200", 3)) {
        cputs("The server says:");
        head[38] = '\0';
        say(p ? p : head);
        return 0;
      }
    } else if (!strnicmp(head, "Content-Length:", 15)) {
      for (p = head + 15; *p == ' '; ++p) ;
      *length = strtoul(p, NULL, 10);
    }
    n = 0;
  }
}

/* ------------------------------------------------------------ floppy */

static void where(u8 device)
{
  cputs("slot ");
  num(device & 7);
  cputs(", drive ");
  num(device & 8 ? 2 : 1);
}

/* Ask for the drive. Returns INVALID_DEVICE to give up. */
static u8 choose_drive(void)
{
  u8  list[8];
  u8  n = 0, c, d;
  dhandle_t h;

  for (d = getfirstdevice(); d != INVALID_DEVICE; d = getnextdevice(d)) {
    h = dio_open(d);
    if (h) {
      if (dio_query_sectcount(h) == FLOPPY_BLKS && n < 8) {
        for (c = n++; c && list[c - 1] > d; --c) {
          list[c] = list[c - 1];
        }
        list[c] = d;
      }
      dio_close(h);
    }
  }
  if (!n) {
    say("No 5.25\" drive found.");
    return INVALID_DEVICE;
  }
  say("This is a floppy disk image.\r\nWrite it to the floppy in:\r\n");
  for (c = 0; c < n; ++c) {
    cputs("  ");
    num(c + 1);
    cputs(" - ");
    where(list[c]);
    nl();
  }
  say("\r\n  ESC - cancel\r\n");
  for (;;) {
    c = key();
    if (c == KEY_ESC) {
      return INVALID_DEVICE;
    }
    c -= '1';
    if (c < n) {
      return list[c];
    }
  }
}

static u8 confirm(u8 device, const char *own)
{
  static char name[FILENAME_MAX];
  u8 c;

  title();
  cputs("Put the floppy to write on into\r\n");
  where(device);
  say("\r\nand press RETURN.\r\n");
  do {
    c = key();
    if (c == KEY_ESC) {
      return 0;
    }
  } while (c != KEY_RETURN);

  if (getdevicedir(device, name, sizeof(name))) {
    cputs("In the drive: ");
    say(name);
    if (!strcmp(name, own)) {
      say("CAREFUL: named like the disk you\r\nstarted from!");
    }
  } else {
    say("In the drive: no ProDOS disk");
  }
  revers(1);
  cputs("EVERYTHING ON IT WILL BE ERASED.");
  revers(0);
  cputs("\r\nGo on? (Y/N) ");
  do {
    c = toupper(key());
    if (c == 'N' || c == KEY_ESC) {
      say("N");
      return 0;
    }
  } while (c != 'Y');
  title();
  return 1;
}

static void disk_error(u8 e)
{
  switch (e) {
  case 0x2B:
    say("The floppy is write protected.");
    break;
  case 0x27:
    say("Can't write. Is the floppy formatted?");
    break;
  case 0x28:
  case 0x2F:
    say("No floppy in the drive.");
    break;
  default:
    cputs("Disk error ");
    num(e);
    nl();
  }
}

/* Write the 8 blocks of a track and read them back. */
static u8 write_track(dhandle_t h, u8 t, u8 dos)
{
  u8 b, try, e;
  u16 block = (u16)t << 3;
  static u8 out[TRACK_LEN];
  u8 *p;

  if (dos) {
    p = out;
    for (b = 0; b < 8; ++b) {
      memcpy(p, track + ((u16)(sectors[b] >> 4) << 8), 256);
      p += 256;
      memcpy(p, track + ((u16)(sectors[b] & 15) << 8), 256);
      p += 256;
    }
  } else {
    memcpy(out, track, TRACK_LEN);
  }
  for (try = 0; try < RETRIES; ++try) {
    e = 0;
    for (b = 0; b < 8 && !e; ++b) {
      e = dio_write(h, block + b, out + ((u16)b << 9));
    }
    if (e == 0x2B || e == 0x28 || e == 0x2F) {
      break;
    }
    for (b = 0; b < 8 && !e; ++b) {
      e = dio_read(h, block + b, check);
      if (!e && memcmp(check, out + ((u16)b << 9), BLOCK_LEN)) {
        e = 0x27;
      }
    }
    if (!e) {
      return 1;
    }
  }
  nl();
  disk_error(e);
  return 0;
}

/* A .dsk holds the sectors in DOS order, a .po in ProDOS order. Some .dsk
   files are in ProDOS order too: then the volume directory is at block 2. */
static u8 dos_order(const char *ext)
{
  static const u8 dir[4] = { 0, 0, 3, 0 };

  if (!stricmp(ext, ".po")) {
    return 0;
  }
  return stricmp(ext, ".dsk") || memcmp(track + 0x400, dir, 4) ||
         (track[0x404] & 0xF0) != 0xF0;
}

static u8 image_to_floppy(const char *ext, const char *own)
{
  dhandle_t h;
  unsigned long length;
  u16 n, got;
  u8  device, t, dos, ok = 0, y;

  device = choose_drive();
  if (device == INVALID_DEVICE || !confirm(device, own)) {
    say("Nothing was written.");
    return 0;
  }
  if (!open_link() || !read_header(&length)) {
    say("Nothing was written.");
    return 0;
  }
  if (length && length != IMAGE_LEN) {
    cputs("Not a 140 KB floppy image: ");
    num(length);
    say(" bytes.\r\nNothing was written.");
    return 0;
  }
  h = dio_open(device);
  if (!h) {
    say("Can't use the drive.");
    return 0;
  }
  y = wherey();
  for (t = 0; t < TRACKS; ++t) {
    gotoxy(0, y);
    cputs("Track ");
    num(t + 1);
    cputs(" of 35");
    for (n = 0; n < TRACK_LEN; n += got) {
      got = wait_bytes(track + n, TRACK_LEN - n);
      if (!got) {
        say("\r\nThe download broke off.");
        goto out;
      }
    }
    if (!t) {
      dos = dos_order(ext);
    }
    if (!write_track(h, t, dos)) {
      goto out;
    }
  }
  ok = 1;
  say("\r\n\r\nDone. The floppy is ready.");
out:
  dio_close(h);
  if (!ok) {
    say(t ? "The floppy is NOT usable." : "Nothing usable was written.");
  }
  return ok;
}

/* -------------------------------------------------------------- file */

/* Edit a line that may be filled in already. Returns 0 on ESC. */
static u8 input(char *s, u8 max)
{
  u8 n = strlen(s);
  u8 c;

  cputs(s);
  cursor(1);
  for (;;) {
    c = key();
    if (c == KEY_ESC || c == KEY_RETURN) {
      break;
    }
    if (c == KEY_LEFT || c == KEY_DEL) {
      if (n) {
        s[--n] = '\0';
        if (wherex()) {
          gotox(wherex() - 1);
          cputc(' ');
          gotox(wherex() - 1);
        } else {
          gotoxy(39, wherey() - 1);
          cputc(' ');
          gotoxy(39, wherey() - 1);
        }
      }
    } else if (c > ' ' && n < max) {
      s[n++] = c;
      s[n] = '\0';
      cputc(c);
    }
  }
  cursor(0);
  nl();
  return c == KEY_RETURN && n;
}

static u8 link_to_file(const char *name)
{
  static char out[65];
  unsigned long length, total = 0;
  int  f;
  u16  n, got;
  u8   c, i = 0, y;

  /* a ProDOS name: letters, digits, dots, 15 at most, a letter first */
  while (*name && *name != '?' && i < 15) {
    c = toupper(*name++);
    if (isalpha(c) || (i && (isdigit(c) || c == '.'))) {
      out[i++] = c;
    } else if (i) {
      out[i++] = '.';
    }
  }
  out[i] = '\0';

  say("Save as (NAME or /DISK/NAME):");
  if (!input(out, sizeof(out) - 1)) {
    say("Nothing was saved.");
    return 0;
  }
  f = open(out, O_RDONLY);
  if (f >= 0) {
    close(f);
    cputs("It exists. Replace it? (Y/N) ");
    c = toupper(key());
    cputc(c == 'Y' ? 'Y' : 'N');
    nl();
    if (c != 'Y') {
      say("Nothing was saved.");
      return 0;
    }
  }
  if (!open_link() || !read_header(&length)) {
    say("Nothing was saved.");
    return 0;
  }
  name = strrchr(out, '.');
  _filetype = name && !stricmp(name, ".txt") ? PRODOS_T_TXT : PRODOS_T_BIN;
  _auxtype = 0;
  f = open(out, O_WRONLY | O_CREAT | O_TRUNC);
  if (f < 0) {
    cputs("Can't create the file: ");
    say(strerror(errno));
    return 0;
  }
  y = wherey();
  for (;;) {
    /* fill the buffer first, the drive is slow */
    for (n = 0; n < TRACK_LEN; n += got) {
      got = wait_bytes(track + n, TRACK_LEN - n);
      if (!got) {
        break;
      }
    }
    if (n && write(f, track, n) != n) {
      say("\r\nCan't write. Is the disk full?");
      goto bad;
    }
    total += n;
    gotoxy(0, y);
    num(total);
    cputs(" bytes");
    if (n < TRACK_LEN) {
      break;
    }
  }
  if (length && total != length) {
    say("\r\nThe download broke off.");
    goto bad;
  }
  if (close(f)) {
    say("\r\nCan't write. Is the disk full?");
    unlink(out);
    return 0;
  }
  say("\r\n\r\nDone. The file is saved.");
  return 1;
bad:
  close(f);
  unlink(out);
  say("The file was removed.");
  return 0;
}

/* -------------------------------------------------------------- main */

int main(int argc, char *argv[])
{
  static char own[FILENAME_MAX];
  const char *name, *ext;
  char *end;
  char tail[5];
  u8 n;

  videomode(VIDEOMODE_40COL);
  if (argc > 1) {
    strncpy(url, argv[1], sizeof(url) - 1);
  } else {
    title();
    say("Link:");
    if (!input(url, 200)) {
      return EXIT_FAILURE;
    }
  }
  title();

  n = getcurrentdevice();
  if (n == INVALID_DEVICE || !getdevicedir(n, own, sizeof(own))) {
    own[0] = '\0';
  }

  if (card_init()) {
    if (!parse_url()) {
      say("This link can't be used.");
    } else {
      /* the name without a ?query */
      end = strchr(path, '?');
      n = end ? end - path : strlen(path);
      name = path + n;
      while (name > path && name[-1] != '/') {
        --name;
      }
      ext = path + n;
      while (ext > name && *ext != '.') {
        --ext;
      }
      tail[0] = '\0';
      strncat(tail, ext, path + n - ext < 4 ? path + n - ext : 4);
      if (path + n - ext <= 4 && (!stricmp(tail, ".dsk") ||
          !stricmp(tail, ".do") || !stricmp(tail, ".po"))) {
        image_to_floppy(tail, own);
      } else {
        link_to_file(name);
      }
      command(CR_DISCON);
      command(CR_CLOSE);
    }
  }

  say("\r\nRETURN - back to the web browser\r\n         (put its disk in first)\r\nESC    - quit");
  for (;;) {
    n = key();
    if (n == KEY_ESC) {
      return EXIT_SUCCESS;
    }
    if (n == KEY_RETURN) {
      exec("WEBBROWS.SYSTEM", NULL);
      say("The browser isn't on this disk.");
    }
  }
}
