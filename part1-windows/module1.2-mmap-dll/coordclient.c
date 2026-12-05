/*
 * ============================================================================
 *  coordclient.exe — клиент библиотеки coordproc.dll (Модуль 1.2)
 * ============================================================================
 *
 *  Загружает DLL явно (LoadLibraryExW + GetProcAddress), вызывает
 *  FindFarthestPoint и подробно логирует весь процесс:
 *    - PID, путь к DLL, базовый адрес загрузки, адреса функций, версия;
 *    - каждое сообщение DLL с отметкой времени и текущим рабочим набором
 *      процесса (сколько физической памяти он занимает) — видно, что
 *      память не растёт вместе с размером файла;
 *    - итог: номер строки, координаты, расстояние, скорость обработки.
 *
 *  Запуск:
 *    coordclient.exe [файл] [--chunk МБ] [--dll путь] [--expect N]
 *      файл      — по умолчанию Coordinates.dat
 *      --chunk   — размер окна отображения в МБ (по умолчанию 64)
 *      --dll     — явный путь к DLL (по умолчанию coordproc.dll рядом с .exe)
 *      --expect  — ожидаемый номер строки; при несовпадении код выхода 3
 *
 *  Сборка:
 *    MSVC : cl /nologo /W4 /utf-8 coordclient.c
 *    MinGW: gcc -municode -O2 -Wall -o coordclient.exe coordclient.c
 *  (импортная библиотека coordproc.lib не нужна — DLL загружается явно)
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
#define __USE_MINGW_ANSI_STDIO 1
#define PSAPI_VERSION 2 /* GetProcessMemoryInfo → K32GetProcessMemoryInfo из kernel32 */

#include <windows.h>
#include <psapi.h>
#include <math.h>
#include <stdlib.h>
#include <wchar.h>

#include "console_util.h"
#include "coordproc.h"

/* LOAD_LIBRARY_SEARCH_* есть в SDK Windows 8+; для старых заголовков. */
#ifndef LOAD_LIBRARY_SEARCH_APPLICATION_DIR
#define LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR    0x00000100
#define LOAD_LIBRARY_SEARCH_APPLICATION_DIR 0x00000200
#define LOAD_LIBRARY_SEARCH_SYSTEM32        0x00000800
#endif

static LARGE_INTEGER g_t0, g_freq;

/* Текущий рабочий набор процесса, МБ. */
static double working_set_mb(SIZE_T *peak)
{
    PROCESS_MEMORY_COUNTERS pmc;
    pmc.cb = sizeof pmc;
    if (!K32GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof pmc))
        return -1;
    if (peak)
        *peak = pmc.PeakWorkingSetSize;
    return (double)pmc.WorkingSetSize / (1024.0 * 1024);
}

static double elapsed_ms(void)
{
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (double)(t.QuadPart - g_t0.QuadPart) * 1000.0 / (double)g_freq.QuadPart;
}

/* Обратный вызов, который получает сообщения из DLL. */
static void CALLBACK on_dll_log(const wchar_t *message, void *user)
{
    (void)user;
    out(L"[%9.1f мс | RAM %6.1f МБ] %ls\n", elapsed_ms(), working_set_mb(NULL), message);
}

static void usage(void)
{
    out(L"coordclient.exe [файл] [--chunk МБ] [--dll путь] [--expect N]\n");
}

