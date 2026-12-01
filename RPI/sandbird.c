/**
 * Copyright (c) 2016 rxi
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the MIT license. See LICENSE for details.
 */


#ifndef _POSIX_C_SOURCE
  #define _POSIX_C_SOURCE 200809L
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include <errno.h>
#include <ctype.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/types.h>
#include <sys/time.h>
#include <unistd.h>

#include "sandbird.h"
#include "KPutil.h"
#include <orbis/Net.h>

#define INVALID_SOCKET -1
#define MAX_CONNECTIONS 32
#define MAX_HEADER_SIZE 16384

enum {
  STATE_RECEIVING_HEADER,
  STATE_RECEIVING_REQUEST,
  STATE_SENDING_STATUS,
  STATE_SENDING_HEADER,
  STATE_SENDING_DATA,
  STATE_SENDING_FILE,
  STATE_CLOSING
};


/*===========================================================================
 * Utility
 *===========================================================================*/

static int set_socket_blocking(sb_Socket sockfd, bool flag) {
  int flags;
  int ret;
  flags = fcntl(sockfd, F_GETFL);
  if (flags < 0) {
    return SB_EFAILURE;
  }
  flags &= ~O_NONBLOCK;
  if (!flag) {
    flags |= O_NONBLOCK;
  }
  ret = fcntl(sockfd, F_SETFL, flags);
  if (ret < 0) {
    return SB_EFAILURE;
  }
  return SB_ESUCCESS;
}


static int get_socket_address(sb_Socket sockfd, char *dst) {
  int err;
  union { struct sockaddr sa;
          struct sockaddr_storage sas;
          struct sockaddr_in sai;
  } addr;
  socklen_t sz = sizeof(addr);
  err = getpeername(sockfd, &addr.sa, &sz);
  if (err == -1) {
    *dst = '\0';
    return SB_EFAILURE;
  }
  inet_ntop(AF_INET, &addr.sai.sin_addr, dst, INET_ADDRSTRLEN);
  return SB_ESUCCESS;
}


static unsigned str_to_uint(const char *str) {
  unsigned n;
  if (!str || sscanf(str, "%u", &n) != 1) return 0;
  return n;
}


static int hex_to_int(int chr) {
  return isdigit(chr) ? (chr - '0') : (tolower(chr) - 'a' + 10);
}


static int url_decode(char *dst, const char *src, size_t len) {
  if (!dst || !len) return SB_ETRUNCATED;
  len--;
  while (*src && !strchr("?& \t\r\n", *src) && len) {
    if (src[0] == '%') {
      if (!src[1] || !src[2] || !isxdigit((unsigned char)src[1]) ||
          !isxdigit((unsigned char)src[2]) || (src[1] == '0' && src[2] == '0')) {
        *dst = '\0';
        return SB_EFAILURE;
      }
      *dst = (hex_to_int(src[1]) << 4) | hex_to_int(src[2]);
      src += 2;
    } else if (*src == '+') {
      *dst = ' ';
    } else {
      *dst = *src;
    }
    dst++, src++, len--;
  }
  *dst = '\0';
  return (*src && !strchr("?& \t\r\n", *src)) ? SB_ETRUNCATED : SB_ESUCCESS;
}


static int mem_equal(const void *a, const void *b, size_t len) {
  const char *p = a, *q = b;
  while (len) {
    if (*p != *q) return 0;
    p++, q++, len--;
  }
  return 1;
}


static int mem_case_equal(const void *a, const void *b, size_t len) {
  const char *p = a, *q = b;
  while (len) {
    if (tolower((unsigned char)*p) != tolower((unsigned char)*q)) return 0;
    p++, q++, len--;
  }
  return 1;
}


static const char *find_header_value(const char *str, const char *field) {
  size_t len = strlen(field);
  while (*str && strncmp(str, "\r\n", 2) != 0) {
    const char *end = strstr(str, "\r\n");
    if (!end) return NULL;
    if ((size_t)(end - str) > len && mem_case_equal(str, field, len) && str[len] == ':') {
      str += len + 1;
      return str + strspn(str, " \t");
    }
    str = end + 2;
  }
  return NULL;
}


static const char *find_var_value(const char *str, const char *name) {
  size_t len = strlen(name);
  for (;;) {
    if (strncmp(str, name, len) == 0 && str[len] == '=') {
      return str + len + 1;
    }
    str += strcspn(str, "& \t\r\n");
    if (*str != '&') break;
    str++;
  }
  return NULL;
}


