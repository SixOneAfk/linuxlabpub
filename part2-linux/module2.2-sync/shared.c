/* shared.c - see shared.h */
#define _GNU_SOURCE
#include "shared.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

/* ---- logging ---- */

static const char *g_role = "?";
static const char *g_color = "";
static int g_use_color, g_quiet;

void log_init(const char *role, const char *ansi_color, int quiet)
{
    g_role = role;
    g_color = ansi_color;
    g_quiet = quiet;
    g_use_color = isatty(STDOUT_FILENO);
}

pid_t gettid_sys(void)
{
    /* gettid() wrapper only exists since glibc 2.30 */
    return (pid_t)syscall(SYS_gettid);
}

double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static void vtlog(int thread_no, const char *fmt, va_list ap)
{
    char buf[2048], who[16];
    struct timespec ts;
    struct tm tm;
    int n, m;

    clock_gettime(CLOCK_REALTIME, &ts);
    localtime_r(&ts.tv_sec, &tm);
    if (thread_no > 0)
        snprintf(who, sizeof who, "T%d", thread_no);
    else
        snprintf(who, sizeof who, "main");

    n = snprintf(buf, sizeof buf, "%s%02d:%02d:%02d.%03ld [%-8s pid=%-6d tid=%-6d %-4s]%s ",
                 g_use_color ? g_color : "", tm.tm_hour, tm.tm_min, tm.tm_sec,
                 ts.tv_nsec / 1000000, g_role, (int)getpid(), (int)gettid_sys(), who,
                 g_use_color ? "\033[0m" : "");
    if (n < 0)
        return;
    m = vsnprintf(buf + n, sizeof buf - (size_t)n, fmt, ap);
    if (m < 0)
        m = 0;
    n += m;
    if ((size_t)n > sizeof buf - 2)
        n = (int)sizeof buf - 2;
    buf[n++] = '\n';
    /* one write() per line so lines don't get mixed */
    if (write(STDOUT_FILENO, buf, (size_t)n) < 0) {
    }
}

void tlog(int thread_no, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vtlog(thread_no, fmt, ap);
    va_end(ap);
}

void vlog(int thread_no, const char *fmt, ...)
{
    va_list ap;
    if (g_quiet)
        return;
    va_start(ap, fmt);
    vtlog(thread_no, fmt, ap);
    va_end(ap);
}

/* ---- locks ---- */

const char *lock_name(lock_kind_t k)
{
    switch (k) {
    case LK_MUTEX: return "mutex";
    case LK_SEM:   return "sem";
    case LK_FLOCK: return "flock";
    case LK_FCNTL: return "fcntl";
    default:       return "none";
    }
}

int lock_parse(const char *s, lock_kind_t *out)
{
    static const lock_kind_t all[] = {LK_NONE, LK_MUTEX, LK_SEM, LK_FLOCK, LK_FCNTL};
    size_t i;
    for (i = 0; i < sizeof all / sizeof all[0]; i++)
        if (!strcmp(s, lock_name(all[i]))) {
            *out = all[i];
            return 0;
        }
    return -1;
}

/*
 * Both programs start at the same time, so exactly one of them must create
 * and init the mutex. shm_open(O_EXCL) succeeds only for one process; it
 * inits the mutex and then sets ready (release). The others wait until the
 * object has the right size (mmap of an empty object -> SIGBUS) and until
 * ready is set (acquire).
 */
