/*
 * common.h - stuff shared by ipc_server and ipc_client (lab 2.1):
 * protocol, logging, full send/recv, (de)serialization.
 */
#ifndef IPC_COMMON_H
#define IPC_COMMON_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

/* ---- protocol ---- */
/*
 * SOCK_STREAM has no message boundaries, one send() can arrive as several
 * recv()s and vice versa. So every message starts with a fixed 16 byte
 * header that holds the payload length: read 16 bytes, then exactly
 * `length` more. Both ends are on the same machine -> host byte order.
 */
#define IPC_MAGIC        0x424C534Fu /* "OSLB" in little endian */
#define IPC_VERSION      1
#define IPC_MAX_PAYLOAD  (1u << 20)  /* sanity limit for the length field */
#define IPC_MAX_NUMBERS  100000
#define IPC_MAX_TEXT     4096
#define IPC_DEFAULT_PATH "/tmp/oslab_ipc.sock"

enum msg_type {
    MSG_REQUEST  = 1,
    MSG_RESPONSE = 2,
    MSG_ERROR    = 3
};

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t type;
    uint32_t seq;     /* response echoes it */
    uint32_t length;  /* payload bytes */
} msg_header_t;       /* 16 bytes, no padding */

/* ---- logging ---- */

void log_init(const char *role, const char *ansi_color);
/* "HH:MM:SS.mmm [role pid=.. ppid=..] msg". One write() per line so
 * lines from different processes don't get mixed up. */
void tlog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
/* first bytes in hex */
void tlog_hex(const char *title, const void *data, size_t len);
/* argv, pid/ppid, uid/gid, cwd */
void log_startup(int argc, char **argv);
/* CLOCK_MONOTONIC */
uint64_t now_ns(void);

#define CLR_SERVER "\033[36m" /* cyan */
#define CLR_WORKER "\033[33m" /* yellow */
#define CLR_CLIENT "\033[32m" /* green */

/* ---- I/O ---- */

/* exactly len bytes. 0 ok, -1 error. read_full returns 1 if the peer
 * closed before the first byte. */
int write_full(int fd, const void *buf, size_t len);
int read_full(int fd, void *buf, size_t len);

/* recv_msg: 0 ok, 1 peer closed, -1 error. *payload is malloc'ed,
 * caller frees it. */
int send_msg(int fd, uint16_t type, uint32_t seq, const void *payload, uint32_t len);
int recv_msg(int fd, msg_header_t *hdr, uint8_t **payload);

/* ---- serialization ---- */

typedef struct {
    uint8_t *data;
    size_t   len, cap;
    int      oom;
} wbuf_t;

void wb_put(wbuf_t *b, const void *p, size_t n);
void wb_u32(wbuf_t *b, uint32_t v);
void wb_i32(wbuf_t *b, int32_t v);
void wb_u64(wbuf_t *b, uint64_t v);
void wb_i64(wbuf_t *b, int64_t v);
void wb_f64(wbuf_t *b, double v);
void wb_str(wbuf_t *b, const char *s); /* u32 length + bytes, no terminator */
void wb_free(wbuf_t *b);

typedef struct {
    const uint8_t *p;
    size_t         left;
    int            err; /* ran out of data */
} rbuf_t;

void     rb_get(rbuf_t *r, void *dst, size_t n);
uint32_t rb_u32(rbuf_t *r);
int32_t  rb_i32(rbuf_t *r);
uint64_t rb_u64(rbuf_t *r);
int64_t  rb_i64(rbuf_t *r);
double   rb_f64(rbuf_t *r);
/* malloc'ed copy with a terminating zero, NULL on error */
char    *rb_str(rbuf_t *r, uint32_t max_len);

/* needed for towupper & co on cyrillic */
void setup_utf8_locale(void);

#endif /* IPC_COMMON_H */
