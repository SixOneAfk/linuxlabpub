/*
 * coordproc.c - lab 1.2 dll: find the point farthest from the origin in a
 * huge (> 2 GB) text file with "x y z" per line.
 *
 * The file is mapped piece by piece: one CreateFileMapping for the whole
 * file (doesn't take any RAM by itself) and then MapViewOfFile / Unmap for
 * each chunk. View offsets must be multiples of the allocation granularity
 * (64K usually), so the chunk size is rounded up to that and every offset
 * 0, chunk, 2*chunk ... is aligned automatically.
 *
 * Lines can be cut by a chunk boundary anywhere, so the parser is a small
 * state machine that keeps its state between chunks - no overlap, no copy.
 *
 * Distances are compared as x^2+y^2+z^2 in 64-bit ints. For int32 coords
 * the max is 3*2^62 < 2^64, so no overflow and no floating point.
 *
 * Build:
 *   cl /nologo /W4 /utf-8 /LD coordproc.c /link /DEF:coordproc.def
 *   gcc -O2 -Wall -shared -o coordproc.dll coordproc.c coordproc.def -Wl,--out-implib,libcoordproc.a
 */

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
/* mingw: use its own printf so %llu works with old msvcrt */
#define __USE_MINGW_ANSI_STDIO 1

#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

#include "coordproc.h"

#define DEFAULT_CHUNK_MB 64
#define MAX_CHUNK_MB     1024

/*
 * A read error on a mapped page (disk failure, network share gone) shows up
 * as EXCEPTION_IN_PAGE_ERROR on memory access, not as a return code.
 * MSVC can catch it with __try/__except, gcc can't, so there it's unguarded.
 */
#ifdef _MSC_VER
#define GUARDED_BEGIN __try {
#define GUARDED_END                                                                              \
    }                                                                                            \
    __except (GetExceptionCode() == EXCEPTION_IN_PAGE_ERROR ? EXCEPTION_EXECUTE_HANDLER          \
                                                            : EXCEPTION_CONTINUE_SEARCH) {       \
        page_error = TRUE;                                                                       \
    }
#else
#define GUARDED_BEGIN {
#define GUARDED_END }
#endif

typedef struct {
    COORD_LOG_PROC proc;
    void *user;
} LOGGER;

static void dlog(const LOGGER *lg, const wchar_t *fmt, ...)
{
    wchar_t buf[1024];
    va_list ap;
    if (!lg->proc)
        return;
    va_start(ap, fmt);
    vswprintf(buf, sizeof buf / sizeof buf[0], fmt, ap);
    va_end(ap);
    buf[sizeof buf / sizeof buf[0] - 1] = L'\0';
    lg->proc(buf, lg->user);
}

/* ---- parser ---- */
/*
 * Format: numbers separated by spaces/tabs, lines end with \n (\r ignored),
 * optional sign, int32 range. A valid line has exactly 3 numbers, empty
 * lines are skipped, anything else counts as a bad line.
 */
typedef struct {
    ULONGLONG line;      /* current line, 1-based */
    int       field;     /* numbers read so far in this line */
    int       in_num;    /* inside a number */
    int       sign;      /* got a sign, waiting for digits */
    int       neg;
    int       bad;       /* line is broken */
    int       nonempty;  /* line has something besides whitespace */
    ULONGLONG acc;       /* abs value of the current number */
    LONGLONG  v[3];
} PARSER;

static void parser_finish_number(PARSER *p)
{
    if (p->sign && !p->in_num)
        p->bad = 1; /* lone '-' */
    if (p->in_num) {
        if ((!p->neg && p->acc > 2147483647ULL) || (p->neg && p->acc > 2147483648ULL))
            p->bad = 1; /* out of int32 range */
        if (p->field < 3)
            p->v[p->field] = p->neg ? -(LONGLONG)p->acc : (LONGLONG)p->acc;
        p->field++;
    }
    p->in_num = p->sign = p->neg = 0;
    p->acc = 0;
}