static int mutex_open(lock_t *lk)
{
    int fd, i, created = 0;
    struct stat st;
    shared_ctl_t *ctl;

    fd = shm_open(SHM_NAME, O_RDWR | O_CREAT | O_EXCL, 0660);
    if (fd >= 0) {
        created = 1;
        if (ftruncate(fd, sizeof(shared_ctl_t)) < 0) {
            tlog(0, "ОШИБКА: ftruncate(shm): %s", strerror(errno));
            close(fd);
            return -1;
        }
    } else if (errno == EEXIST) {
        fd = shm_open(SHM_NAME, O_RDWR, 0);
        if (fd < 0) {
            tlog(0, "ОШИБКА: shm_open(%s): %s", SHM_NAME, strerror(errno));
            return -1;
        }
        for (i = 0; i < 200; i++) { /* wait up to 2 s for the creator's ftruncate */
            if (fstat(fd, &st) == 0 && (size_t)st.st_size >= sizeof(shared_ctl_t))
                break;
            usleep(10000);
        }
    } else {
        tlog(0, "ОШИБКА: shm_open(%s): %s", SHM_NAME, strerror(errno));
        return -1;
    }

    ctl = mmap(NULL, sizeof *ctl, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd); /* mapping stays valid after close */
    if (ctl == MAP_FAILED) {
        tlog(0, "ОШИБКА: mmap(shm): %s", strerror(errno));
        return -1;
    }

    if (created) {
        pthread_mutexattr_t a;
        pthread_mutexattr_init(&a);
        pthread_mutexattr_setpshared(&a, PTHREAD_PROCESS_SHARED);
        /* if the owner dies holding it, the next lock gets EOWNERDEAD
                 * instead of hanging forever */
        pthread_mutexattr_setrobust(&a, PTHREAD_MUTEX_ROBUST);
        /* relocking / unlocking someone else's mutex returns an error */
        pthread_mutexattr_settype(&a, PTHREAD_MUTEX_ERRORCHECK);
        pthread_mutex_init(&ctl->mutex, &a);
        pthread_mutexattr_destroy(&a);
        ctl->owner_pid = ctl->owner_tid = 0;
        ctl->acquisitions = ctl->recoveries = 0;
        atomic_store_explicit(&ctl->ready, SHM_READY_MAGIC, memory_order_release);
        tlog(0, "shm_open(\"%s\", O_CREAT|O_EXCL) -> создал разделяемую память %zu Б, "
                "pthread_mutex_init(PROCESS_SHARED, ROBUST, ERRORCHECK)",
             SHM_NAME, sizeof *ctl);
    } else {
        for (i = 0; i < 200; i++) {
            if (atomic_load_explicit(&ctl->ready, memory_order_acquire) == SHM_READY_MAGIC)
                break;
            usleep(10000);
        }
        if (atomic_load_explicit(&ctl->ready, memory_order_acquire) != SHM_READY_MAGIC) {
            tlog(0, "ОШИБКА: мьютекс в %s так и не был инициализирован", SHM_NAME);
            munmap(ctl, sizeof *ctl);
            return -1;
        }
        tlog(0, "shm_open(\"%s\") -> подключился к существующему мьютексу "
                "(захватов до меня: %llu)",
             SHM_NAME, (unsigned long long)ctl->acquisitions);
    }
    lk->ctl = ctl;
    return 0;
}

int lock_open(lock_t *lk, lock_kind_t kind)
{
    memset(lk, 0, sizeof *lk);
    lk->kind = kind;
    switch (kind) {
    case LK_MUTEX:
        return mutex_open(lk);
    case LK_SEM:
        /* initial value only matters when the semaphore is created */
        lk->sem = sem_open(SEM_NAME, O_CREAT, 0660, 1);
        if (lk->sem == SEM_FAILED) {
            tlog(0, "ОШИБКА: sem_open(%s): %s", SEM_NAME, strerror(errno));
            return -1;
        }
        {
            int v = -1;
            sem_getvalue(lk->sem, &v);
            tlog(0, "sem_open(\"%s\", O_CREAT, 1) -> семафор открыт, текущее значение %d",
                 SEM_NAME, v);
        }
        return 0;
    case LK_FLOCK:
        tlog(0, "flock(): каждый поток открывает файл сам и блокирует свой дескриптор");
        return 0;
    case LK_FCNTL:
        tlog(0, "fcntl(F_SETLKW): блокировка записи POSIX - принадлежит ПРОЦЕССУ, "
                "потоки одного процесса друг друга не исключают");
        return 0;
    default:
        tlog(0, "БЕЗ БЛОКИРОВКИ: ожидается гонка и потеря обновлений");
        return 0;
    }
}

void lock_close(lock_t *lk)
{
    if (lk->ctl)
        munmap(lk->ctl, sizeof *lk->ctl);
    if (lk->sem)
        sem_close(lk->sem);
    lk->ctl = NULL;
    lk->sem = NULL;
}

