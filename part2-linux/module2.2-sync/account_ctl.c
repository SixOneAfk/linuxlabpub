/*
 * ============================================================================
 *  account_ctl — Модуль 2.2: служебная утилита для общего ресурса
 * ============================================================================
 *
 *  account_ctl [-f файл] init [баланс]  — создать счёт и журнал, сбросить
 *                                          объекты синхронизации (shm, sem)
 *  account_ctl [-f файл] show            — баланс, журнал, состояние мьютекса
 *  account_ctl [-f файл] verify          — проверить, не было ли гонки
 *  account_ctl [-f файл] clean           — удалить файлы и объекты IPC
 *
 *  Как verify находит гонку. Каждая операция пишет в журнал строку
 *  "... DEP|WDR|REJ сумма старый -> новый" внутри критической секции.
 *  Если синхронизация верна, операции строго последовательны, и:
 *    1) «старый» баланс каждой строки равен «новому» предыдущей (цепочка);
 *    2) начальный баланс + все взносы − все снятия = баланс в файле.
 *  При гонке два потока читают один и тот же баланс — цепочка рвётся,
 *  а одно из обновлений перезаписывается другим (lost update), и сумма
 *  в файле расходится с суммой операций.
 * ============================================================================
 */
#define _GNU_SOURCE
#include "shared.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

static int cmd_init(const char *acc, const char *jpath, long long balance)
{
    int fd = open(acc, O_RDWR | O_CREAT | O_TRUNC, 0660);
    FILE *j;
    if (fd < 0 || write_balance(fd, balance) != 0) {
        tlog(0, "✗ создание %s: %s", acc, strerror(errno));
        return 1;
    }
    close(fd);
    j = fopen(jpath, "w");
    if (!j) {
        tlog(0, "✗ создание %s: %s", jpath, strerror(errno));
        return 1;
    }
    fprintf(j, "INIT %lld\n", balance);
    fclose(j);
    /* Старые объекты синхронизации могли остаться после аварии — начинаем с чистого листа. */
    shm_unlink(SHM_NAME);
    sem_unlink(SEM_NAME);
    tlog(0, "счёт %s создан, баланс %lld; журнал %s; shm/sem сброшены", acc, balance, jpath);
    return 0;
}

static int cmd_show(const char *acc, const char *jpath)
{
    int fd = open(acc, O_RDONLY), shm;
    long long bal;
    FILE *j;
    char line[256];
    long lines = 0;
    sem_t *s;

    if (fd < 0 || read_balance(fd, &bal) != 0) {
        tlog(0, "✗ нет счёта %s — выполните init", acc);
        return 1;
    }
    close(fd);
    j = fopen(jpath, "r");
    if (j) {
        while (fgets(line, sizeof line, j))
            lines++;
        fclose(j);
    }
    tlog(0, "баланс: %lld; записей в журнале: %ld", bal, lines);

    shm = shm_open(SHM_NAME, O_RDONLY, 0);
    if (shm >= 0) {
        shared_ctl_t *c = mmap(NULL, sizeof *c, PROT_READ, MAP_SHARED, shm, 0);
        close(shm);
        if (c != MAP_FAILED) {
            tlog(0, "мьютекс (/dev/shm%s): захватов %llu, восстановлений %llu, сейчас держит %s",
                 SHM_NAME, (unsigned long long)c->acquisitions,
                 (unsigned long long)c->recoveries, c->owner_pid ? "процесс" : "никто");
            if (c->owner_pid)
                tlog(0, "  владелец: pid=%d tid=%d", (int)c->owner_pid, (int)c->owner_tid);
            munmap(c, sizeof *c);
        }
    } else {
        tlog(0, "мьютекс: разделяемая память %s не создана", SHM_NAME);
    }
    s = sem_open(SEM_NAME, 0);
    if (s != SEM_FAILED) {
        int v;
        sem_getvalue(s, &v);
        tlog(0, "семафор %s: значение %d%s", SEM_NAME, v,
             v == 0 ? " (захвачен — или «завис» после аварии владельца)" : "");
        sem_close(s);
    }
    return 0;
}

