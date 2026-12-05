/*
 * ============================================================================
 *  ipc_server — Модуль 2.1: сервер IPC на UNIX domain sockets (Linux, POSIX)
 * ============================================================================
 *
 *  Сервер создаёт сокет AF_UNIX/SOCK_STREAM, привязанный к файлу
 *  (по умолчанию /tmp/oslab_ipc.sock), и ждёт клиентов. Для каждого
 *  подключения делает fork(): дочерний процесс-обработчик (worker) общается
 *  с клиентом, а основной процесс сразу возвращается к accept().
 *  Поэтому несколько клиентов обслуживаются параллельно, а в логе видно
 *  дерево процессов: PPID обработчика равен PID сервера.
 *
 *  Обработка запроса: клиент присылает массив целых и строку текста,
 *  сервер возвращает статистику (сумма, минимум, максимум, среднее, медиана,
 *  отсортированный массив) и обработанный текст (символы, слова, ВЕРХНИЙ
 *  регистр, обратный порядок — с поддержкой UTF-8, т.е. и кириллицы).
 *
 *  Запуск:
 *    ipc_server [-s путь_к_сокету] [-d задержка_мс] [-b backlog] [-1]
 *      -d  искусственная задержка обработки (показать параллельность)
 *      -1  обслужить одного клиента и завершиться (для тестов)
 *  Остановка: Ctrl+C или kill -TERM <pid> — сокет-файл удаляется.
 *
 *  Сборка: make   (или gcc -std=c11 -Wall -Wextra -O2 -o ipc_server ipc_server.c common.c)
 * ============================================================================
 */
#define _GNU_SOURCE /* struct ucred, SO_PEERCRED, accept4 */
#include "common.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>
#include <wctype.h>

/* ------------------------------------------------------------------------- */
/*  Сигналы                                                                  */
/* ------------------------------------------------------------------------- */
/*
 * Обработчики только выставляют флаги (в обработчике сигнала допустимы лишь
 * async-signal-safe действия). Флаг SA_RESTART НЕ ставим: тогда accept()
 * прерывается с EINTR, и главный цикл сразу проверяет флаги.
 */
static volatile sig_atomic_t g_stop;
static volatile sig_atomic_t g_child_exited;

static void on_stop(int sig)
{
    g_stop = sig;
}

static void on_child(int sig)
{
    (void)sig;
    g_child_exited = 1;
}

static void install_signals(void)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sigemptyset(&sa.sa_mask);

    sa.sa_handler = on_stop;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    sa.sa_handler = on_child;
    sa.sa_flags = SA_NOCLDSTOP; /* только завершение потомка, не остановку */
    sigaction(SIGCHLD, &sa, NULL);
}

/* Забрать статусы завершившихся обработчиков (иначе останутся зомби). */
static int reap_children(int block)
{
    int status, n = 0;
    pid_t pid;
    while ((pid = waitpid(-1, &status, block ? 0 : WNOHANG)) > 0) {
        n++;
        if (WIFEXITED(status))
            tlog("waitpid(): обработчик pid=%d завершился, код выхода %d", (int)pid,
                 WEXITSTATUS(status));
        else if (WIFSIGNALED(status))
            tlog("waitpid(): обработчик pid=%d убит сигналом %d", (int)pid, WTERMSIG(status));
    }
    return n;
}

/* ------------------------------------------------------------------------- */
/*  Обработка данных                                                         */
/* ------------------------------------------------------------------------- */

static int cmp_i32(const void *a, const void *b)
{
    int32_t x = *(const int32_t *)a, y = *(const int32_t *)b;
    return (x > y) - (x < y);
}

/* Текст: число символов (не байт!), слов, ВЕРХНИЙ регистр и разворот.
 * UTF-8 → wchar_t (mbstowcs) → обработка по символам → обратно в UTF-8. */