int lock_acquire(lock_t *lk, int fd, int thread_no, double *wait_ms)
{
    double t0 = now_ms();
    int rc, recovered = 0;

    switch (lk->kind) {
    case LK_MUTEX: {
        shared_ctl_t *c = lk->ctl;
        /* trylock first so we can log who is holding it */
        rc = pthread_mutex_trylock(&c->mutex);
        if (rc == EBUSY) {
            vlog(thread_no, "  мьютекс занят (держит pid=%d tid=%d) -> pthread_mutex_lock, жду",
                 (int)c->owner_pid, (int)c->owner_tid);
            rc = pthread_mutex_lock(&c->mutex);
        }
        if (rc == EOWNERDEAD) {
            /* We own the mutex now but the previous owner died inside the critical
                         * section. This is where you'd repair half-written data; our balance
                         * is written with a single fixed-size pwrite so there's nothing to fix. */
            tlog(thread_no,
                 "  EOWNERDEAD: владелец pid=%d tid=%d умер, удерживая мьютекс! "
                 "Проверяю данные и вызываю pthread_mutex_consistent()",
                 (int)c->owner_pid, (int)c->owner_tid);
            pthread_mutex_consistent(&c->mutex);
            c->recoveries++;
            recovered = 1;
            rc = 0;
        }
        if (rc != 0) {
            tlog(thread_no, "ОШИБКА: pthread_mutex_lock: %s", strerror(rc));
            return -1;
        }
        c->owner_pid = getpid();
        c->owner_tid = gettid_sys();
        c->acquisitions++;
        break;
    }
    case LK_SEM:
        if (sem_trywait(lk->sem) != 0) {
            struct timespec dl;
            vlog(thread_no, "  семафор = 0 (владельца у семафора нет) -> sem_timedwait, жду");
            clock_gettime(CLOCK_REALTIME, &dl);
            dl.tv_sec += 5; /* timeout so a dead owner doesn't hang us forever */
            while ((rc = sem_timedwait(lk->sem, &dl)) != 0 && errno == EINTR) {
            }
            if (rc != 0) {
                tlog(thread_no,
                     "ОШИБКА: sem_timedwait: %s - семафор не освобождается 5 с. Вероятно, "
                     "процесс-владелец завершился, не вызвав sem_post (у семафора нет "
                     "владельца, ядро не может его освободить)",
                     strerror(errno));
                return -1;
            }
        }
        break;
    case LK_FLOCK:
        if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
            vlog(thread_no, "  файл заблокирован (flock) -> flock(LOCK_EX), жду");
            while ((rc = flock(fd, LOCK_EX)) != 0 && errno == EINTR) {
            }
            if (rc != 0) {
                tlog(thread_no, "ОШИБКА: flock: %s", strerror(errno));
                return -1;
            }
        }
        break;
    case LK_FCNTL: {
        struct flock fl;
        memset(&fl, 0, sizeof fl);
        fl.l_type = F_WRLCK;
        fl.l_whence = SEEK_SET; /* whole file */
        if (fcntl(fd, F_SETLK, &fl) != 0) {
            struct flock who = fl;
            if (fcntl(fd, F_GETLK, &who) == 0 && who.l_type != F_UNLCK)
                vlog(thread_no, "  запись заблокирована процессом pid=%d (F_GETLK) -> F_SETLKW",
                     (int)who.l_pid);
            while ((rc = fcntl(fd, F_SETLKW, &fl)) != 0 && errno == EINTR) {
            }
            if (rc != 0) {
                tlog(thread_no, "ОШИБКА: fcntl(F_SETLKW): %s", strerror(errno));
                return -1;
            }
        }
        break;
    }
    default:
        break;
    }
    *wait_ms = now_ms() - t0;
    return recovered;
}

void lock_release(lock_t *lk, int fd, int thread_no)
{
    (void)thread_no;
    switch (lk->kind) {
    case LK_MUTEX:
        lk->ctl->owner_pid = lk->ctl->owner_tid = 0;
        pthread_mutex_unlock(&lk->ctl->mutex);
        break;
    case LK_SEM:
        sem_post(lk->sem);
        break;
    case LK_FLOCK:
        flock(fd, LOCK_UN);
        break;
    case LK_FCNTL: {
        struct flock fl;
        memset(&fl, 0, sizeof fl);
        fl.l_type = F_UNLCK;
        fl.l_whence = SEEK_SET;
        fcntl(fd, F_SETLK, &fl);
        break;
    }
    default:
        break;
    }
}

/* ---- account file ---- */

void journal_path(const char *account, char *out, size_t cap)
{
    const char *dot = strrchr(account, '.');
    const char *slash = strrchr(account, '/');
    if (dot && (!slash || dot > slash))
        snprintf(out, cap, "%.*s.journal", (int)(dot - account), account);
    else
        snprintf(out, cap, "%s.journal", account);
}

/* Balance lives in the first 32 bytes: "balance: <n>\n". pread/pwrite with
 * an explicit offset, so the file position doesn't matter. */