const char *sb_error_str(int code) {
  switch (code) {
    case SB_ESUCCESS    : return "success";
    case SB_EFAILURE    : return "failure";
    case SB_EOUTOFMEM   : return "out of memory";
    case SB_ETRUNCATED  : return "result truncated";
    case SB_EBADSTATE   : return "bad stream state for this operation";
    case SB_EBADRESULT  : return "bad result code from event handler";
    case SB_ECANTOPEN   : return "cannot open file";
    case SB_ENOTFOUND   : return "not found";
    default             : return "unknown";
  }
}


/*===========================================================================
 * Buffer
 *===========================================================================*/

static void sb_buffer_init(sb_Buffer *buf) {
  memset(buf, 0, sizeof(*buf));
}


static void sb_buffer_deinit(sb_Buffer *buf) {
  free(buf->s);
}


static void sb_buffer_shift(sb_Buffer *buf, size_t n) {
  buf->len -= n;
  memmove(buf->s, buf->s + n, buf->len);
}


static int sb_buffer_reserve(sb_Buffer *buf, size_t n) {
  void *p;
  if (buf->cap >= n) return SB_ESUCCESS;
  p = realloc(buf->s, n);
  if (!p) return SB_EOUTOFMEM;
  buf->s = p;
  buf->cap = n;
  return SB_ESUCCESS;
}


static int sb_buffer_push_char(sb_Buffer *buf, char chr) {
  if (buf->len == buf->cap) {
    int err = sb_buffer_reserve(buf, (buf->cap << 1) | (!buf->cap));
    if (err) return err;
  }
  buf->s[buf->len++] = chr;
  return SB_ESUCCESS;
}


static int sb_buffer_push_str(sb_Buffer *buf, const char *p, size_t len) {
  int err;
  size_t orig_len = buf->len;
  while (len) {
    err = sb_buffer_push_char(buf, *p);
    if (err) {
      buf->len = orig_len;
      return err;
    }
    p++, len--;
  }
  return SB_ESUCCESS;
}


static int sb_buffer_vwritef(sb_Buffer *buf, const char *fmt, va_list args) {
  va_list copy;
  int length, err;
  va_copy(copy, args);
  length = vsnprintf(NULL, 0, fmt, copy);
  va_end(copy);
  if (length < 0 || (size_t)length >= SIZE_MAX - buf->len) return SB_EFAILURE;
  err = sb_buffer_reserve(buf, buf->len + (size_t)length + 1);
  if (err) return err;
  va_copy(copy, args);
  int written = vsnprintf(buf->s + buf->len, (size_t)length + 1, fmt, copy);
  va_end(copy);
  if (written != length) return SB_EFAILURE;
  buf->len += (size_t)length;
  return SB_ESUCCESS;
}

static int sb_buffer_writef(sb_Buffer *buf, const char *fmt, ...) {
  int err;
  va_list args;
  va_start(args, fmt);
  err = sb_buffer_vwritef(buf, fmt, args);
  va_end(args);
  return err;
}


static int sb_buffer_null_terminate(sb_Buffer *buf) {
  int err = sb_buffer_push_char(buf, '\0');
  if (err) return err;
  buf->len--;
  return SB_ESUCCESS;
}


/*===========================================================================
 * Stream
 *===========================================================================*/

static sb_Stream *sb_stream_new(sb_Server *srv, sb_Socket sockfd) {
  sb_Stream *st = malloc( sizeof(*st) );
  struct timeval timeout;
  if (!st) return NULL;
  memset(st, 0, sizeof(*st));
  sb_buffer_init(&st->recv_buf);
  sb_buffer_init(&st->send_buf);
  st->sockfd = sockfd;
  st->send_fd = -1;
  st->server = srv;
  st->init_time = time(NULL);
  st->last_activity = st->init_time;
  timeout.tv_sec = srv->timeout / 1000;
  timeout.tv_usec = (srv->timeout % 1000) * 1000;
  if (set_socket_blocking(sockfd, true) != SB_ESUCCESS ||
      setsockopt(sockfd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) < 0 ||
      setsockopt(sockfd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)) < 0) {
    free(st);
    return NULL;
  }