int wmain(int argc, wchar_t **argv)
{
    const wchar_t *file = L"Coordinates.dat";
    const wchar_t *dll_arg = NULL;
    DWORD chunk_mb = 64;
    ULONGLONG expect = 0;
    wchar_t dll_path[MAX_PATH * 4], file_full[MAX_PATH * 4];
    HMODULE dll;
    PFN_CoordProcGetVersion pGetVersion;
    PFN_FindFarthestPoint pFind;
    COORD_RESULT r;
    DWORD ver;
    SIZE_T peak = 0;
    BOOL ok;
    int i;

    con_init();
    QueryPerformanceFrequency(&g_freq);
    QueryPerformanceCounter(&g_t0);

    for (i = 1; i < argc; i++) {
        if (!wcscmp(argv[i], L"--chunk") && i + 1 < argc)
            chunk_mb = (DWORD)wcstoul(argv[++i], NULL, 10);
        else if (!wcscmp(argv[i], L"--dll") && i + 1 < argc)
            dll_arg = argv[++i];
        else if (!wcscmp(argv[i], L"--expect") && i + 1 < argc)
            expect = _wcstoui64(argv[++i], NULL, 10);
        else if (!wcscmp(argv[i], L"--help") || !wcscmp(argv[i], L"/?")) {
            usage();
            return 0;
        } else
            file = argv[i];
    }
    GetFullPathNameW(file, sizeof file_full / sizeof file_full[0], file_full, NULL);

    out(L"=== Клиент coordproc.dll ===\n");
    out(L"PID процесса    : %lu\n", (unsigned long)GetCurrentProcessId());
    out(L"Файл данных     : %ls\n", file_full);
    out(L"Окно отображения: %lu МБ\n", (unsigned long)chunk_mb);
    out(L"RAM при старте  : %.1f МБ\n\n", working_set_mb(NULL));

    /* ---------------- 1. Явная загрузка DLL ---------------- */
    /*
     * Порядок поиска ограничен папкой приложения и System32. Текущая папка,
     * PATH и прочие места из стандартного порядка поиска исключены — так
     * нельзя подсунуть чужую coordproc.dll (DLL hijacking).
     * Флаги LOAD_LIBRARY_SEARCH_* есть с Windows 8 (в Windows 7 — с
     * обновлением KB2533623). Если система их не знает, LoadLibraryExW
     * вернёт ERROR_INVALID_PARAMETER — тогда загружаем по полному пути
     * к папке приложения.
     */
    if (dll_arg) {
        GetFullPathNameW(dll_arg, sizeof dll_path / sizeof dll_path[0], dll_path, NULL);
        out(L"[1] LoadLibraryExW(\"%ls\", LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | SYSTEM32)\n",
            dll_path);
        dll = LoadLibraryExW(dll_path, NULL,
                             LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!dll && GetLastError() == ERROR_INVALID_PARAMETER)
            dll = LoadLibraryW(dll_path);
    } else {
        out(L"[1] LoadLibraryExW(\"coordproc.dll\", LOAD_LIBRARY_SEARCH_APPLICATION_DIR | "
            L"SYSTEM32)\n");
        dll = LoadLibraryExW(L"coordproc.dll", NULL,
                             LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!dll && GetLastError() == ERROR_INVALID_PARAMETER) {
            wchar_t *slash;
            GetModuleFileNameW(NULL, dll_path, sizeof dll_path / sizeof dll_path[0]);
            slash = wcsrchr(dll_path, L'\\');
            if (slash)
                wcscpy(slash + 1, L"coordproc.dll");
            dll = LoadLibraryW(dll_path);
        }
    }
    if (!dll) {
        out_error(L"LoadLibraryExW", GetLastError());
        out(L"    Положите coordproc.dll рядом с coordclient.exe или укажите --dll путь\n");
        return 1;
    }
    GetModuleFileNameW(dll, dll_path, sizeof dll_path / sizeof dll_path[0]);
    out(L"    загружена     : %ls\n", dll_path);
    out(L"    базовый адрес : %p (HMODULE = адрес, куда спроецирован образ DLL)\n", (void *)dll);

    /* ---------------- 2. Поиск функций ---------------- */
    /* Приведение через (void *) убирает предупреждение о несовместимых
     * типах указателей на функции (FARPROC → конкретный тип). */
    pGetVersion = (PFN_CoordProcGetVersion)(void *)GetProcAddress(dll, "CoordProcGetVersion");
    pFind = (PFN_FindFarthestPoint)(void *)GetProcAddress(dll, "FindFarthestPoint");
    out(L"[2] GetProcAddress\n");
    out(L"    CoordProcGetVersion : %p\n", (void *)pGetVersion);
    out(L"    FindFarthestPoint   : %p\n", (void *)pFind);
    if (!pGetVersion || !pFind) {
        out_error(L"GetProcAddress", GetLastError());
        FreeLibrary(dll);
        return 1;
    }

    /* ---------------- 3. Проверка версии интерфейса ---------------- */
    ver = pGetVersion();
    out(L"[3] Версия DLL: %lu.%lu, клиент собран для %d.%d\n", (unsigned long)(ver >> 16),
        (unsigned long)(ver & 0xFFFF), COORDPROC_VERSION_MAJOR, COORDPROC_VERSION_MINOR);
    if ((ver >> 16) != COORDPROC_VERSION_MAJOR) {
        out(L"[ОШИБКА] Несовместимая основная версия DLL\n");
        FreeLibrary(dll);
        return 1;
    }

    /* ---------------- 4. Вызов обработки ---------------- */
    out(L"[4] Вызов FindFarthestPoint...\n\n");
    ok = pFind(file_full, chunk_mb, on_dll_log, NULL, &r);
    if (!ok) {
        DWORD err = GetLastError();
        out(L"\n");
        out_error(L"FindFarthestPoint", err);
        FreeLibrary(dll);
        return 1;
    }
    working_set_mb(&peak);

    /* ---------------- 5. Результат ---------------- */
    out(L"\n=============== РЕЗУЛЬТАТ ===============\n");
    if (r.line == 0) {
        out(L"В файле нет ни одной корректной строки \"x y z\".\n");
    } else {
        out(L"Самая удалённая от (0,0,0) точка:\n");
        out(L"  строка       : %llu\n", r.line);
        out(L"  координаты   : x=%ld y=%ld z=%ld\n", (long)r.x, (long)r.y, (long)r.z);
        out(L"  x²+y²+z²     : %llu\n", r.dist_sq);
        out(L"  расстояние   : %.3f\n", sqrt((double)r.dist_sq));
    }
    out(L"Статистика:\n");
    out(L"  размер файла : %llu Б (%.2f ГБ)\n", r.file_size,
        (double)r.file_size / (1024.0 * 1024 * 1024));
    out(L"  строк        : %llu (корректных %llu, с ошибками %llu)\n", r.lines_total,
        r.lines_valid, r.lines_bad);
    out(L"  окно         : %lu Б, гранулярность %lu Б, вызовов MapViewOfFile: %lu\n",
        (unsigned long)r.chunk_size, (unsigned long)r.alloc_granularity, (unsigned long)r.chunks);
    out(L"  время        : %lu мс, скорость %.0f МБ/с\n", (unsigned long)r.elapsed_ms,
        r.elapsed_ms ? (double)r.file_size / (1024.0 * 1024) / (r.elapsed_ms / 1000.0) : 0.0);
    out(L"  пик RAM      : %.1f МБ при размере файла %.1f МБ\n", (double)peak / (1024.0 * 1024),
        (double)r.file_size / (1024.0 * 1024));

    /* ---------------- 6. Выгрузка ---------------- */
    FreeLibrary(dll);
    out(L"[6] FreeLibrary — DLL выгружена\n");

    if (expect) {
        if (r.line == expect) {
            out(L"ПРОВЕРКА: OK — строка совпала с ожидаемой (%llu)\n", expect);
        } else {
            out(L"ПРОВЕРКА: ОШИБКА — ожидалась строка %llu, получена %llu\n", expect, r.line);
            return 3;
        }
    }
    return 0;
}