static int process_text(const char *in, char **upper, char **rev, uint32_t *chars,
                        uint32_t *words)
{
    size_t n = mbstowcs(NULL, in, 0), i, out_len;
    wchar_t *w, *u, *r;
    int in_word = 0;

    *upper = *rev = NULL;
    if (n == (size_t)-1)
        return -1; /* некорректный UTF-8 */
    w = calloc(n + 1, sizeof *w);
    u = calloc(n + 1, sizeof *u);
    r = calloc(n + 1, sizeof *r);
    if (!w || !u || !r)
        goto fail;
    mbstowcs(w, in, n + 1);

    *words = 0;
    for (i = 0; i < n; i++) {
        u[i] = (wchar_t)towupper((wint_t)w[i]);
        r[i] = w[n - 1 - i];
        if (iswspace((wint_t)w[i]))
            in_word = 0;
        else if (!in_word) {
            in_word = 1;
            (*words)++;
        }
    }
    *chars = (uint32_t)n;

    out_len = wcstombs(NULL, u, 0) + 1;
    *upper = malloc(out_len);
    if (!*upper)
        goto fail;
    wcstombs(*upper, u, out_len);
    out_len = wcstombs(NULL, r, 0) + 1;
    *rev = malloc(out_len);
    if (!*rev)
        goto fail;
    wcstombs(*rev, r, out_len);

    free(w);
    free(u);
    free(r);
    return 0;
fail:
    free(w);
    free(u);
    free(r);
    free(*upper);
    *upper = NULL;
    return -1;
}

static void send_error(int fd, uint32_t seq, const char *text)
{
    wbuf_t b = {0};
    tlog("  ✗ отправляю клиенту ошибку: %s", text);
    wb_str(&b, text);
    send_msg(fd, MSG_ERROR, seq, b.data, (uint32_t)b.len);
    wb_free(&b);
}

/* Один запрос: разобрать, посчитать, ответить. */
static void handle_request(int fd, const msg_header_t *h, const uint8_t *payload, int delay_ms)
{
    rbuf_t rb = {payload, h->length, 0};
    uint32_t count, i, chars = 0, words = 0;
    int32_t *nums = NULL, mn = 0, mx = 0;
    int64_t sum = 0;
    double mean = 0, median = 0;
    char *text = NULL, *upper = NULL, *rev = NULL;
    uint64_t t0;
    wbuf_t out = {0};

    if (h->type != MSG_REQUEST) {
        send_error(fd, h->seq, "ожидался запрос типа MSG_REQUEST");
        return;
    }

    /* --- разбор --- */
    count = rb_u32(&rb);
    if (rb.err || count > IPC_MAX_NUMBERS) {
        send_error(fd, h->seq, "неверное количество чисел");
        return;
    }
    nums = malloc(((size_t)count + 1) * sizeof *nums);
    if (!nums) {
        send_error(fd, h->seq, "нет памяти");
        return;
    }
    for (i = 0; i < count; i++)
        nums[i] = rb_i32(&rb);
    text = rb_str(&rb, IPC_MAX_TEXT);
    if (rb.err || !text) {
        send_error(fd, h->seq, "повреждённые данные запроса");
        goto out;
    }

    {
        char preview[256] = "";
        size_t used = 0;
        for (i = 0; i < count && i < 10 && used < sizeof preview - 16; i++)
            used += (size_t)snprintf(preview + used, sizeof preview - used, i ? ", %d" : "%d",
                                     nums[i]);
        if (count > 10)
            snprintf(preview + used, sizeof preview - used, ", …");
        tlog("  разобран запрос seq=%u: %u чисел [%s], текст \"%s\"", h->seq, count, preview,
             text);
    }

    if (delay_ms > 0) {
        struct timespec ts = {delay_ms / 1000, (long)(delay_ms % 1000) * 1000000L};
        tlog("  имитация долгой обработки: nanosleep(%d мс)", delay_ms);
        while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
        }
    }

    /* --- вычисления --- */
    t0 = now_ns();
    if (count > 0) {
        qsort(nums, count, sizeof *nums, cmp_i32);
        mn = nums[0];
        mx = nums[count - 1];
        for (i = 0; i < count; i++)
            sum += nums[i];
        mean = (double)sum / count;
        median = (count % 2) ? nums[count / 2]
                             : ((double)nums[count / 2 - 1] + nums[count / 2]) / 2.0;
    }
    if (process_text(text, &upper, &rev, &chars, &words) != 0) {
        send_error(fd, h->seq, "текст не в кодировке UTF-8");
        goto out;
    }
    tlog("  вычислено за %.1f мкс: sum=%lld min=%d max=%d mean=%.3f median=%.1f; "
         "символов=%u слов=%u",
         (double)(now_ns() - t0) / 1000.0, (long long)sum, mn, mx, mean, median, chars, words);

    /* --- ответ --- */
    wb_u32(&out, (uint32_t)getpid());  /* кто обработал — PID обработчика */
    wb_u32(&out, (uint32_t)getppid()); /* и его родитель — сервер          */
    wb_u64(&out, now_ns() - t0);
    wb_u32(&out, count);
    wb_i64(&out, sum);
    wb_i32(&out, mn);
    wb_i32(&out, mx);
    wb_f64(&out, mean);
    wb_f64(&out, median);
    for (i = 0; i < count; i++)
        wb_i32(&out, nums[i]);
    wb_u32(&out, chars);
    wb_u32(&out, words);
    wb_str(&out, upper);
    wb_str(&out, rev);
    if (out.oom) {
        send_error(fd, h->seq, "нет памяти для ответа");
        goto out;
    }
    if (send_msg(fd, MSG_RESPONSE, h->seq, out.data, (uint32_t)out.len) != 0)
        tlog("  ✗ send(): %s", strerror(errno));

