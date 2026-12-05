/*
 * common.c — реализация общего кода сервера и клиента (Модуль 2.1).
 */
#define _GNU_SOURCE
#include "common.h"

#include <errno.h>
#include <langinfo.h>
#include <locale.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

/* ========================================================================= */
/*  Телеметрия                                                               */
/* ========================================================================= */

static const char *g_role = "?";
static const char *g_color = "";
static int g_use_color;

void log_init(const char *role, const char *ansi_color)
{
    g_role = role;
    g_color = ansi_color;
    /* Цвет только в терминале: в файле лога escape-коды были бы мусором. */
    g_use_color = isatty(STDOUT_FILENO);
}

uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

void tlog(const char *fmt, ...)
{
    char buf[4096];
    struct timespec ts;
    struct tm tm;
    va_list ap;
    int n, m;

    clock_gettime(CLOCK_REALTIME, &ts);
    localtime_r(&ts.tv_sec, &tm);

    /* getpid()/getppid() вызываются каждый раз: после fork() у потомка
     * другой PID, а PPID меняется, если родитель завершился (потомка
     * «усыновляет» init или subreaper). */
    n = snprintf(buf, sizeof buf, "%s%02d:%02d:%02d.%03ld [%-6s pid=%-6d ppid=%-6d]%s ",
                 g_use_color ? g_color : "", tm.tm_hour, tm.tm_min, tm.tm_sec,
                 ts.tv_nsec / 1000000, g_role, (int)getpid(), (int)getppid(),
                 g_use_color ? "\033[0m" : "");
    if (n < 0)
        return;

    va_start(ap, fmt);
    m = vsnprintf(buf + n, sizeof buf - (size_t)n, fmt, ap);
    va_end(ap);
    if (m < 0)
        m = 0;
    n += m;
    if ((size_t)n > sizeof buf - 2)
        n = (int)sizeof buf - 2;
    buf[n++] = '\n';

    /* Один write() на строку. Для канала (pipe) запись до PIPE_BUF (4096)
     * байт атомарна по POSIX, для терминала на практике тоже не рвётся. */
    if (write(STDOUT_FILENO, buf, (size_t)n) < 0) {
        /* лог — не критичная операция, ошибку игнорируем */
    }
}

void tlog_hex(const char *title, const void *data, size_t len)
{
    char hex[3 * 32 + 1];
    const uint8_t *p = (const uint8_t *)data;
    size_t i, show = len < 32 ? len : 32;
    for (i = 0; i < show; i++)
        snprintf(hex + 3 * i, 4, "%02X ", p[i]);
    hex[3 * show] = '\0';
    tlog("    %s (%zu Б%s): %s", title, len, len > show ? ", первые 32" : "", hex);
}

void log_startup(int argc, char **argv)
{
    char cmd[1024] = "", cwd[512];
    size_t used = 0;
    int i;
    for (i = 0; i < argc && used < sizeof cmd - 1; i++) {
        int w = snprintf(cmd + used, sizeof cmd - used, i ? " %s" : "%s", argv[i]);
        if (w < 0)
            break;
        used += (size_t)w;
    }
    if (!getcwd(cwd, sizeof cwd))
        snprintf(cwd, sizeof cwd, "?");
    tlog("==== запуск ====");
    tlog("  командная строка : %s", cmd);
    tlog("  argc             : %d", argc);
    tlog("  getpid()         : %d", (int)getpid());
    tlog("  getppid()        : %d (родитель — обычно shell или скрипт запуска)",
         (int)getppid());
    tlog("  uid/gid          : %d/%d", (int)getuid(), (int)getgid());
    tlog("  рабочая папка    : %s", cwd);
}

void setup_utf8_locale(void)
{
    /* Сначала локаль окружения (LANG/LC_ALL), если она не UTF-8 — C.UTF-8. */
    if (!setlocale(LC_CTYPE, "") || strcmp(nl_langinfo(CODESET), "UTF-8") != 0)
        setlocale(LC_CTYPE, "C.UTF-8");
}

/* ========================================================================= */
/*  Надёжный ввод-вывод                                                      */
/* ========================================================================= */

int write_full(int fd, const void *buf, size_t len)
{
    const uint8_t *p = (const uint8_t *)buf;
    while (len > 0) {
        /* MSG_NOSIGNAL: если собеседник закрыл сокет, вернуть EPIPE,
         * а не убивать процесс сигналом SIGPIPE. */
        ssize_t w = send(fd, p, len, MSG_NOSIGNAL);
        if (w < 0) {
            if (errno == EINTR)
                continue; /* прервано сигналом — повторяем */
            return -1;
        }
        p += w;
        len -= (size_t)w; /* частичная запись — досылаем остаток */
    }
    return 0;
}

int read_full(int fd, void *buf, size_t len)
{
    uint8_t *p = (uint8_t *)buf;
    size_t got = 0;
    while (got < len) {
        ssize_t r = recv(fd, p + got, len - got, 0);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (r == 0) { /* собеседник закрыл соединение */
            if (got == 0)
                return 1;
            errno = ECONNRESET; /* оборвалось посреди сообщения */
            return -1;
        }
        got += (size_t)r;
    }
    return 0;
}

