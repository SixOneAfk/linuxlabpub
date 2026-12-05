/*
 * ============================================================================
 *  coordproc.dll — Модуль 1.2: обработка больших файлов через виртуальную память
 * ============================================================================
 *
 *  Задача: в текстовом файле произвольного размера (> 2 ГБ) каждая строка —
 *  "x y z" (три целых). Найти точку, наиболее удалённую от (0,0,0), и вернуть
 *  номер её строки.
 *
 *  Как это сделано:
 *    1. CreateFileW открывает файл только для чтения.
 *    2. CreateFileMappingW создаёт объект «проекция файла» на весь файл.
 *       Это не выделяет оперативную память — это лишь объект ядра (секция),
 *       описывающий, что страницы памяти будут заполняться из файла.
 *    3. Файл просматривается окнами по chunk байт: MapViewOfFile отображает
 *       окно в адресное пространство процесса, мы читаем байты как обычный
 *       массив, затем UnmapViewOfFile освобождает адреса. Страницы подгружаются
 *       с диска диспетчером памяти по первому обращению (page fault).
 *       В каждый момент отображено не больше chunk байт, поэтому ни адресное
 *       пространство, ни рабочий набор процесса не растут вместе с файлом.
 *    4. Смещение окна обязано быть кратно гранулярности выделения
 *       (SYSTEM_INFO.dwAllocationGranularity, обычно 64 КБ) — иначе
 *       MapViewOfFile вернёт ERROR_MAPPED_ALIGNMENT. Поэтому размер окна
 *       округляется вверх до кратного гранулярности, и все смещения
 *       0, chunk, 2·chunk, ... автоматически выровнены.
 *    5. Разбор строк — конечный автомат, состояние которого сохраняется
 *       между окнами. Строка, разрезанная границей окна, дочитывается в
 *       следующем окне без копирования и без перекрытия окон.
 *
 *  Расстояние сравнивается по квадрату x²+y²+z² в 64-битных целых:
 *  для int32 максимум 3·(2^31)^2 ≈ 1,38·10^19 < 2^64 — переполнения нет,
 *  sqrt и погрешности double не нужны.
 *
 *  Сборка:
 *    MSVC : cl /nologo /W4 /utf-8 /LD coordproc.c /link /DEF:coordproc.def
 *    MinGW: gcc -O2 -Wall -shared -o coordproc.dll coordproc.c coordproc.def
 *               -Wl,--out-implib,libcoordproc.a
 * ============================================================================
 */

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
/* MinGW: стандартный printf-движок (поддержка %llu на любом msvcrt). */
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
 * Ошибка чтения отображённой страницы (диск отказал, сетевой файл пропал,
 * файл усекли другим процессом) приходит не кодом возврата, а исключением
 * EXCEPTION_IN_PAGE_ERROR при обращении к памяти. В MSVC его ловим через
 * структурную обработку исключений (__try/__except). MinGW gcc не
 * поддерживает __try, там блок выполняется без защиты.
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

/* ------------------------------------------------------------------------- */
/*  Лог через функцию обратного вызова клиента                               */
/* ------------------------------------------------------------------------- */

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

/* ------------------------------------------------------------------------- */
/*  Потоковый разбор строк "x y z"                                           */
/* ------------------------------------------------------------------------- */
/*
 * Состояние разбора живёт между вызовами parse_block, поэтому граница окна
 * может пройти где угодно — посреди числа, между \r и \n и т.д.
 *
 * Правила формата:
 *   - числа разделяются пробелами/табуляциями, строки — \n (\r игнорируется);
 *   - число: необязательный знак +/- и цифры, диапазон int32;
 *   - строка корректна, если в ней ровно три числа;
 *   - пустые строки допустимы и пропускаются;
 *   - всё остальное — «плохая» строка (считается в lines_bad).
 */
typedef struct {
    ULONGLONG line;      /* номер текущей строки, с 1           */
    int       field;     /* сколько чисел уже прочитано в строке */
    int       in_num;    /* сейчас внутри числа (были цифры)     */
    int       sign;      /* встретился знак, ждём цифру          */
    int       neg;       /* число отрицательное                  */
    int       bad;       /* в строке ошибка формата              */
    int       nonempty;  /* в строке есть хоть что-то кроме пробелов */
    ULONGLONG acc;       /* модуль текущего числа                */
    LONGLONG  v[3];      /* прочитанные числа                    */
} PARSER;