static void parser_finish_line(PARSER *p, COORD_RESULT *r)
{
    parser_finish_number(p);
    if (p->nonempty) {
        if (!p->bad && p->field == 3) {
            /* |v| <= 2^31 so v^2 <= 2^62 and the sum of three fits in 64 bits */
            ULONGLONG d = (ULONGLONG)(p->v[0] * p->v[0]) + (ULONGLONG)(p->v[1] * p->v[1]) +
                          (ULONGLONG)(p->v[2] * p->v[2]);
            r->lines_valid++;
            if (r->line == 0 || d > r->dist_sq) { /* strictly greater -> first line wins on ties */
                r->dist_sq = d;
                r->line = p->line;
                r->x = (LONG)p->v[0];
                r->y = (LONG)p->v[1];
                r->z = (LONG)p->v[2];
            }
        } else {
            r->lines_bad++;
        }
    }
    p->line++;
    p->field = p->bad = p->nonempty = 0;
}

/* every byte is looked at exactly once */
static void parse_block(PARSER *p, const unsigned char *data, SIZE_T len, COORD_RESULT *r)
{
    const unsigned char *s = data, *end = data + len;
    for (; s < end; s++) {
        unsigned c = *s;
        if (c - '0' <= 9u) { /* unsigned compare, one branch */
            if (p->field >= 3 && !p->in_num)
                p->bad = 1; /* 4th number */
            p->in_num = 1;
            p->nonempty = 1;
            if (p->acc <= 2147483648ULL) /* already overflowed, no point going on */
                p->acc = p->acc * 10 + (c - '0');
        } else if (c == ' ' || c == '\t' || c == '\r') {
            if (p->in_num || p->sign)
                parser_finish_number(p);
        } else if (c == '\n') {
            parser_finish_line(p, r);
        } else if ((c == '-' || c == '+') && !p->in_num && !p->sign) {
            p->sign = 1;
            p->neg = (c == '-');
            p->nonempty = 1;
        } else {
            p->bad = 1;
            p->nonempty = 1;
        }
    }
}

/* ---- exports ---- */

DWORD WINAPI CoordProcGetVersion(void)
{
    return COORDPROC_VERSION;
}