static int cmd_verify(const char *acc, const char *jpath)
{
    FILE *j = fopen(jpath, "r");
    char line[256], op[8];
    long long init = 0, expected, prev, amt, old, nw, dep = 0, wdr = 0, actual;
    long n_dep = 0, n_wdr = 0, n_rej = 0, breaks = 0, bad_rej = 0, ln = 1, first_break = 0;
    int fd;

    if (!j || !fgets(line, sizeof line, j) || sscanf(line, "INIT %lld", &init) != 1) {
        tlog(0, "✗ журнал %s отсутствует или повреждён", jpath);
        if (j)
            fclose(j);
        return 2;
    }
    expected = prev = init;
    while (fgets(line, sizeof line, j)) {
        ln++;
        if (sscanf(line, "%*s pid=%*d tid=%*d T%*d %7s %lld %lld -> %lld", op, &amt, &old, &nw) !=
            4)
            continue;
        if (old != prev) { /* операция видела не тот баланс, что оставила предыдущая */
            breaks++;
            if (!first_break)
                first_break = ln;
        }
        if (!strcmp(op, "DEP")) {
            n_dep++;
            dep += amt;
            expected += amt;
        } else if (!strcmp(op, "WDR")) {
            n_wdr++;
            wdr += amt;
            expected -= amt;
        } else {
            n_rej++;
            if (old >= amt)
                bad_rej++; /* отказ при достаточном балансе — так не должно быть */
        }
        prev = nw;
    }
    fclose(j);

    fd = open(acc, O_RDONLY);
    if (fd < 0 || read_balance(fd, &actual) != 0) {
        tlog(0, "✗ нет счёта %s", acc);
        return 2;
    }
    close(fd);

    tlog(0, "==== проверка %s ====", acc);
    tlog(0, "  начальный баланс        : %lld", init);
    tlog(0, "  взносов (DEP)           : %ld на сумму %lld", n_dep, dep);
    tlog(0, "  снятий (WDR)            : %ld на сумму %lld", n_wdr, wdr);
    tlog(0, "  отказов (REJ)           : %ld", n_rej);
    tlog(0, "  ожидаемый баланс        : %lld + %lld − %lld = %lld", init, dep, wdr, expected);
    tlog(0, "  фактический в файле     : %lld", actual);
    tlog(0, "  разрывов цепочки        : %ld%s", breaks,
         breaks ? " (операции читали устаревший баланс)" : "");
    if (first_break)
        tlog(0, "  первый разрыв           : строка журнала %ld", first_break);

    if (actual == expected && breaks == 0 && bad_rej == 0 && expected >= 0) {
        tlog(0, "  ✅ ГОНОК НЕТ: все операции выполнены строго по очереди, ни одно "
                "обновление не потеряно");
        return 0;
    }
    tlog(0, "  ❌ ОБНАРУЖЕНА ГОНКА (race condition):");
    if (actual > expected)
        tlog(0, "     в файле на %lld БОЛЬШЕ, чем должно быть: снятия перезаписаны другими "
                "операциями (lost update)",
             actual - expected);
    else if (actual < expected)
        tlog(0, "     в файле на %lld МЕНЬШЕ, чем должно быть: взносы перезаписаны другими "
                "операциями (lost update)",
             expected - actual);
    if (expected < 0)
        tlog(0, "     снято на %lld больше, чем было на счёте (check-then-act)", -expected);
    return 1;
}

static int cmd_clean(const char *acc, const char *jpath)
{
    unlink(acc);
    unlink(jpath);
    shm_unlink(SHM_NAME);
    sem_unlink(SEM_NAME);
    tlog(0, "удалены: %s, %s, /dev/shm%s, семафор %s", acc, jpath, SHM_NAME, SEM_NAME);
    return 0;
}

int main(int argc, char **argv)
{
    const char *acc = DEFAULT_ACCOUNT, *cmd;
    char jpath[512];
    int i = 1;

    log_init("ctl", "\033[36m", 0);
    if (argc > 2 && !strcmp(argv[1], "-f")) {
        acc = argv[2];
        i = 3;
    }
    if (i >= argc) {
        fprintf(stderr, "Использование: %s [-f файл] init [баланс] | show | verify | clean\n",
                argv[0]);
        return 2;
    }
    cmd = argv[i];
    journal_path(acc, jpath, sizeof jpath);

    if (!strcmp(cmd, "init"))
        return cmd_init(acc, jpath, i + 1 < argc ? atoll(argv[i + 1]) : 1000);
    if (!strcmp(cmd, "show"))
        return cmd_show(acc, jpath);
    if (!strcmp(cmd, "verify"))
        return cmd_verify(acc, jpath);
    if (!strcmp(cmd, "clean"))
        return cmd_clean(acc, jpath);
    fprintf(stderr, "Неизвестная команда: %s\n", cmd);
    return 2;
}