out:
    wb_free(&out);
    free(nums);
    free(text);
    free(upper);
    free(rev);
}

/* Код процесса-обработчика: цикл «запрос → ответ» до закрытия соединения. */
static void worker_main(int fd, const struct ucred *peer, int delay_ms)
{
    int served = 0;
    log_init("worker", CLR_WORKER);
    tlog("обработчик запущен (fork): мой PPID %d — это сервер; обслуживаю клиента pid=%d, fd=%d",
         (int)getppid(), (int)peer->pid, fd);

    for (;;) {
        msg_header_t h;
        uint8_t *payload;
        int rc = recv_msg(fd, &h, &payload);
        if (rc == 1) {
            tlog("клиент закрыл соединение (recv() вернул 0) — обслужено запросов: %d", served);
            break;
        }
        if (rc < 0) {
            tlog("✗ ошибка приёма: %s", strerror(errno));
            break;
        }
        handle_request(fd, &h, payload, delay_ms);
        free(payload);
        served++;
    }
    close(fd);
    tlog("close(fd=%d), обработчик завершается", fd);
}

/* ------------------------------------------------------------------------- */
/*  main                                                                     */
/* ------------------------------------------------------------------------- */

static void usage(const char *prog)
{
    fprintf(stderr, "Использование: %s [-s путь] [-d мс] [-b backlog] [-1]\n", prog);
}