#ifdef SO_NOSIGPIPE
  int no_sigpipe = 1;
  if (setsockopt(sockfd, SOL_SOCKET, SO_NOSIGPIPE, &no_sigpipe, sizeof(no_sigpipe)) < 0) {
    free(st);
    return NULL;
  }
#endif
  get_socket_address(sockfd, st->address);
  return st;
}


static void sb_stream_close(sb_Stream *st) {
  st->state = STATE_CLOSING;
}


static int sb_stream_emit(sb_Stream *st, sb_Event *e) {
  int res;
  e->stream = st;
  e->udata = st->server->udata;
  e->server = st->server;
  e->address = st->address;
  res = e->server->handler(e);
  if (res < 0) return res;
  switch (res) {
    case SB_RES_CLOSE : sb_stream_close(st); /* Fall through */
    case SB_RES_OK    : return SB_ESUCCESS;
    default           : return SB_EBADRESULT;
  }
}


static void sb_stream_link(sb_Stream *st) {
  sb_Server *srv = st->server;
  struct sb_Stream *st2;

  /* Push stream to list */
  pthread_mutex_lock(&srv->stream_mtx);
  srv->active_streams++;
  if (srv->streams) {
    st2 = srv->streams;
    while (st2->next) {
      st2 = st2->next;
    }
    st2->next = st;
    st->prev = st2;
  } else {
    srv->streams = st;
  }
  pthread_mutex_unlock(&srv->stream_mtx);
}


static void sb_stream_unlink(sb_Stream *st) {
  sb_Server *srv = st->server;

  /* Pop stream from list */
  pthread_mutex_lock(&srv->stream_mtx);
  if (st->next) {
    st->next->prev = st->prev;
  }
  if (st->prev) {
    st->prev->next = st->next;
  }
  if (srv->streams == st) {
    srv->streams = st->next;
  }
  pthread_mutex_unlock(&srv->stream_mtx);
}


static void sb_stream_destroy(sb_Stream *st) {
  sb_Event e;

  /* Emit close event */
  memset(&e, 0, sizeof(e));
  e.type = SB_EV_CLOSE;
  sb_stream_emit(st, &e);

  /* Clean up */
  close(st->sockfd);
  if (st->send_fd >= 0) {
    close(st->send_fd);
  }
  sb_buffer_deinit(&st->recv_buf);
  sb_buffer_deinit(&st->send_buf);
  free(st);
}

static void sb_stream_release(sb_Stream *st) {
  sb_Server *srv = st->server;
  sb_stream_unlink(st);
  sb_stream_destroy(st);
  /* Keep the server alive until the close callback and all cleanup finish. */
  pthread_mutex_lock(&srv->stream_mtx);
  srv->active_streams--;
  pthread_cond_broadcast(&srv->streams_closed);
  pthread_mutex_unlock(&srv->stream_mtx);
}


