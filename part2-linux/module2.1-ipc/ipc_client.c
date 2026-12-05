/*
 * ============================================================================
 *  ipc_client — Модуль 2.1: клиент IPC на UNIX domain sockets (Linux, POSIX)
 * ============================================================================
 *
 *  Подключается к ipc_server, отправляет массив целых чисел и строку текста,
 *  получает результат обработки и выводит его. Подробно логирует все этапы:
 *  параметры запуска, PID/PPID, socket → connect, учётные данные сервера
 *  от ядра (SO_PEERCRED), каждую отправку и приём с байтами в hex.
 *
 *  Запуск:
 *    ipc_client [-s путь] [-t "текст"] [-n N] [-r повторов] [-w сек] [числа...]
 *      -t  текст для обработки (по умолчанию "Привет, межпроцессное взаимодействие!")
 *      -n  сгенерировать N случайных чисел вместо перечисленных
 *      -r  отправить запрос несколько раз в одном соединении
 *      -w  сколько секунд ждать появления сервера (по умолчанию 5)
 *  Пример:
 *    ipc_client -t "мама мыла раму" 42 -7 15 3 99
 *
 *  Сборка: make
 * ============================================================================
 */
#define _GNU_SOURCE
#include "common.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

static void usage(const char *prog)
{
    fprintf(stderr,
            "Использование: %s [-s путь] [-t текст] [-n N] [-r повторов] [-w сек] [числа...]\n",
            prog);
}

/* connect() с повторами: сервер мог ещё не успеть создать сокет. */
static int connect_with_retry(const char *path, int wait_sec)
{
    struct sockaddr_un addr;
    int fd, attempt = 0, max_attempts = wait_sec * 10;

    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    if (strlen(path) >= sizeof addr.sun_path) {
        tlog("✗ слишком длинный путь сокета");
        return -1;
    }
    strcpy(addr.sun_path, path);

    fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        tlog("✗ socket(): %s", strerror(errno));
        return -1;
    }
    tlog("[1] socket(AF_UNIX, SOCK_STREAM) → fd=%d", fd);

    for (;;) {
        if (connect(fd, (struct sockaddr *)&addr, sizeof addr) == 0)
            break;
        /* ENOENT — файла сокета ещё нет; ECONNREFUSED — файл есть, но никто
         * не слушает. И то и другое — «сервер ещё не готов». */
        if ((errno == ENOENT || errno == ECONNREFUSED) && ++attempt < max_attempts) {
            if (attempt == 1)
                tlog("    connect(): %s — жду сервер (до %d с)…", strerror(errno), wait_sec);
            struct timespec ts = {0, 100 * 1000000L};
            nanosleep(&ts, NULL);
            continue;
        }
        tlog("✗ connect(\"%s\"): %s", path, strerror(errno));
        close(fd);
        return -1;
    }
    tlog("[2] connect(\"%s\") — соединение установлено%s", path,
         attempt ? " (после ожидания)" : "");
    return fd;
}

