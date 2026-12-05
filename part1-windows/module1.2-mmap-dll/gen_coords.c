/*
 * ============================================================================
 *  gen_coords.exe — генератор тестового файла Coordinates.dat (Модуль 1.2)
 * ============================================================================
 *
 *  Пишет текстовый файл, где каждая строка — "x y z\r\n", три случайных
 *  целых в диапазоне [-R, R]. По умолчанию 2100 МБ (> 2 ГБ), R = 1 000 000.
 *
 *  Чтобы результат DLL можно было проверить, в случайную строку K
 *  подкладывается «контрольная» точка (2R, -2R, 2R). Она заведомо дальше
 *  любой случайной точки. Номер K печатается в конце, в том числе
 *  в машиночитаемой строке EXPECTED_LINE=K.
 *
 *  Запуск:
 *    gen_coords.exe [файл] [--size МБ] [--seed N] [--range R] [--no-plant]
 *
 *  Запись идёт большими блоками (8 МБ) через WriteFile: при последовательной
 *  записи это быстрее всего, а отображение в память для создания файла
 *  потребовало бы заранее знать его точный размер.
 *
 *  Сборка:
 *    MSVC : cl /nologo /W4 /utf-8 gen_coords.c
 *    MinGW: gcc -municode -O2 -Wall -o gen_coords.exe gen_coords.c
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

#include <windows.h>
#include <stdlib.h>
#include <wchar.h>

#include "console_util.h"

#define BUF_SIZE (8u * 1024 * 1024)

/* xorshift64* — быстрый генератор с периодом 2^64−1. rand() не подходит:
 * его RAND_MAX в MSVC всего 32767. */
static ULONGLONG g_rng;

static ULONGLONG rng_next(void)
{
    g_rng ^= g_rng >> 12;
    g_rng ^= g_rng << 25;
    g_rng ^= g_rng >> 27;
    return g_rng * 2685821657736338717ULL;
}

/* Равномерно (с пренебрежимым смещением) в [-r, r]. */
static long rng_range(long r)
{
    return (long)(rng_next() % (ULONGLONG)(2 * (LONGLONG)r + 1)) - r;
}

/* Быстрая запись целого в буфер без sprintf. */
static char *put_int(char *p, long v)
{
    char tmp[12];
    int n = 0;
    unsigned long u;
    if (v < 0) {
        *p++ = '-';
        u = 0UL - (unsigned long)v;
    } else {
        u = (unsigned long)v;
    }
    do {
        tmp[n++] = (char)('0' + u % 10);
        u /= 10;
    } while (u);
    while (n)
        *p++ = tmp[--n];
    return p;
}

static char *put_line(char *p, long x, long y, long z)
{
    p = put_int(p, x);
    *p++ = ' ';
    p = put_int(p, y);
    *p++ = ' ';
    p = put_int(p, z);
    *p++ = '\r';
    *p++ = '\n';
    return p;
}