static int sb_stream_recv(sb_Stream *st) {
  for (;;) {
    char buf[4096];
    int err, i, sz;

    if (st->server->max_lifetime &&
        difftime(time(NULL), st->init_time) * 1000 >= st->server->max_lifetime) {
      sb_stream_close(st);
      return SB_ESUCCESS;
    }

    /* Receive data */
    sz = recv(st->sockfd, buf, sizeof(buf) - 1, 0);
    if (sz <= 0) {
      if (sz < 0 && errno == EINTR) continue;
      /* Blocking socket: EAGAIN/EWOULDBLOCK here means the timeout expired. */
      sb_stream_close(st);
      return SB_ESUCCESS;
    }

    /* Update last_activity */
    st->last_activity = time(NULL);

    /* Write to recv_buf */
    for (i = 0; i < sz; i++) {
      if ((st->server->max_request_size && st->recv_buf.len >= st->server->max_request_size) ||
          (st->state == STATE_RECEIVING_HEADER && st->recv_buf.len >= MAX_HEADER_SIZE) ||
          buf[i] == '\0') {
        sb_stream_close(st);
        return SB_EFAILURE;
      }
      err = sb_buffer_push_char(&st->recv_buf, buf[i]);
      if (err) {
close_stream:
        sb_stream_close(st);
        return err;
      }

      /* Have we received the whole header? */
      if (
        st->state == STATE_RECEIVING_HEADER &&
        st->recv_buf.len >= 4 &&
        mem_equal(st->recv_buf.s + st->recv_buf.len - 4, "\r\n\r\n", 4)
      ) {
        const char *s;
        /* Update stream's current state */
        st->state = STATE_RECEIVING_REQUEST;
        /* Assure recv_buf is null-terminated */
        err = sb_buffer_null_terminate(&st->recv_buf);
        if (err) goto close_stream;
        /* If the header contains the Content-Length field we set the
         * expected_recv_len and continue writing to the recv_buf, otherwise we
         * assume the request is complete */
        s = find_header_value(st->recv_buf.s, "Content-Length");
        /* This server accepts fixed-length JSON bodies, not chunked uploads. */
        if (find_header_value(st->recv_buf.s, "Transfer-Encoding")) {
          err = SB_EFAILURE;
          goto close_stream;
        }
        if (s) {
          char *end;
          unsigned long long length;
          errno = 0;
          length = strtoull(s, &end, 10);
          while (*end == ' ' || *end == '\t') end++;
          if (!isdigit((unsigned char)*s) || errno == ERANGE || strncmp(end, "\r\n", 2) != 0 ||
              length > SIZE_MAX - st->recv_buf.len ||
              (st->server->max_request_size && length > st->server->max_request_size - st->recv_buf.len)) {
            err = SB_EFAILURE;
            goto close_stream;
          }
          st->expected_recv_len = st->recv_buf.len + (size_t)length;
          st->data_idx = st->recv_buf.len;
        } else {
          goto handle_request;
        }
      }

      /* Have we received all the data we're expecting? */
      if (st->expected_recv_len == st->recv_buf.len) {
        /* Handle request */
        sb_Event e;
        int n, path_idx;
        char method[16], path[512], ver[16];
handle_request:
        st->state = STATE_SENDING_STATUS;
        /* Assure recv_buf string is NULL-terminated */
        err = sb_buffer_null_terminate(&st->recv_buf);
        if (err) return err;
        /* Get method, path, version */
        n = sscanf(st->recv_buf.s, "%15s %n%*s %15s", method, &path_idx, ver);
        /* Is request line invalid? */
        if (n != 2 || (strcmp(ver, "HTTP/1.0") != 0 && strcmp(ver, "HTTP/1.1") != 0)) {
          sb_stream_close(st);
          return SB_ESUCCESS;
        }
        /* Build and emit `request` event */
        err = url_decode(path, st->recv_buf.s + path_idx, sizeof(path));
        if (err) goto close_stream;
        memset(&e, 0, sizeof(e));
        e.type = SB_EV_REQUEST;
        e.method = method;
        e.path = path;
        err = sb_stream_emit(st, &e);
        if (err) goto close_stream;
        /* No more data needs to be received (nor should it exist) */
        return SB_ESUCCESS;
      }
    }
  }

  return SB_ESUCCESS;
}


static ssize_t sb_send_pending(sb_Stream *st) {
  int64_t deadline = 0;
#if defined(__FreeBSD__)
  /* OpenOrbis exposes Linux values for these flags, but send uses the
     FreeBSD kernel ABI. A canceled download must return EPIPE safely. */
  const int flags = 0x80 /* MSG_DONTWAIT */ | 0x20000 /* MSG_NOSIGNAL */;
#else
  int flags = MSG_DONTWAIT;
#ifdef MSG_NOSIGNAL
  flags |= MSG_NOSIGNAL;
#endif
#endif
  for (;;) {
    ssize_t sent = send(st->sockfd, st->send_buf.s, st->send_buf.len, flags);
    if (sent >= 0) return sent;
    if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) return -1;

    int wait_ms = -1;
    if (st->server->timeout) {
      struct timespec now;
      if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) return -1;
      int64_t now_ms = (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
      if (!deadline) deadline = now_ms + st->server->timeout;
      int64_t remaining = deadline - now_ms;
      if (remaining <= 0) return -1;
      wait_ms = remaining > INT_MAX ? INT_MAX : (int)remaining;
    }
    struct pollfd socket = { .fd = st->sockfd, .events = POLLOUT };
    int ready = poll(&socket, 1, wait_ms);
    if (ready < 0 && errno == EINTR) continue;
    if (ready <= 0 || !(socket.revents & POLLOUT) ||
        (socket.revents & (POLLERR | POLLHUP | POLLNVAL))) return -1;
  }
}