int read_balance(int fd, long long *balance)
{
    char buf[BALANCE_RECORD + 1];
    ssize_t n = pread(fd, buf, BALANCE_RECORD, 0);
    if (n != BALANCE_RECORD)
        return -1;
    buf[BALANCE_RECORD] = '\0';
    if (sscanf(buf, "balance: %lld", balance) != 1)
        return -1;
    return 0;
}

int write_balance(int fd, long long balance)
{
    char buf[BALANCE_RECORD + 1];
    snprintf(buf, sizeof buf, "balance: %-22lld\n", balance); /* 9 + 22 + 1 = 32 */
    return pwrite(fd, buf, BALANCE_RECORD, 0) == BALANCE_RECORD ? 0 : -1;
}

/* ---- deposit / withdraw ---- */

typedef struct {
    app_kind_t  kind;
    const char *account;
    char        journal[512];
    int         threads, ops, delay_us, kill_at;
    unsigned    seed;
    lock_t      lock;
    pthread_barrier_t start;
} app_cfg_t;

typedef struct {
    app_cfg_t *cfg;
    int        no;          /* 1..N */
    pthread_t  th;
    pid_t      tid;
    long       ok, rejected, errors, recovered;
    long long  amount;      /* deposited or withdrawn */
    double     wait_total, wait_max, hold_total;
} worker_t;

static void *worker_main(void *arg)
{
    worker_t *w = (worker_t *)arg;
    app_cfg_t *c = w->cfg;
    unsigned seed = c->seed ^ (unsigned)(w->no * 2654435761u) ^ (unsigned)getpid();
    int fd, jfd, op;

    w->tid = gettid_sys();
    vlog(w->no, "поток запущен: TID=%d, pthread_self()=0x%lx", (int)w->tid,
         (unsigned long)pthread_self());

    /* own fd per thread - flock locks belong to the open file, so threads
         * sharing one fd wouldn't exclude each other */
    fd = open(c->account, O_RDWR | O_CLOEXEC);
    /* O_APPEND writes go to the end atomically even with several writers */
    jfd = open(c->journal, O_WRONLY | O_APPEND | O_CLOEXEC);
    if (fd < 0 || jfd < 0) {
        tlog(w->no, "ОШИБКА: open(%s): %s - выполните ./account_ctl init", c->account, strerror(errno));
        w->errors++;
        pthread_barrier_wait(&c->start);
        if (fd >= 0)
            close(fd);
        if (jfd >= 0)
            close(jfd);
        return NULL;
    }
    vlog(w->no, "open(): счёт fd=%d, журнал fd=%d (O_APPEND); жду старта остальных потоков", fd,
         jfd);
    pthread_barrier_wait(&c->start); /* start all threads at once */

    for (op = 1; op <= c->ops; op++) {
        long long amount = c->kind == APP_DEPOSIT ? 10 + rand_r(&seed) % 91   /* 10..100 */
                                                  : 10 + rand_r(&seed) % 141; /* 10..150 */
        long long bal, nbal;
        double waited, t_locked;
        const char *opname;
        char line[256];
        int rc;

        vlog(w->no, "-> операция %d/%d: %s %lld, захватываю блокировку [%s]", op, c->ops,
             c->kind == APP_DEPOSIT ? "внести" : "снять", amount, lock_name(c->lock.kind));
        rc = lock_acquire(&c->lock, fd, w->no, &waited);
        if (rc < 0) {
            w->errors++;
            break;
        }
        t_locked = now_ms();
        if (rc == 1)
            w->recovered++;
        w->wait_total += waited;
        if (waited > w->wait_max)
            w->wait_max = waited;
        vlog(w->no, "  блокировка ЗАХВАЧЕНА (ожидание %.2f мс)", waited);

        /* critical section */
        if (read_balance(fd, &bal) != 0) {
            tlog(w->no, "ОШИБКА: не удалось прочитать баланс");
            lock_release(&c->lock, fd, w->no);
            w->errors++;
            break;
        }
        vlog(w->no, "  pread(): баланс = %lld", bal);

        if (c->kill_at == op && w->no == 1) {
            tlog(w->no, "  ИМИТАЦИЯ АВАРИИ: kill(getpid(), SIGKILL) внутри критической "
                        "секции - блокировка остаётся захваченной");
            kill(getpid(), SIGKILL);
        }

        if (c->delay_us > 0) /* widens the race window */
            usleep((useconds_t)c->delay_us);

        if (c->kind == APP_DEPOSIT) {
            nbal = bal + amount;
            opname = "DEP";
        } else if (bal >= amount) { /* check and update under the same lock */
            nbal = bal - amount;
            opname = "WDR";
        } else {
            nbal = bal;
            opname = "REJ";
        }

        if (nbal != bal && write_balance(fd, nbal) != 0) {
            tlog(w->no, "ОШИБКА: pwrite(): %s", strerror(errno));
            lock_release(&c->lock, fd, w->no);
            w->errors++;
            break;
        }
        snprintf(line, sizeof line, "%s pid=%d tid=%d T%d %s %lld %lld -> %lld\n",
                 c->kind == APP_DEPOSIT ? "deposit" : "withdraw", (int)getpid(), (int)w->tid,
                 w->no, opname, amount, bal, nbal);
        if (write(jfd, line, strlen(line)) < 0)
            tlog(w->no, "ОШИБКА: запись журнала: %s", strerror(errno));

        if (opname[0] == 'R') {
            w->rejected++;
            vlog(w->no, "  ОШИБКА: отказ: на счёте %lld, запрошено %lld - баланс не меняется", bal,
                 amount);
        } else {
            w->ok++;
            w->amount += amount;
            vlog(w->no, "  pwrite(): баланс %lld -> %lld (%s%lld)", bal, nbal,
                 c->kind == APP_DEPOSIT ? "+" : "-", amount);
        }
        w->hold_total += now_ms() - t_locked;

        /* log before unlocking, otherwise another thread could print
                 * "locked" before we print "unlocked" */
        vlog(w->no, "  освобождаю блокировку (удерживалась %.2f мс)", now_ms() - t_locked);
        lock_release(&c->lock, fd, w->no);

        usleep((useconds_t)(rand_r(&seed) % 300)); /* let other threads in */
    }

    close(fd);
    close(jfd);
    vlog(w->no, "поток завершён: успешно %ld, отказов %ld, сумма %lld", w->ok, w->rejected,
         w->amount);
    return NULL;
}