BOOL WINAPI FindFarthestPoint(const wchar_t *path, DWORD chunk_mb, COORD_LOG_PROC log, void *user,
                              COORD_RESULT *result)
{
    LOGGER lg;
    SYSTEM_INFO si;
    HANDLE file = INVALID_HANDLE_VALUE, mapping = NULL;
    LARGE_INTEGER size, t0, t1, freq;
    ULONGLONG offset, chunk, total_chunks;
    PARSER parser;
    DWORD err = ERROR_SUCCESS;
    BOOL page_error = FALSE;

    lg.proc = log;
    lg.user = user;

    if (!path || !result) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    ZeroMemory(result, sizeof *result);
    ZeroMemory(&parser, sizeof parser);
    parser.line = 1;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);

    GetSystemInfo(&si);
    result->alloc_granularity = si.dwAllocationGranularity;
    if (chunk_mb == 0)
        chunk_mb = DEFAULT_CHUNK_MB;
    if (chunk_mb > MAX_CHUNK_MB)
        chunk_mb = MAX_CHUNK_MB;
    chunk = (ULONGLONG)chunk_mb * 1024 * 1024;
    chunk = (chunk + si.dwAllocationGranularity - 1) / si.dwAllocationGranularity *
            si.dwAllocationGranularity; /* round up */
    result->chunk_size = (DWORD)chunk;
    dlog(&lg, L"[DLL] Гранулярность выделения: %lu Б, размер страницы: %lu Б",
         (unsigned long)si.dwAllocationGranularity, (unsigned long)si.dwPageSize);
    dlog(&lg, L"[DLL] Размер окна отображения: %lu МБ = %lu Б (кратно %lu)",
         (unsigned long)chunk_mb, (unsigned long)chunk, (unsigned long)si.dwAllocationGranularity);

    /* no FILE_SHARE_WRITE so nobody changes the file under us;
         * SEQUENTIAL_SCAN makes the cache manager read ahead */
    file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                       FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        err = GetLastError();
        dlog(&lg, L"[DLL] CreateFileW(\"%ls\") - ошибка %lu", path, (unsigned long)err);
        goto done;
    }
    if (!GetFileSizeEx(file, &size)) {
        err = GetLastError();
        dlog(&lg, L"[DLL] GetFileSizeEx - ошибка %lu", (unsigned long)err);
        goto done;
    }
    result->file_size = (ULONGLONG)size.QuadPart;
    total_chunks = (result->file_size + chunk - 1) / chunk;
    dlog(&lg, L"[DLL] Файл открыт: %ls", path);
    dlog(&lg, L"[DLL] Размер файла: %llu Б (%.2f ГБ), окон потребуется: %llu",
         (unsigned long long)result->file_size, (double)result->file_size / (1024.0 * 1024 * 1024),
         (unsigned long long)total_chunks);

    if (result->file_size == 0) {
        dlog(&lg, L"[DLL] Файл пуст - отображать нечего (CreateFileMapping не принимает пустые файлы)");
        goto done;
    }

    /* 0,0 = whole file. The mapping object itself doesn't use RAM */
    mapping = CreateFileMappingW(file, NULL, PAGE_READONLY, 0, 0, NULL);
    if (!mapping) {
        err = GetLastError();
        dlog(&lg, L"[DLL] CreateFileMappingW - ошибка %lu", (unsigned long)err);
        goto done;
    }
    dlog(&lg, L"[DLL] CreateFileMappingW: объект проекции создан (PAGE_READONLY), handle=%p",
         (void *)mapping);

    for (offset = 0; offset < result->file_size; offset += chunk) {
        ULONGLONG remain = result->file_size - offset;
        SIZE_T view_len = (SIZE_T)(remain < chunk ? remain : chunk);
        const unsigned char *view;

        /* offset goes as two DWORDs, the high one is non-zero past 4 GB */
        view = (const unsigned char *)MapViewOfFile(mapping, FILE_MAP_READ,
                                                    (DWORD)(offset >> 32),
                                                    (DWORD)(offset & 0xFFFFFFFFu), view_len);
        if (!view) {
            err = GetLastError();
            dlog(&lg, L"[DLL] MapViewOfFile(смещение %llu) - ошибка %lu",
                 (unsigned long long)offset, (unsigned long)err);
            goto done;
        }

        GUARDED_BEGIN
        parse_block(&parser, view, view_len, result);
        GUARDED_END

        UnmapViewOfFile(view);
        result->chunks++;

        if (page_error) {
            err = ERROR_READ_FAULT;
            dlog(&lg, L"[DLL] EXCEPTION_IN_PAGE_ERROR: ошибка чтения страницы файла в окне %lu",
                 (unsigned long)result->chunks);
            goto done;
        }

        dlog(&lg,
             L"[DLL] Окно %lu/%llu: смещение 0x%09llX (hi=%lu lo=0x%08lX), %lu Б, адрес %p -> "
             L"освобождено; строк: %llu; максимум: строка %llu (%ld %ld %ld)",
             (unsigned long)result->chunks, (unsigned long long)total_chunks,
             (unsigned long long)offset, (unsigned long)(offset >> 32),
             (unsigned long)(offset & 0xFFFFFFFFu), (unsigned long)view_len, (const void *)view,
             (unsigned long long)(parser.line - 1), (unsigned long long)result->line,
             (long)result->x, (long)result->y, (long)result->z);
    }

    /* last line without \n */
    if (parser.nonempty || parser.in_num || parser.sign)
        parser_finish_line(&parser, result);
    result->lines_total = parser.line - 1;

done:
    if (mapping)
        CloseHandle(mapping);
    if (file != INVALID_HANDLE_VALUE)
        CloseHandle(file);

    QueryPerformanceCounter(&t1);
    result->elapsed_ms = (DWORD)((t1.QuadPart - t0.QuadPart) * 1000 / freq.QuadPart);

    if (err != ERROR_SUCCESS) {
        SetLastError(err);
        return FALSE;
    }
    dlog(&lg, L"[DLL] Готово: строк %llu (корректных %llu, с ошибками %llu), окон %lu, %lu мс",
         (unsigned long long)result->lines_total, (unsigned long long)result->lines_valid,
         (unsigned long long)result->lines_bad, (unsigned long)result->chunks,
         (unsigned long)result->elapsed_ms);
    SetLastError(ERROR_SUCCESS);
    return TRUE;
}

/* Runs under the loader lock, so nothing fancy here. We don't need
 * thread attach/detach notifications either. */
BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved)
{
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH)
        DisableThreadLibraryCalls(inst);
    return TRUE;
}