static int sb_stream_send(sb_Stream *st) {
  if (st->send_buf.len > 0) {
    ssize_t sz;
send_data:
    sz = sb_send_pending(st);
    if (sz <= 0) {
      sb_stream_close(st);
      return SB_ESUCCESS;
    }

    /* Remove sent bytes from buffer */
    sb_buffer_shift(&st->send_buf, sz);

    /* Update last_activity */
    st->last_activity = time(NULL);

  } else if (st->send_fd >= 0) {
    /* Read chunk, write to stream and continue sending */
    int err = sb_buffer_reserve(&st->send_buf, 8192);
    if (err) return err;
    size_t size = st->send_remaining < 8192 ? (size_t)st->send_remaining : 8192;
    ssize_t nread = size ? read(st->send_fd, st->send_buf.s, size) : 0;
    if (nread < 0) {
      if (errno == EINTR) return SB_ESUCCESS;
      sb_stream_close(st);
      return SB_EFAILURE;
    }
    st->send_buf.len = (size_t)nread;
    if (nread > 0) {
      st->send_remaining -= nread;
      goto send_data;
    }

    /* Reached end of file */
    close(st->send_fd);
    st->send_fd = -1;

  } else {
    /* No more data left -- disconnect */
    sb_stream_close(st);
  }

  return SB_ESUCCESS;
}


static int sb_stream_finalize_header(sb_Stream *st) {
  int err;
  if (st->state < STATE_SENDING_HEADER) {
    err = sb_send_status(st, 200, "OK");
    if (err) return err;
  }
  err = sb_buffer_push_str(&st->send_buf, "\r\n", 2);
  if (err) return err;
  st->state = STATE_SENDING_DATA;
  return SB_ESUCCESS;
}


int sb_send_status(sb_Stream *st, int code, const char *msg) {
  int err;
  if (st->state != STATE_SENDING_STATUS) {
    return SB_EBADSTATE;
  }
  err = sb_buffer_writef(&st->send_buf, "HTTP/1.1 %d %s\r\n", code, msg);
  if (err) return err;
  st->state = STATE_SENDING_HEADER;
  return SB_ESUCCESS;
}


int sb_send_header(sb_Stream *st, const char *field, const char *val) {
  int err;
  if (st->state > STATE_SENDING_HEADER) {
    return SB_EBADSTATE;
  }
  if (st->state < STATE_SENDING_HEADER) {
    err = sb_send_status(st, 200, "OK");
    if (err) return err;
  }
  err = sb_buffer_writef(&st->send_buf, "%s: %s\r\n", field, val);
  if (err) return err;
  return SB_ESUCCESS;
}


int sb_send_file_fd(sb_Stream *st, int fd, off_t offset, off_t length, bool headers_only) {
  char buf[32];
  if (st->state > STATE_SENDING_HEADER || offset < 0 || length < 0 ||
      (!headers_only && lseek(fd, offset, SEEK_SET) != offset)) {
    close(fd);
    return SB_EBADRESULT;
  }
  snprintf(buf, sizeof(buf), "%llu", (unsigned long long)length);
  int err = sb_send_header(st, "Content-Length", buf);
  if (!err) err = sb_stream_finalize_header(st);
  if (err || headers_only) {
    close(fd);
    return err;
  }
  st->send_fd = fd;
  st->send_remaining = length;
  st->state = STATE_SENDING_FILE;
  return SB_ESUCCESS;
}

int sb_send_file(sb_Stream *st, const char *filename) {
  if (st->state > STATE_SENDING_HEADER) return SB_EBADSTATE;
  int fd = open(filename, O_RDONLY);
  if (fd < 0) return SB_ECANTOPEN;

  struct stat stbuf;
  /* OpenOrbis stat may misread st_size. Use the size of the open file. */
  off_t length = fstat(fd, &stbuf) == 0 && S_ISREG(stbuf.st_mode)
               ? lseek(fd, 0, SEEK_END) : -1;
  return sb_send_file_fd(st, fd, 0, length, false);
}


int sb_write(sb_Stream *st, const void *data, size_t len) {
  if (st->state < STATE_SENDING_DATA) {
    int err = sb_stream_finalize_header(st);
    if (err) return err;
  }
  if (st->state != STATE_SENDING_DATA) return SB_EBADSTATE;
  return sb_buffer_push_str(&st->send_buf, data, len);
}


