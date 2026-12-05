/*
 * coordproc.h - interface of coordproc.dll (lab 1.2), shared by the dll
 * and the client.
 *
 * Exports come from coordproc.def so the names are not decorated
 * (FindFarthestPoint instead of _FindFarthestPoint@20 on x86).
 */
#ifndef COORDPROC_H
#define COORDPROC_H

#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

/* hi word = major, lo word = minor. Client refuses a different major. */
#define COORDPROC_VERSION_MAJOR 1
#define COORDPROC_VERSION_MINOR 0
#define COORDPROC_VERSION ((COORDPROC_VERSION_MAJOR << 16) | COORDPROC_VERSION_MINOR)

typedef struct COORD_RESULT {
    ULONGLONG line;            /* 1-based line of the farthest point, 0 if none */
    LONG      x, y, z;
    ULONGLONG dist_sq;         /* x^2+y^2+z^2, exact */
    ULONGLONG file_size;       /* bytes */
    ULONGLONG lines_total;
    ULONGLONG lines_valid;     /* lines with exactly 3 ints */
    ULONGLONG lines_bad;       /* non-empty lines that failed to parse */
    DWORD     alloc_granularity; /* bytes */
    DWORD     chunk_size;      /* actual view size, bytes */
    DWORD     chunks;          /* number of MapViewOfFile calls */
    DWORD     elapsed_ms;      /* ms */
} COORD_RESULT;

/* Log callback. The dll doesn't print anything itself, the client decides
 * where the text goes. user is passed through as is. */
typedef void(CALLBACK *COORD_LOG_PROC)(const wchar_t *message, void *user);

/* for GetProcAddress */
typedef DWORD(WINAPI *PFN_CoordProcGetVersion)(void);
typedef BOOL(WINAPI *PFN_FindFarthestPoint)(const wchar_t *path, DWORD chunk_mb,
                                            COORD_LOG_PROC log, void *user,
                                            COORD_RESULT *result);

/*
 * Finds the point farthest from (0,0,0).
 *   path     - text file, one "x y z" per line (int32)
 *   chunk_mb - view size in MB, 0 = 64. Rounded up to allocation granularity.
 *   log/user - optional log callback
 * Returns FALSE on error (see GetLastError). On ties the first line wins.
 */
DWORD WINAPI CoordProcGetVersion(void);
BOOL WINAPI FindFarthestPoint(const wchar_t *path, DWORD chunk_mb, COORD_LOG_PROC log, void *user,
                              COORD_RESULT *result);

#ifdef __cplusplus
}
#endif

#endif /* COORDPROC_H */
