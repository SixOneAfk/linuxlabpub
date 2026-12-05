/*
 * shared.h — общий код модуля 2.2 (синхронизация потоков разных процессов).
 *
 * Общий ресурс — файл-«банковский счёт» (/tmp/oslab_account.dat), в начале
 * которого записан баланс, и журнал операций (/tmp/oslab_account.journal).
 * Два приложения, deposit и withdraw, из нескольких потоков каждое
 * выполняют над файлом операцию «прочитать — изменить — записать».
 * Без синхронизации это классическая гонка (race condition): обновления
 * теряются, а снятие может увести баланс в минус.
 *
 * Здесь:
 *   - телеметрия: строка лога с временем, ролью, PID, TID и номером потока;
 *   - абстракция блокировки с пятью реализациями (для сравнения):
 *       mutex — робастный pthread_mutex_t в разделяемой памяти (ВЫБРАН);
 *       sem   — именованный семафор POSIX (sem_open);
 *       flock — блокировка файла flock();
 *       fcntl — блокировка записи fcntl(F_SETLKW) (классическая POSIX);
 *       none  — без блокировки (показать гонку);
 *   - работа с файлом счёта и журналом;
 *   - общий «движок» приложений: потоки, операции, итоговая статистика.
 */
#ifndef SYNC_SHARED_H
#define SYNC_SHARED_H

#include <pthread.h>
#include <semaphore.h>
#include <stdatomic.h>
#include <stdint.h>
#include <sys/types.h>

#define DEFAULT_ACCOUNT "/tmp/oslab_account.dat"
#define SHM_NAME        "/oslab_sync_ctl"  /* /dev/shm/oslab_sync_ctl */
#define SEM_NAME        "/oslab_sync_sem"  /* /dev/shm/sem.oslab_sync_sem */
#define SHM_READY_MAGIC 0x53594E43u        /* "SYNC" */
#define BALANCE_RECORD  32                 /* фиксированная длина записи баланса */

/* ------------------------------------------------------------------------- */
/*  Телеметрия                                                               */
/* ------------------------------------------------------------------------- */

void log_init(const char *role, const char *ansi_color, int quiet);
/* Идентификатор потока в ядре (то, что видно в ps -L, top -H, /proc/PID/task). */
pid_t gettid_sys(void);
/* thread_no: 0 — главный поток, 1..N — рабочие. */
void tlog(int thread_no, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
/* То же, но не выводится в тихом режиме (-q). */
void vlog(int thread_no, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
double now_ms(void);

/* ------------------------------------------------------------------------- */
/*  Блокировка                                                               */
/* ------------------------------------------------------------------------- */

typedef enum { LK_NONE, LK_MUTEX, LK_SEM, LK_FLOCK, LK_FCNTL } lock_kind_t;

/* Управляющий блок в разделяемой памяти (только для LK_MUTEX). */
typedef struct {
    _Atomic uint32_t ready;      /* = SHM_READY_MAGIC после инициализации мьютекса */
    pthread_mutex_t  mutex;      /* PTHREAD_PROCESS_SHARED + PTHREAD_MUTEX_ROBUST  */
    volatile pid_t   owner_pid;  /* кто держит сейчас (для лога)                   */
    volatile pid_t   owner_tid;
    uint64_t         acquisitions;   /* сколько раз захватывали (под мьютексом)    */
    uint64_t         recoveries;     /* сколько раз восстанавливали после смерти   */
} shared_ctl_t;

typedef struct {
    lock_kind_t   kind;
    shared_ctl_t *ctl; /* LK_MUTEX */
    sem_t        *sem; /* LK_SEM   */
} lock_t;

const char *lock_name(lock_kind_t k);
int lock_parse(const char *s, lock_kind_t *out);

/* Открыть/создать объект блокировки (один раз на процесс). */
int lock_open(lock_t *lk, lock_kind_t kind);
void lock_close(lock_t *lk);

/* Захватить. fd — свой дескриптор файла счёта у каждого потока (нужен для
 * flock/fcntl). Возвращает 0 — захвачено; 1 — захвачено, но прежний владелец
 * умер, удерживая блокировку (EOWNERDEAD), и состояние восстановлено;
 * -1 — ошибка или тайм-аут. *wait_ms — сколько ждали. */
int lock_acquire(lock_t *lk, int fd, int thread_no, double *wait_ms);
void lock_release(lock_t *lk, int fd, int thread_no);

/* ------------------------------------------------------------------------- */
/*  Файл счёта                                                               */
/* ------------------------------------------------------------------------- */

void journal_path(const char *account, char *out, size_t cap);
int  read_balance(int fd, long long *balance);
int  write_balance(int fd, long long balance);

/* ------------------------------------------------------------------------- */
/*  Движок приложения                                                        */
/* ------------------------------------------------------------------------- */

typedef enum { APP_DEPOSIT, APP_WITHDRAW } app_kind_t;

/* Точка входа для deposit и withdraw. */
int app_main(app_kind_t kind, int argc, char **argv);

#endif /* SYNC_SHARED_H */