int sb_vwritef(sb_Stream *st, const char *fmt, va_list args) {
  if (st->state < STATE_SENDING_DATA) {
    int err = sb_stream_finalize_header(st);
    if (err) return err;
  }
  if (st->state != STATE_SENDING_DATA) return SB_EBADSTATE;
  return sb_buffer_vwritef(&st->send_buf, fmt, args);
}


int sb_writef(sb_Stream *st, const char *fmt, ...) {
  int err;
  va_list args;
  va_start(args, fmt);
  err = sb_vwritef(st, fmt, args);
  va_end(args);
  return err;
}


int sb_get_header(sb_Stream *st, const char *field, char *dst, size_t len) {
  size_t n;
  int res = SB_ESUCCESS;
  const char *s = find_header_value(st->recv_buf.s, field);
  if (!s) {
    *dst = '\0';
    return SB_ENOTFOUND;
  }
  n = strchr(s, '\r') - s;
  while (n > 1 && strchr(" \t", s[n-1])) n--; /* trim whitespace from end */
  if (n > len - 1) {
    n = len - 1;
    res = SB_ETRUNCATED;
  }
  memcpy(dst, s, n);
  dst[n] = '\0';
  return res;
}


int sb_get_var_ex(sb_Stream *st, const char *name, char *dst, size_t len, bool from_data_only) {
  const char *q, *s = NULL;

  if (!from_data_only) {
    /* Find beginning of query string */
    q = st->recv_buf.s + strcspn(st->recv_buf.s, "?\r");
    q = (*q == '?') ? (q + 1) : NULL;
  } else {
    q = NULL;
  }

  /* Try to get var from query string, then data string */
  if (q) s = find_var_value(q, name);
  if (!s && st->data_idx) {
    s = find_var_value(st->recv_buf.s + st->data_idx, name);
  }
  if (!s) {
    *dst = '\0';
    return SB_ENOTFOUND;
  }
  return url_decode(dst, s, len);
}


int sb_get_var(sb_Stream *st, const char *name, char *dst, size_t len) {
  return sb_get_var_ex(st, name, dst, len, false);
}



int sb_get_cookie(sb_Stream *st, const char *name, char *dst, size_t len) {
  size_t n;
  const char *s = st->recv_buf.s;
  int res = SB_ESUCCESS;
  size_t name_len = strlen(name);

  /* Get cookie header */
  s = find_header_value(st->recv_buf.s, "Cookie");
  if (!s) goto fail;

  /* Find var */
  while (*s) {
    s += strspn(s, " \t");
    /* Found var? find value, get len, copy value and return */
    if ( mem_case_equal(s, name, name_len) && strchr(" =", s[name_len]) ) {
      s += name_len;
      s += strspn(s, "= \t\r");
      n = strcspn(s, ";\r");
      if (n >= len - 1) {
        n = len - 1;
        res = SB_ETRUNCATED;
      }
      memcpy(dst, s, n);
      dst[n] = '\0';
      return res;
    }
    s += strcspn(s, ";\r");
    if (*s != ';') goto fail;
    s++;
  }

fail:
  *dst = '\0';
  return SB_ENOTFOUND;
}


#define P_ATCHK(x)      do { if (!(p = (x))) goto fail; } while (0)
#define P_AFTERL(x, l)  do {\
                          size_t len__ = (l);\
                          for (;; p++) {\
                            if (p == end - len__) goto fail;\
                            if (mem_equal(p, x, len__)) break;\
                          }\
                          p += len__;\
                        } while (0)
#define P_AFTER(s)      P_AFTERL(s, strlen(s))

const void *sb_get_multipart(sb_Stream *st, const char *name, size_t *len) {
  const char *boundary;
  size_t boundary_len;
  size_t name_len = strlen(name);
  const char *p = st->recv_buf.s;
  char *end = st->recv_buf.s + st->recv_buf.len;

  /* Get boundary string */
  P_ATCHK( find_header_value(p, "Content-Type") );
  P_AFTER( "boundary=" );
  boundary = p;
  P_AFTER( "\r\n" );
  boundary_len = p - boundary - 2;

next:
  /* Move to after first boundary, then to start of name */
  P_AFTERL( boundary, boundary_len );
  P_AFTER( "\r\n" );
  P_ATCHK( find_header_value(p, "Content-Disposition") );
  P_AFTER( "name=\"" );

  /* Does the name match what we were looking for? */
  if (mem_equal(p, name, name_len) && p[name_len] == '"') {
    const char *res;
    /* Move to start of data */
    P_AFTER( "\r\n\r\n" );
    res = p;
    /* Find boundary, set length and return result */
    P_AFTERL( boundary, boundary_len );
    *len = p - res - boundary_len - 4;
    return res;
  }

  /* Try the next part */
  goto next;

fail:
  *len = 0;
  return NULL;
}


