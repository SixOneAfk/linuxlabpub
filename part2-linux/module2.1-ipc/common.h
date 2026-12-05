/*
 * common.h — общий код сервера и клиента (Модуль 2.1, IPC через UNIX-сокеты).
 *
 * Здесь:
 *   - протокол обмена (заголовок сообщения, типы, лимиты);
 *   - телеметрия: строка лога с временем, ролью, PID и PPID;
 *   - надёжные чтение и запись в потоковый сокет (частичные операции, EINTR);
 *   - сериализация данных в буфер и разбор из буфера.
 */
#ifndef IPC_COMMON_H
#define IPC_COMMON_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

/* ------------------------------------------------------------------------- */
/*  Протокол                                                                 */
/* ------------------------------------------------------------------------- */
/*
 * SOCK_STREAM — это поток байтов без границ сообщений: один send() может
 * прийти несколькими recv() и наоборот. Поэтому каждое сообщение начинается
 * с заголовка фиксированной длины, в котором указана длина данных
 * (length-prefixed framing). Получатель сначала читает ровно 16 байт
 * заголовка, затем ровно length байт данных.
 *
 * Обе стороны работают на одной машине, поэтому порядок байтов — родной
 * (host byte order); для сетевого протокола понадобились бы htonl/ntohl.
 */
#define IPC_MAGIC        0x424C534Fu /* байты 'O','S','L','B' в little-endian */
#define IPC_VERSION      1
#define IPC_MAX_PAYLOAD  (1u << 20)  /* 1 МБ — защита от мусора в поле length */
#define IPC_MAX_NUMBERS  100000
#define IPC_MAX_TEXT     4096
#define IPC_DEFAULT_PATH "/tmp/oslab_ipc.sock"

enum msg_type {
    MSG_REQUEST  = 1, /* клиент → сервер: числа и текст              */
    MSG_RESPONSE = 2, /* сервер → клиент: результаты обработки       */
    MSG_ERROR    = 3  /* сервер → клиент: текст ошибки               */
};

typedef struct {
    uint32_t magic;   /* IPC_MAGIC — отсекает чужие данные            */
    uint16_t version; /* IPC_VERSION                                  */
    uint16_t type;    /* enum msg_type                                */
    uint32_t seq;     /* номер запроса; ответ несёт тот же номер      */
    uint32_t length;  /* длина данных после заголовка, байт           */
} msg_header_t;       /* 16 байт, без выравнивающих «дыр»             */

/* ------------------------------------------------------------------------- */
/*  Телеметрия                                                               */
/* ------------------------------------------------------------------------- */

/* Роль процесса в логе ("server", "worker", "client") и цвет ANSI. */
void log_init(const char *role, const char *ansi_color);
/* Строка лога: "ЧЧ:ММ:СС.ммм [роль pid=… ppid=…] сообщение".
 * Вся строка уходит одним write(), поэтому строки разных процессов,
 * пишущих в один терминал, не перемешиваются посреди строки. */
void tlog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
/* Первые байты буфера в hex — видно, что реально ушло в сокет. */
void tlog_hex(const char *title, const void *data, size_t len);
/* Параметры запуска: argv, PID, PPID, UID/GID, рабочая папка. */
void log_startup(int argc, char **argv);
/* Монотонное время в наносекундах — для замеров длительности. */
uint64_t now_ns(void);

#define CLR_SERVER "\033[36m" /* голубой */
#define CLR_WORKER "\033[33m" /* жёлтый  */
#define CLR_CLIENT "\033[32m" /* зелёный */

/* ------------------------------------------------------------------------- */
/*  Ввод-вывод                                                               */
/* ------------------------------------------------------------------------- */

/* Отправить/принять ровно len байт. 0 — успех, -1 — ошибка (errno).
 * read_full возвращает 1, если соединение закрыто до первого байта. */
int write_full(int fd, const void *buf, size_t len);
int read_full(int fd, void *buf, size_t len);

/* Сообщение целиком. recv_msg: 0 — успех, 1 — собеседник закрыл
 * соединение, -1 — ошибка. *payload выделяется malloc, освобождает
 * вызывающий. */
int send_msg(int fd, uint16_t type, uint32_t seq, const void *payload, uint32_t len);
int recv_msg(int fd, msg_header_t *hdr, uint8_t **payload);

/* ------------------------------------------------------------------------- */
/*  Сериализация                                                             */
/* ------------------------------------------------------------------------- */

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
void wb_str(wbuf_t *b, const char *s); /* u32 длина + байты без нуля */
void wb_free(wbuf_t *b);

typedef struct {
    const uint8_t *p;
    size_t         left;
    int            err; /* 1 — данные кончились раньше, чем ожидалось */
} rbuf_t;

void     rb_get(rbuf_t *r, void *dst, size_t n);
uint32_t rb_u32(rbuf_t *r);
int32_t  rb_i32(rbuf_t *r);
uint64_t rb_u64(rbuf_t *r);
int64_t  rb_i64(rbuf_t *r);
double   rb_f64(rbuf_t *r);
/* Строка в новый буфер malloc (с нулём в конце); NULL при ошибке. */
char    *rb_str(rbuf_t *r, uint32_t max_len);

/* Включить UTF-8 локаль для обработки текста (towupper и т.п.). */
void setup_utf8_locale(void);

#endif /* IPC_COMMON_H */