int send_msg(int fd, uint16_t type, uint32_t seq, const void *payload, uint32_t len)
{
    msg_header_t h;
    uint8_t *frame;
    int rc;

    h.magic = IPC_MAGIC;
    h.version = IPC_VERSION;
    h.type = type;
    h.seq = seq;
    h.length = len;

    /* Заголовок и данные — одним буфером и одним вызовом send(),
     * чтобы не порождать два мелких сегмента. */
    frame = (uint8_t *)malloc(sizeof h + len);
    if (!frame)
        return -1;
    memcpy(frame, &h, sizeof h);
    if (len)
        memcpy(frame + sizeof h, payload, len);
    rc = write_full(fd, frame, sizeof h + len);
    if (rc == 0) {
        tlog("  → send(): %zu Б (заголовок %zu + данные %u), тип=%u, seq=%u", sizeof h + len,
             sizeof h, len, type, seq);
        tlog_hex("байты в сокете", frame, sizeof h + len);
    }
    free(frame);
    return rc;
}

int recv_msg(int fd, msg_header_t *hdr, uint8_t **payload)
{
    int rc;
    *payload = NULL;

    rc = read_full(fd, hdr, sizeof *hdr);
    if (rc != 0)
        return rc; /* 1 — закрыто, -1 — ошибка */

    if (hdr->magic != IPC_MAGIC || hdr->version != IPC_VERSION) {
        tlog("  ✗ неверный заголовок: magic=0x%08X version=%u", hdr->magic, hdr->version);
        errno = EPROTO;
        return -1;
    }
    if (hdr->length > IPC_MAX_PAYLOAD) {
        tlog("  ✗ слишком длинное сообщение: %u Б (лимит %u)", hdr->length, IPC_MAX_PAYLOAD);
        errno = EMSGSIZE;
        return -1;
    }
    tlog("  ← recv(): заголовок %zu Б: тип=%u, seq=%u, длина данных=%u", sizeof *hdr, hdr->type,
         hdr->seq, hdr->length);

    *payload = (uint8_t *)malloc(hdr->length ? hdr->length : 1);
    if (!*payload)
        return -1;
    if (hdr->length) {
        rc = read_full(fd, *payload, hdr->length);
        if (rc != 0) {
            free(*payload);
            *payload = NULL;
            if (rc == 1)
                errno = ECONNRESET;
            return -1;
        }
        tlog("  ← recv(): данные %u Б", hdr->length);
        tlog_hex("принятые данные", *payload, hdr->length);
    }
    return 0;
}

/* ========================================================================= */
/*  Сериализация                                                             */
/* ========================================================================= */
/* Поля пишутся через memcpy подряд, без структур, — так нет зависимости от
 * выравнивания и упаковки struct у компилятора. */

void wb_put(wbuf_t *b, const void *p, size_t n)
{
    if (b->oom)
        return;
    if (b->len + n > b->cap) {
        size_t ncap = b->cap ? b->cap * 2 : 256;
        uint8_t *nd;
        while (ncap < b->len + n)
            ncap *= 2;
        nd = (uint8_t *)realloc(b->data, ncap);
        if (!nd) {
            b->oom = 1;
            return;
        }
        b->data = nd;
        b->cap = ncap;
    }
    memcpy(b->data + b->len, p, n);
    b->len += n;
}

void wb_u32(wbuf_t *b, uint32_t v) { wb_put(b, &v, sizeof v); }
void wb_i32(wbuf_t *b, int32_t v) { wb_put(b, &v, sizeof v); }
void wb_u64(wbuf_t *b, uint64_t v) { wb_put(b, &v, sizeof v); }
void wb_i64(wbuf_t *b, int64_t v) { wb_put(b, &v, sizeof v); }
void wb_f64(wbuf_t *b, double v) { wb_put(b, &v, sizeof v); }

void wb_str(wbuf_t *b, const char *s)
{
    uint32_t n = (uint32_t)strlen(s);
    wb_u32(b, n);
    wb_put(b, s, n);
}

void wb_free(wbuf_t *b)
{
    free(b->data);
    b->data = NULL;
    b->len = b->cap = 0;
}

void rb_get(rbuf_t *r, void *dst, size_t n)
{
    if (r->err || r->left < n) {
        r->err = 1;
        memset(dst, 0, n);
        return;
    }
    memcpy(dst, r->p, n);
    r->p += n;
    r->left -= n;
}

uint32_t rb_u32(rbuf_t *r) { uint32_t v; rb_get(r, &v, sizeof v); return v; }
int32_t  rb_i32(rbuf_t *r) { int32_t v;  rb_get(r, &v, sizeof v); return v; }
uint64_t rb_u64(rbuf_t *r) { uint64_t v; rb_get(r, &v, sizeof v); return v; }
int64_t  rb_i64(rbuf_t *r) { int64_t v;  rb_get(r, &v, sizeof v); return v; }
double   rb_f64(rbuf_t *r) { double v;   rb_get(r, &v, sizeof v); return v; }

char *rb_str(rbuf_t *r, uint32_t max_len)
{
    uint32_t n = rb_u32(r);
    char *s;
    if (r->err || n > max_len || n > r->left) {
        r->err = 1;
        return NULL;
    }
    s = (char *)malloc((size_t)n + 1);
    if (!s) {
        r->err = 1;
        return NULL;
    }
    rb_get(r, s, n);
    s[n] = '\0';
    return s;
}