int main(int argc, char **argv)
{
    const char *path = IPC_DEFAULT_PATH;
    const char *text = "Привет, межпроцессное взаимодействие!";
    int gen = -1, repeats = 1, wait_sec = 5, fd, i, r, first_num, nums_argc;
    uint32_t count = 0;
    int32_t *nums;
    struct ucred cred;
    socklen_t clen = sizeof cred;
    int exit_code = 0;

    /* Разбор аргументов вручную, а не getopt(): getopt принял бы
     * отрицательное число "-7" за неизвестный ключ. Всё, что не ключ из
     * списка, считаем числом данных. */
    first_num = argc; /* индекс первого числа; argc — чисел нет */
    nums_argc = 0;
    for (i = 1; i < argc; i++) {
        const char *a = argv[i];
        int has_val = i + 1 < argc;
        if (!strcmp(a, "-s") && has_val)
            path = argv[++i];
        else if (!strcmp(a, "-t") && has_val)
            text = argv[++i];
        else if (!strcmp(a, "-n") && has_val)
            gen = atoi(argv[++i]);
        else if (!strcmp(a, "-r") && has_val)
            repeats = atoi(argv[++i]);
        else if (!strcmp(a, "-w") && has_val)
            wait_sec = atoi(argv[++i]);
        else if (!strcmp(a, "-h") || !strcmp(a, "--help")) {
            usage(argv[0]);
            return 0;
        } else {
            char *end;
            strtol(a, &end, 10);
            if (*a == '\0' || *end != '\0') {
                fprintf(stderr, "Неизвестный аргумент: %s\n", a);
                usage(argv[0]);
                return 2;
            }
            /* числа собираем в начало argv-хвоста, сохраняя порядок */
            if (first_num == argc)
                first_num = i;
            argv[first_num + nums_argc++] = argv[i];
        }
    }
    if (repeats < 1)
        repeats = 1;
    if (wait_sec < 1)
        wait_sec = 1;

    setup_utf8_locale();
    log_init("client", CLR_CLIENT);
    log_startup(argc, argv);

    /* --- данные запроса --- */
    if (gen >= 0) {
        if (gen > IPC_MAX_NUMBERS)
            gen = IPC_MAX_NUMBERS;
        count = (uint32_t)gen;
        nums = malloc(((size_t)count + 1) * sizeof *nums);
        if (!nums)
            return 1;
        srand((unsigned)(time(NULL) ^ getpid()));
        for (i = 0; i < (int)count; i++)
            nums[i] = rand() % 2001 - 1000;
        tlog("  данные           : %u случайных чисел в [-1000, 1000]", count);
    } else {
        count = (uint32_t)nums_argc;
        if (count == 0) { /* ничего не передали — небольшой пример */
            static int32_t demo[] = {42, -7, 15, 3, 99, 0, 15};
            count = sizeof demo / sizeof demo[0];
            nums = malloc(sizeof demo);
            if (!nums)
                return 1;
            memcpy(nums, demo, sizeof demo);
        } else {
            nums = malloc((size_t)count * sizeof *nums);
            if (!nums)
                return 1;
            for (i = 0; i < (int)count; i++)
                nums[i] = (int32_t)strtol(argv[first_num + i], NULL, 10);
        }
        tlog("  данные           : %u чисел из командной строки", count);
    }
    tlog("  текст            : \"%s\"", text);

    /* --- соединение --- */
    tlog("==== установка соединения ====");
    fd = connect_with_retry(path, wait_sec);
    if (fd < 0) {
        free(nums);
        return 1;
    }
    /* Для клиентского сокета SO_PEERCRED возвращает данные процесса,
     * который вызвал listen(), — т.е. главного процесса сервера, а не
     * обработчика, созданного fork() позже. Сравните с PID в ответе. */
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &clen) == 0)
        tlog("[3] SO_PEERCRED: на другом конце процесс pid=%d uid=%d gid=%d (сервер, вызвавший "
             "listen)",
             (int)cred.pid, (int)cred.uid, (int)cred.gid);

    /* --- обмен --- */
    for (r = 1; r <= repeats; r++) {
        wbuf_t req = {0};
        msg_header_t h;
        uint8_t *payload;
        uint64_t t0 = now_ns();
        int rc;

        tlog("==== запрос %d/%d ====", r, repeats);
        wb_u32(&req, count);
        for (i = 0; i < (int)count; i++)
            wb_i32(&req, nums[i]);
        wb_str(&req, text);
        if (req.oom || send_msg(fd, MSG_REQUEST, (uint32_t)r, req.data, (uint32_t)req.len) != 0) {
            tlog("✗ отправка: %s", strerror(errno));
            wb_free(&req);
            exit_code = 1;
            break;
        }
        wb_free(&req);

        rc = recv_msg(fd, &h, &payload);
        if (rc != 0) {
            tlog("✗ приём ответа: %s", rc == 1 ? "сервер закрыл соединение" : strerror(errno));
            exit_code = 1;
            break;
        }

        if (h.type == MSG_ERROR) {
            rbuf_t rb = {payload, h.length, 0};
            char *msg = rb_str(&rb, IPC_MAX_PAYLOAD);
            tlog("✗ сервер вернул ошибку: %s", msg ? msg : "?");
            free(msg);
            exit_code = 1;
        } else if (h.type != MSG_RESPONSE || h.seq != (uint32_t)r) {
            tlog("✗ неожиданный ответ: тип=%u seq=%u", h.type, h.seq);
            exit_code = 1;
        } else {
            rbuf_t rb = {payload, h.length, 0};
            uint32_t wpid = rb_u32(&rb), wppid = rb_u32(&rb);
            uint64_t proc_ns = rb_u64(&rb);
            uint32_t n = rb_u32(&rb), j, chars, words;
            int64_t sum = rb_i64(&rb);
            int32_t mn = rb_i32(&rb), mx = rb_i32(&rb);
            double mean = rb_f64(&rb), median = rb_f64(&rb);
            char sorted[512] = "";
            size_t used = 0;
            char *upper, *rev;

            for (j = 0; j < n; j++) {
                int32_t v = rb_i32(&rb);
                if (j < 20 && used < sizeof sorted - 16)
                    used += (size_t)snprintf(sorted + used, sizeof sorted - used,
                                             j ? " %d" : "%d", v);
            }
            if (n > 20)
                snprintf(sorted + used, sizeof sorted - used, " … (ещё %u)", n - 20);
            chars = rb_u32(&rb);
            words = rb_u32(&rb);
            upper = rb_str(&rb, IPC_MAX_PAYLOAD);
            rev = rb_str(&rb, IPC_MAX_PAYLOAD);

            if (rb.err) {
                tlog("✗ ответ повреждён");
                exit_code = 1;
            } else {
                tlog("==== результат запроса %d ====", r);
                tlog("  обработал        : pid=%u (его родитель ppid=%u — сервер)", wpid, wppid);
                tlog("  чисел            : %u", n);
                tlog("  сумма            : %lld", (long long)sum);
                tlog("  мин / макс       : %d / %d", mn, mx);
                tlog("  среднее / медиана: %.3f / %.1f", mean, median);
                tlog("  отсортировано    : %s", sorted);
                tlog("  символов / слов  : %u / %u", chars, words);
                tlog("  ВЕРХНИЙ РЕГИСТР  : %s", upper);
                tlog("  наоборот         : %s", rev);
                tlog("  время            : обработка %.1f мкс, полный цикл %.1f мкс",
                     (double)proc_ns / 1000.0, (double)(now_ns() - t0) / 1000.0);
            }
            free(upper);
            free(rev);
        }
        free(payload);
        if (exit_code)
            break;
    }

    /* shutdown(SHUT_WR) — сообщаем серверу «больше запросов не будет»:
     * его recv() вернёт 0, и обработчик завершится штатно. */
    shutdown(fd, SHUT_WR);
    close(fd);
    tlog("[4] shutdown(SHUT_WR) + close(fd=%d) — соединение закрыто, выход с кодом %d", fd,
         exit_code);
    free(nums);
    return exit_code;
}