static void parser_finish_number(PARSER *p)
{
    if (p->sign && !p->in_num)
        p->bad = 1; /* одинокий '-' */
    if (p->in_num) {
        if ((!p->neg && p->acc > 2147483647ULL) || (p->neg && p->acc > 2147483648ULL))
            p->bad = 1; /* вне диапазона int32 */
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
            /* |v| ≤ 2^31 ⇒ v² ≤ 2^62, сумма трёх < 2^64 — помещается в ULONGLONG. */
            ULONGLONG d = (ULONGLONG)(p->v[0] * p->v[0]) + (ULONGLONG)(p->v[1] * p->v[1]) +
                          (ULONGLONG)(p->v[2] * p->v[2]);
            r->lines_valid++;
            if (r->line == 0 || d > r->dist_sq) { /* строго больше ⇒ при равенстве — первая */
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

/* Разбор очередного окна. Каждый байт просматривается ровно один раз. */
static void parse_block(PARSER *p, const unsigned char *data, SIZE_T len, COORD_RESULT *r)
{
    const unsigned char *s = data, *end = data + len;
    for (; s < end; s++) {
        unsigned c = *s;
        if (c - '0' <= 9u) { /* цифра (беззнаковое сравнение — один переход) */
            if (p->field >= 3 && !p->in_num)
                p->bad = 1; /* четвёртое число */
            p->in_num = 1;
            p->nonempty = 1;
            if (p->acc <= 2147483648ULL) /* дальше копить бессмысленно — уже переполнение */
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

/* ------------------------------------------------------------------------- */
/*  Экспортируемые функции                                                   */
/* ------------------------------------------------------------------------- */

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

    /* --- 1. Гранулярность и размер окна ---------------------------------- */
    GetSystemInfo(&si);
    result->alloc_granularity = si.dwAllocationGranularity;
    if (chunk_mb == 0)
        chunk_mb = DEFAULT_CHUNK_MB;
    if (chunk_mb > MAX_CHUNK_MB)
        chunk_mb = MAX_CHUNK_MB;
    chunk = (ULONGLONG)chunk_mb * 1024 * 1024;
    chunk = (chunk + si.dwAllocationGranularity - 1) / si.dwAllocationGranularity *
            si.dwAllocationGranularity; /* округление вверх до кратного */
    result->chunk_size = (DWORD)chunk;
    dlog(&lg, L"[DLL] Гранулярность выделения: %lu Б, размер страницы: %lu Б",
         (unsigned long)si.dwAllocationGranularity, (unsigned long)si.dwPageSize);
    dlog(&lg, L"[DLL] Размер окна отображения: %lu МБ = %lu Б (кратно %lu)",
         (unsigned long)chunk_mb, (unsigned long)chunk, (unsigned long)si.dwAllocationGranularity);

    /* --- 2. Открываем файл ------------------------------------------------ */
    /* FILE_SHARE_READ: другие могут читать, но не писать — содержимое не
     * изменится под нами. FILE_FLAG_SEQUENTIAL_SCAN подсказывает кэш-менеджеру
     * читать с опережением. */
    file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                       FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        err = GetLastError();
        dlog(&lg, L"[DLL] CreateFileW(\"%ls\") — ошибка %lu", path, (unsigned long)err);
        goto done;
    }
    if (!GetFileSizeEx(file, &size)) {
        err = GetLastError();
        dlog(&lg, L"[DLL] GetFileSizeEx — ошибка %lu", (unsigned long)err);
        goto done;
    }
    result->file_size = (ULONGLONG)size.QuadPart;
    total_chunks = (result->file_size + chunk - 1) / chunk;
    dlog(&lg, L"[DLL] Файл открыт: %ls", path);
    dlog(&lg, L"[DLL] Размер файла: %llu Б (%.2f ГБ), окон потребуется: %llu",
         (unsigned long long)result->file_size, (double)result->file_size / (1024.0 * 1024 * 1024),
         (unsigned long long)total_chunks);

    if (result->file_size == 0) {
        dlog(&lg, L"[DLL] Файл пуст — отображать нечего (CreateFileMapping не принимает пустые файлы)");
        goto done;
    }

    /* --- 3. Объект проекции на весь файл ---------------------------------- */
    /* Размер 0,0 = «весь файл». Объект не занимает ОЗУ: память выделяется
     * только под отображённые и реально прочитанные страницы. */
    mapping = CreateFileMappingW(file, NULL, PAGE_READONLY, 0, 0, NULL);
    if (!mapping) {
        err = GetLastError();
        dlog(&lg, L"[DLL] CreateFileMappingW — ошибка %lu", (unsigned long)err);
        goto done;
    }
    dlog(&lg, L"[DLL] CreateFileMappingW: объект проекции создан (PAGE_READONLY), handle=%p",
         (void *)mapping);

    /* --- 4. Проход окнами -------------------------------------------------- */
    for (offset = 0; offset < result->file_size; offset += chunk) {
        ULONGLONG remain = result->file_size - offset;
        SIZE_T view_len = (SIZE_T)(remain < chunk ? remain : chunk);
        const unsigned char *view;

        /* Смещение передаётся двумя DWORD: старшая и младшая части.
         * Для файлов > 4 ГБ старшая часть ненулевая. */
        view = (const unsigned char *)MapViewOfFile(mapping, FILE_MAP_READ,
                                                    (DWORD)(offset >> 32),
                                                    (DWORD)(offset & 0xFFFFFFFFu), view_len);
        if (!view) {
            err = GetLastError();
            dlog(&lg, L"[DLL] MapViewOfFile(смещение %llu) — ошибка %lu",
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
             L"[DLL] Окно %lu/%llu: смещение 0x%09llX (hi=%lu lo=0x%08lX), %lu Б, адрес %p → "
             L"освобождено; строк: %llu; максимум: строка %llu (%ld %ld %ld)",
             (unsigned long)result->chunks, (unsigned long long)total_chunks,
             (unsigned long long)offset, (unsigned long)(offset >> 32),
             (unsigned long)(offset & 0xFFFFFFFFu), (unsigned long)view_len, (const void *)view,
             (unsigned long long)(parser.line - 1), (unsigned long long)result->line,
             (long)result->x, (long)result->y, (long)result->z);
    }

    /* Последняя строка без завершающего \n. */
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

/*
 * DllMain вызывается загрузчиком под его внутренней блокировкой (loader lock),
 * поэтому здесь нельзя загружать другие DLL, создавать потоки и т.п.
 * Библиотеке не нужна инициализация, а уведомления о создании и завершении
 * потоков отключаем — это лишняя работа для каждого потока процесса.
 */
BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved)
{
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH)
        DisableThreadLibraryCalls(inst);
    return TRUE;
}
