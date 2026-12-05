/*
 * shared.h - common code for deposit and withdraw (lab 2.2).
 *
 * The shared resource is a "bank account" file with the balance at the
 * start, plus a journal of operations. Both programs do read-modify-write
 * on it from several threads, which is a race without a lock.
 *
 * Lock implementations (-l): mutex (robust pthread mutex in shm, the one
 * we actually use), sem, flock, fcntl, none. The others are there to
 * compare against.
 */
#ifndef SYNC_SHARED_H
#define SYNC_SHARED_H

#include <pthread.h>
#include <semaphore.h>
#include <stdatomic.h>
#include <stdint.h>
#include <sys/types.h>

#define DEFAULT_ACCOUNT "/tmp/oslab_account.dat"
#define SHM_NAME        "/oslab_sync_ctl"
#define SEM_NAME        "/oslab_sync_sem"
#define SHM_READY_MAGIC 0x53594E43u
#define BALANCE_RECORD  32                 /* fixed size balance record */

/* ---- logging ---- */

void log_init(const char *role, const char *ansi_color, int quiet);
/* kernel thread id (what ps -L / top -H show) */
pid_t gettid_sys(void);
/* thread_no: 0 = main, 1..N = workers */
void tlog(int thread_no, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
/* same, but silent with -q */
void vlog(int thread_no, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
double now_ms(void);

/* ---- locking ---- */

typedef enum { LK_NONE, LK_MUTEX, LK_SEM, LK_FLOCK, LK_FCNTL } lock_kind_t;

/* lives in shared memory, used for LK_MUTEX only */
typedef struct {
    _Atomic uint32_t ready;      /* set once the mutex is initialized */
    pthread_mutex_t  mutex;
    volatile pid_t   owner_pid;  /* current holder, for the log */
    volatile pid_t   owner_tid;
    uint64_t         acquisitions;
    uint64_t         recoveries;     /* EOWNERDEAD recoveries */
} shared_ctl_t;

typedef struct {
    lock_kind_t   kind;
    shared_ctl_t *ctl;
    sem_t        *sem;
} lock_t;

const char *lock_name(lock_kind_t k);
int lock_parse(const char *s, lock_kind_t *out);

/* once per process */
int lock_open(lock_t *lk, lock_kind_t kind);
void lock_close(lock_t *lk);

/* fd is the thread's own fd of the account file (flock/fcntl need it).
 * Returns 0 if locked, 1 if locked but the previous owner died holding it
 * (EOWNERDEAD, already made consistent), -1 on error/timeout. */
int lock_acquire(lock_t *lk, int fd, int thread_no, double *wait_ms);
void lock_release(lock_t *lk, int fd, int thread_no);

/* ---- account file ---- */

void journal_path(const char *account, char *out, size_t cap);
int  read_balance(int fd, long long *balance);
int  write_balance(int fd, long long balance);

typedef enum { APP_DEPOSIT, APP_WITHDRAW } app_kind_t;

/* main() of both programs */
int app_main(app_kind_t kind, int argc, char **argv);

#endif /* SYNC_SHARED_H */