time_t sb_stream_get_init_time(sb_Stream *st) {
  return st->init_time;
}


/*===========================================================================
 * Server
 *===========================================================================*/
sb_Server *sb_new_server(const sb_Options *opt) {
  sb_Server *srv;
  struct sockaddr_in in_addr;
  char *tmp_end;
  long port;
  int err, optval;

  if (!opt || !opt->handler || !opt->port) return NULL;
  /* Create server object */
  srv = malloc( sizeof(*srv) );
  if (!srv) {
	  KernelPrintOut("Failed to malloc memory");
	  goto fail;
  }
  memset(srv, 0, sizeof(*srv));
  srv->sockfd = INVALID_SOCKET;
  if (pthread_mutex_init(&srv->stream_mtx, NULL) != 0) {
    free(srv);
    return NULL;
  }
  if (pthread_cond_init(&srv->streams_closed, NULL) != 0) {
    pthread_mutex_destroy(&srv->stream_mtx);
    free(srv);
    return NULL;
  }
  srv->handler = opt->handler;
  srv->udata = opt->udata;
  srv->timeout = opt->timeout ? str_to_uint(opt->timeout) : 30000;
  srv->max_request_size = str_to_uint(opt->max_request_size);
  srv->max_lifetime = str_to_uint(opt->max_lifetime);

  memset(&in_addr, 0, sizeof(in_addr));
  in_addr.sin_family = AF_INET;
  if (opt->port == NULL) {
	  KernelPrintOut("Port is nukk");
	  goto fail;
  }
  errno = 0;
  port = strtol(opt->port, &tmp_end, 10);
  if (
    (tmp_end == opt->port) || *tmp_end != '\0' || (errno == ERANGE) ||
    !(port > 0 && port <= USHRT_MAX)
  ) {
    goto fail;
  }
  in_addr.sin_port = htons((uint16_t)port);
  
  if (opt->host != NULL) {
    if (inet_pton(in_addr.sin_family, opt->host, &in_addr.sin_addr.s_addr) != 1) {
		KernelPrintOut("inet_pton failed");
		goto fail;
    }
  } else {
    in_addr.sin_addr.s_addr = htonl(INADDR_ANY);
  }

  /* Init socket */
  srv->sockfd = sceNetSocket("RPI", in_addr.sin_family, SOCK_STREAM, IPPROTO_TCP);
  if (srv->sockfd < 0)
  {
      srv->sockfd = INVALID_SOCKET;
	  KernelPrintOut("sockfd = -1");
	  goto fail;
  }

  if (set_socket_blocking(srv->sockfd, false) != SB_ESUCCESS) goto fail;

  /* Set SO_REUSEADDR so that the socket can be immediately bound without
   * having to wait for any closed socket on the same port to timeout */
  optval = 1;
  err = sceNetSetsockopt(srv->sockfd, SOL_SOCKET, SO_REUSEADDR, &optval, sizeof(optval));
  if (err) goto fail;
  
  /* Bind and listen */
  err = sceNetBind(srv->sockfd, (const OrbisNetSockaddr*)&in_addr, sizeof(in_addr));
  if (err)
  {
	  KernelPrintOut("Failed to bind socket ret %d %s\n", err, strerror(errno));
	  goto fail;
  }
  err = listen(srv->sockfd, MAX_CONNECTIONS);
  if (err) {
	  KernelPrintOut("listen failed");
	  goto fail;
  }

  return srv;

fail:
  if (srv) sb_close_server(srv);
  return NULL;
}


void sb_suspend_listener(sb_Server* srv) {
  if (srv && srv->sockfd != INVALID_SOCKET) {
    close(srv->sockfd);
    srv->sockfd = INVALID_SOCKET;
  }
}