static void usage(const char *prog)
{
    fprintf(stderr,
            "Использование: %s [-f файл] [-t потоков] [-n операций] [-l mutex|sem|flock|fcntl|none]\n"
            "                  [-d мкс] [-k N] [-s seed] [-q]\n"
            "  -t  число потоков (по умолчанию 4)\n"
            "  -n  операций на поток (по умолчанию 10)\n"
            "  -l  примитив синхронизации (по умолчанию mutex)\n"
            "  -d  задержка внутри критической секции, мкс (по умолчанию 300)\n"
            "  -k  поток 1 \"падает\" (SIGKILL) на N-й операции, удерживая блокировку\n"
            "  -q  тихий режим: только начало и итог\n",
            prog);
}

int app_main(app_kind_t kind, int argc, char **argv)
{
    app_cfg_t cfg;
    worker_t *w;
    int opt, i, quiet = 0, rc = 0;
    double t0, elapsed;
    long tot_ok = 0, tot_rej = 0, tot_err = 0, tot_rec = 0;
    long long tot_amount = 0;
    double wait_sum = 0, wait_max = 0, hold_sum = 0;
    char cmd[512] = "";
    size_t used = 0;

    memset(&cfg, 0, sizeof cfg);
    cfg.kind = kind;
    cfg.account = DEFAULT_ACCOUNT;
    cfg.threads = 4;
    cfg.ops = 10;
    cfg.delay_us = 300;
    cfg.seed = (unsigned)time(NULL);
    cfg.lock.kind = LK_MUTEX;

    while ((opt = getopt(argc, argv, "f:t:n:l:d:k:s:qh")) != -1) {
        switch (opt) {
        case 'f': cfg.account = optarg; break;
        case 't': cfg.threads = atoi(optarg); break;
        case 'n': cfg.ops = atoi(optarg); break;
        case 'd': cfg.delay_us = atoi(optarg); break;
        case 'k': cfg.kill_at = atoi(optarg); break;
        case 's': cfg.seed = (unsigned)strtoul(optarg, NULL, 10); break;
        case 'q': quiet = 1; break;
        case 'l':
            if (lock_parse(optarg, &cfg.lock.kind) != 0) {
                usage(argv[0]);
                return 2;
            }
            break;
        default: usage(argv[0]); return 2;
        }
    }
    if (cfg.threads < 1 || cfg.threads > 256 || cfg.ops < 1) {
        usage(argv[0]);
        return 2;
    }
    journal_path(cfg.account, cfg.journal, sizeof cfg.journal);

    log_init(kind == APP_DEPOSIT ? "deposit" : "withdraw",
             kind == APP_DEPOSIT ? "\033[32m" : "\033[35m", quiet);
    for (i = 0; i < argc && used < sizeof cmd - 1; i++) {
        int n = snprintf(cmd + used, sizeof cmd - used, i ? " %s" : "%s", argv[i]);
        if (n < 0)
            break;
        used += (size_t)n;
    }
    tlog(0, "==== запуск: %s ====", cmd);
    tlog(0, "PID=%d PPID=%d, TID главного потока=%d (= PID)", (int)getpid(), (int)getppid(),
         (int)gettid_sys());
    tlog(0, "ресурс: %s, журнал: %s", cfg.account, cfg.journal);
    tlog(0, "потоков: %d x операций: %d, задержка в крит. секции: %d мкс, примитив: %s%s",
         cfg.threads, cfg.ops, cfg.delay_us, lock_name(cfg.lock.kind),
         cfg.kill_at ? " (включена имитация аварии)" : "");

    if (lock_open(&cfg.lock, cfg.lock.kind) != 0)
        return 1;

    w = calloc((size_t)cfg.threads, sizeof *w);
    if (!w)
        return 1;
    pthread_barrier_init(&cfg.start, NULL, (unsigned)cfg.threads);

    t0 = now_ms();
    for (i = 0; i < cfg.threads; i++) {
        w[i].cfg = &cfg;
        w[i].no = i + 1;
        if ((rc = pthread_create(&w[i].th, NULL, worker_main, &w[i])) != 0) {
            tlog(0, "ОШИБКА: pthread_create: %s", strerror(rc));
            return 1;
        }
        vlog(0, "pthread_create() -> поток T%d (pthread_t=0x%lx)", i + 1, (unsigned long)w[i].th);
    }
    for (i = 0; i < cfg.threads; i++) {
        pthread_join(w[i].th, NULL);
        vlog(0, "pthread_join(T%d) - поток TID=%d завершён", i + 1, (int)w[i].tid);
    }
    elapsed = now_ms() - t0;
    pthread_barrier_destroy(&cfg.start);

    /* summary */
    tlog(0, "==== итог процесса %d ====", (int)getpid());
    tlog(0, "  поток    TID   успешно  отказов   сумма   ожидание ср/макс, мс   восст.");
    for (i = 0; i < cfg.threads; i++) {
        double avg = (w[i].ok + w[i].rejected) ? w[i].wait_total / (double)(w[i].ok + w[i].rejected)
                                               : 0;
        tlog(0, "  T%-3d %8d %8ld %8ld %8lld   %8.2f / %-8.2f       %ld", w[i].no, (int)w[i].tid,
             w[i].ok, w[i].rejected, w[i].amount, avg, w[i].wait_max, w[i].recovered);
        tot_ok += w[i].ok;
        tot_rej += w[i].rejected;
        tot_err += w[i].errors;
        tot_rec += w[i].recovered;
        tot_amount += w[i].amount;
        wait_sum += w[i].wait_total;
        hold_sum += w[i].hold_total;
        if (w[i].wait_max > wait_max)
            wait_max = w[i].wait_max;
    }
    tlog(0, "  всего: операций %ld (успешно %ld, отказов %ld, ошибок %ld), %s %lld", tot_ok + tot_rej,
         tot_ok, tot_rej, tot_err, kind == APP_DEPOSIT ? "внесено" : "снято", tot_amount);
    tlog(0, "  время %.0f мс; в ожидании блокировки %.0f мс, внутри крит. секции %.0f мс "
            "(суммарно по потокам)",
         elapsed, wait_sum, hold_sum);
    if (cfg.lock.kind == LK_MUTEX)
        tlog(0, "  мьютекс: всего захватов всеми процессами %llu, восстановлений после аварии %llu",
             (unsigned long long)cfg.lock.ctl->acquisitions,
             (unsigned long long)cfg.lock.ctl->recoveries);
    if (tot_rec)
        tlog(0, "  этот процесс восстановил мьютекс после аварии другого процесса: %ld раз",
             tot_rec);

    lock_close(&cfg.lock);
    free(w);
    return tot_err ? 1 : 0;
}