int main(int argc, char **argv)
{
    const char *path = IPC_DEFAULT_PATH;
    int delay_ms = 0, backlog = 16, once = 0, opt, lfd, clients = 0;
    struct sockaddr_un addr;

    while ((opt = getopt(argc, argv, "s:d:b:1h")) != -1) {
        switch (opt) {
        case 's': path = optarg; break;
        case 'd': delay_ms = atoi(optarg); break;
        case 'b': backlog = atoi(optarg); break;
        case '1': once = 1; break;
        default: usage(argv[0]); return 2;
        }
    }

    setup_utf8_locale();
    log_init("server", CLR_SERVER);
    log_startup(argc, argv);
    tlog("  механизм IPC     : UNIX domain socket, SOCK_STREAM");
    tlog("  путь сокета      : %s", path);
    tlog("  задержка/backlog : %d мс / %d%s", delay_ms, backlog,
         once ? ", режим одного клиента (-1)" : "");
    install_signals();

    if (strlen(path) >= sizeof addr.sun_path) {
        tlog("✗ путь длиннее %zu символов — ограничение sockaddr_un.sun_path",
             sizeof addr.sun_path - 1);
        return 1;
    }
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    strcpy(addr.sun_path, path);

    tlog("==== установка сокета ====");
    /* SOCK_CLOEXEC — дескриптор не утечёт в программы, запущенные через exec. */
    lfd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (lfd < 0) {
        tlog("✗ socket(): %s", strerror(errno));
        return 1;
    }
    tlog("[1] socket(AF_UNIX, SOCK_STREAM) → fd=%d", lfd);

    /* Файл сокета остаётся после аварийного завершения. Если на нём никто
     * не слушает (connect → ECONNREFUSED) — удаляем; если слушает — значит,
     * сервер уже запущен, второй не нужен. */
    if (access(path, F_OK) == 0) {
        int probe = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (probe >= 0 && connect(probe, (struct sockaddr *)&addr, sizeof addr) == 0) {
            tlog("✗ на %s уже работает другой сервер — выхожу", path);
            close(probe);
            close(lfd);
            return 1;
        }
        if (probe >= 0)
            close(probe);
        tlog("    найден старый файл сокета без сервера — unlink(%s)", path);
        unlink(path);
    }

    if (bind(lfd, (struct sockaddr *)&addr, sizeof addr) < 0) {
        tlog("✗ bind(): %s", strerror(errno));
        close(lfd);
        return 1;
    }
    tlog("[2] bind(\"%s\") — в файловой системе создан файл типа «сокет» (ls -l: s)", path);

    /* Права на файл сокета = права на подключение: 0660 — владелец и группа. */
    chmod(path, 0660);
    tlog("[3] chmod(0660) — подключаться могут только владелец и группа");

    if (listen(lfd, backlog) < 0) {
        tlog("✗ listen(): %s", strerror(errno));
        close(lfd);
        unlink(path);
        return 1;
    }
    tlog("[4] listen(backlog=%d) — ядро принимает подключения в очередь", backlog);
    tlog("==== жду клиентов (accept) — Ctrl+C для остановки ====");

    while (!g_stop) {
        struct ucred cred;
        socklen_t clen = sizeof cred;
        pid_t pid;
        int cfd = accept4(lfd, NULL, NULL, SOCK_CLOEXEC);

        if (cfd < 0) {
            if (errno == EINTR) { /* пришёл сигнал: SIGCHLD или SIGINT/SIGTERM */
                if (g_child_exited) {
                    g_child_exited = 0;
                    reap_children(0);
                }
                continue;
            }
            tlog("✗ accept(): %s", strerror(errno));
            break;
        }
        clients++;

        /* SO_PEERCRED: ядро сообщает PID/UID/GID процесса на другом конце.
         * Подделать нельзя — это данные ядра, а не клиента. */
        if (getsockopt(cfd, SOL_SOCKET, SO_PEERCRED, &cred, &clen) < 0) {
            memset(&cred, 0, sizeof cred);
            cred.pid = -1;
        }
        tlog("[5] accept() → fd=%d: клиент #%d подключился; SO_PEERCRED: pid=%d uid=%d gid=%d",
             cfd, clients, (int)cred.pid, (int)cred.uid, (int)cred.gid);

        pid = fork();
        if (pid < 0) {
            tlog("✗ fork(): %s — обслуживаю сам", strerror(errno));
            worker_main(cfd, &cred, delay_ms);
            log_init("server", CLR_SERVER);
            continue;
        }
        if (pid == 0) {
            /* Потомок: слушающий сокет ему не нужен. */
            close(lfd);
            signal(SIGINT, SIG_IGN); /* Ctrl+C останавливает сервер; обработчик дорабатывает */
            worker_main(cfd, &cred, delay_ms);
            _exit(0); /* _exit: не сбрасывать унаследованные буферы stdio второй раз */
        }
        /* Родитель: клиентский сокет теперь у потомка, свою копию закрываем. */
        close(cfd);
        tlog("[6] fork() → обработчик pid=%d для клиента pid=%d; сервер снова в accept()", (int)pid,
             (int)cred.pid);

        if (once) {
            tlog("режим -1: жду завершения обработчика и выхожу");
            reap_children(1);
            break;
        }
    }

    if (g_stop)
        tlog("получен сигнал %d (%s) — останавливаюсь", (int)g_stop,
             g_stop == SIGINT ? "SIGINT" : "SIGTERM");
    close(lfd);
    unlink(path);
    tlog("close(fd=%d), unlink(\"%s\") — файл сокета удалён", lfd, path);
    if (reap_children(1) == 0)
        tlog("активных обработчиков нет");
    tlog("сервер завершён, всего клиентов: %d", clients);
    return 0;
}