int sb_reopen_listener(sb_Server* srv, const char* host, const char* port) {
  if (!srv) return SB_EBADSTATE;
  sb_suspend_listener(srv);
  sb_Options options = { .host = host, .port = port, .handler = srv->handler };
  sb_Server* replacement = sb_new_server(&options);
  if (!replacement) return SB_EFAILURE;
  srv->sockfd = replacement->sockfd;
  replacement->sockfd = INVALID_SOCKET;
  sb_close_server(replacement);
  return SB_RES_OK;
}

void sb_close_server(sb_Server *srv) {
  sb_Stream *st;

  if (!srv) return;

  /* Stop accepting; caller must have stopped polling before closing. */
  if (srv->sockfd != INVALID_SOCKET) {
    close(srv->sockfd);
    srv->sockfd = INVALID_SOCKET;
  }

  /* Wake blocked socket I/O, then let each worker release its own stream.
     Never free streams or callback state out from under a running worker. */
  pthread_mutex_lock(&srv->stream_mtx);
  for (st = srv->streams; st; st = st->next) {
    shutdown(st->sockfd, SHUT_RDWR);
  }
  while (srv->active_streams) {
    pthread_cond_wait(&srv->streams_closed, &srv->stream_mtx);
  }
  pthread_mutex_unlock(&srv->stream_mtx);

  pthread_cond_destroy(&srv->streams_closed);
  pthread_mutex_destroy(&srv->stream_mtx);

  free(srv);
}


static void* conn_thread(void* arg) {
  struct sb_Stream *st = (struct sb_Stream *)arg;
  sb_Event e;
  int err;

  /* Do `connect` event */
  memset(&e, 0, sizeof(e));
  e.type = SB_EV_CONNECT;
  err = sb_stream_emit(st, &e);
  if (err) goto fail;

  /* Receive data */
  err = sb_stream_recv(st);
  if (err) goto fail;
  if (st->state == STATE_SENDING_STATUS || st->state == STATE_SENDING_HEADER) {
    err = sb_stream_finalize_header(st);
    if (err) goto fail;
  }

  while (st->state != STATE_CLOSING) {
    err = sb_stream_send(st);
    if (err) goto fail;
  }

fail:
  sb_stream_release(st);
  return NULL;
}


int sb_poll_server(sb_Server *srv) {
  struct sb_Stream *st = NULL;
  sb_Socket sockfd = INVALID_SOCKET;
  pthread_t thr;
  pthread_attr_t attr;
  int err;
  unsigned int accepted = 0;

  /* Get and store current time */
  srv->now = time(NULL);

  /* Accept connections */
  while (accepted++ < MAX_CONNECTIONS) {
    pthread_mutex_lock(&srv->stream_mtx);
    bool full = srv->active_streams >= MAX_CONNECTIONS;
    pthread_mutex_unlock(&srv->stream_mtx);
    if (full) return SB_RES_OK;

    sockfd = accept(srv->sockfd, NULL, NULL);
    if (sockfd < 0) {
      if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR || errno == ECONNABORTED)
        return SB_RES_OK;
      return (errno == EBADF || errno == EINVAL || errno == ENOTSOCK) ? SB_EBADSTATE : SB_EFAILURE;
    }
    /* Init new stream */
    st = sb_stream_new(srv, sockfd);
    if (!st) {
      err = SB_EOUTOFMEM;
      goto fail;
    }

    /* Link stream to list */
    sb_stream_link(st);

    /* Create processing thread. It is detached because nothing ever joins it:
       a joinable thread that has exited still holds its stack and control
       block, so every request would leak one for the lifetime of the process.
       A long install polls for progress thousands of times, and that leak is
       what eventually makes pthread_create fail and drops the connection. */
    err = pthread_attr_init(&attr);
    if (err) { err = SB_EFAILURE; goto fail; }
    err = pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (!err) err = pthread_create(&thr, &attr, &conn_thread, st);
    pthread_attr_destroy(&attr);
    if (err) { err = SB_EFAILURE; goto fail; }

    st = NULL;
    sockfd = INVALID_SOCKET;
  }

  return SB_RES_OK;

fail:
  if (st) {
    /* The stream owns the socket and its buffers, so destroying it releases
       both; leaving it linked-out but alive leaked everything but the fd. */
    sb_stream_release(st);
    sockfd = INVALID_SOCKET;
  }

  if (sockfd != INVALID_SOCKET) {
    shutdown(sockfd, SHUT_RDWR);
    close(sockfd);
  }
  return err;
}