int wmain(int argc, wchar_t **argv)
{
    const wchar_t *path = L"Coordinates.dat";
    wchar_t full[MAX_PATH * 4];
    ULONGLONG size_mb = 2100, target, written = 0, lines = 0, plant_line = 0, next_report;
    ULONGLONG seed = 0;
    long range = 1000000;
    BOOL plant = TRUE;
    HANDLE f;
    char *buf, *p;
    ULARGE_INTEGER free_bytes;
    LARGE_INTEGER t0, t1, freq;
    int i;

    con_init();

    for (i = 1; i < argc; i++) {
        if (!wcscmp(argv[i], L"--size") && i + 1 < argc)
            size_mb = _wcstoui64(argv[++i], NULL, 10);
        else if (!wcscmp(argv[i], L"--seed") && i + 1 < argc)
            seed = _wcstoui64(argv[++i], NULL, 10);
        else if (!wcscmp(argv[i], L"--range") && i + 1 < argc)
            range = wcstol(argv[++i], NULL, 10);
        else if (!wcscmp(argv[i], L"--no-plant"))
            plant = FALSE;
        else if (!wcscmp(argv[i], L"--help") || !wcscmp(argv[i], L"/?")) {
            out(L"gen_coords.exe [файл] [--size МБ] [--seed N] [--range R] [--no-plant]\n"
                L"  по умолчанию: Coordinates.dat, 2100 МБ, R = 1000000\n");
            return 0;
        } else
            path = argv[i];
    }
    if (size_mb == 0 || range < 1 || range > 500000000) {
        out(L"Неверные параметры: --size > 0, 1 <= --range <= 500000000\n");
        return 2;
    }
    if (seed == 0) {
        LARGE_INTEGER c;
        QueryPerformanceCounter(&c);
        seed = (ULONGLONG)c.QuadPart ^ ((ULONGLONG)GetCurrentProcessId() << 32);
    }
    g_rng = seed ? seed : 88172645463325252ULL;
    target = size_mb * 1024 * 1024;

    GetFullPathNameW(path, sizeof full / sizeof full[0], full, NULL);
    out(L"=== Генератор Coordinates.dat ===\n");
    out(L"Файл       : %ls\n", full);
    out(L"Размер     : %llu МБ (%llu Б)\n", size_mb, target);
    out(L"Диапазон   : [-%ld, %ld], seed = %llu\n", range, range, seed);

    /* Проверяем место на диске заранее, а не после 2 ГБ записи. */
    {
        wchar_t root[MAX_PATH * 4];
        if (GetVolumePathNameW(full, root, sizeof root / sizeof root[0]) &&
            GetDiskFreeSpaceExW(root, &free_bytes, NULL, NULL)) {
            out(L"Свободно на %ls: %.1f ГБ\n", root,
                (double)free_bytes.QuadPart / (1024.0 * 1024 * 1024));
            if (free_bytes.QuadPart < target + 64 * 1024 * 1024) {
                out(L"[ОШИБКА] Недостаточно места на диске.\n");
                return 1;
            }
        }
    }

    /* Оцениваем среднюю длину строки на выборке, чтобы выбрать номер
     * контрольной строки гарантированно внутри файла (в первых 90%). */
    if (plant) {
        ULONGLONG saved = g_rng, sample_bytes = 0, est_lines;
        char line[64];
        for (i = 0; i < 4096; i++) {
            long x = rng_range(range), y = rng_range(range), z = rng_range(range);
            sample_bytes += (ULONGLONG)(put_line(line, x, y, z) - line);
        }
        g_rng = saved;
        est_lines = target * 4096 / sample_bytes;
        plant_line = 1 + rng_next() % (est_lines * 9 / 10);
        out(L"Контрольная точка (%ld %ld %ld) будет в строке %llu\n", 2 * range, -2 * range,
            2 * range, plant_line);
    }

    buf = (char *)VirtualAlloc(NULL, BUF_SIZE, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!buf) {
        out_error(L"VirtualAlloc", GetLastError());
        return 1;
    }

    f = CreateFileW(full, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                    FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (f == INVALID_HANDLE_VALUE) {
        out_error(L"CreateFileW", GetLastError());
        VirtualFree(buf, 0, MEM_RELEASE);
        return 1;
    }

    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);
    next_report = 256ULL * 1024 * 1024;
    p = buf;

    while (written + (ULONGLONG)(p - buf) < target) {
        lines++;
        if (lines == plant_line)
            p = put_line(p, 2 * range, -2 * range, 2 * range);
        else {
            long x = rng_range(range), y = rng_range(range), z = rng_range(range);
            p = put_line(p, x, y, z);
        }
        if ((size_t)(p - buf) > BUF_SIZE - 64) { /* буфер почти полон — сбрасываем */
            DWORD w;
            if (!WriteFile(f, buf, (DWORD)(p - buf), &w, NULL) || w != (DWORD)(p - buf)) {
                out_error(L"WriteFile", GetLastError());
                CloseHandle(f);
                VirtualFree(buf, 0, MEM_RELEASE);
                return 1;
            }
            written += w;
            p = buf;
            if (written >= next_report) {
                double sec;
                QueryPerformanceCounter(&t1);
                sec = (double)(t1.QuadPart - t0.QuadPart) / (double)freq.QuadPart;
                out(L"  записано %5llu МБ, строк %llu, %.0f МБ/с\n", written >> 20, lines,
                    sec > 0 ? (double)(written >> 20) / sec : 0.0);
                next_report += 256ULL * 1024 * 1024;
            }
        }
    }
    if (p > buf) {
        DWORD w;
        if (!WriteFile(f, buf, (DWORD)(p - buf), &w, NULL)) {
            out_error(L"WriteFile", GetLastError());
            CloseHandle(f);
            VirtualFree(buf, 0, MEM_RELEASE);
            return 1;
        }
        written += w;
    }
    CloseHandle(f);
    VirtualFree(buf, 0, MEM_RELEASE);
    QueryPerformanceCounter(&t1);

    out(L"\nГотово: %llu Б (%.2f ГБ), строк %llu, за %.1f с\n", written,
        (double)written / (1024.0 * 1024 * 1024), lines,
        (double)(t1.QuadPart - t0.QuadPart) / (double)freq.QuadPart);
    if (plant) {
        ULONGLONG d = 3ULL * (ULONGLONG)(2 * (LONGLONG)range) * (ULONGLONG)(2 * (LONGLONG)range);
        out(L"Самая удалённая точка: строка %llu, (%ld %ld %ld), x²+y²+z² = %llu\n", plant_line,
            2 * range, -2 * range, 2 * range, d);
        out(L"EXPECTED_LINE=%llu\n", plant_line);
    }
    return 0;
}
