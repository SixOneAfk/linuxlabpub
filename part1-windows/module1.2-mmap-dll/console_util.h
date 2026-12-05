/*
 * console_util.h - console output for the client and the generator.
 * Same trick as in 1.1: WriteConsoleW for a real console, UTF-8 + WriteFile
 * when redirected. Everything is static, include it from one .c file only.
 */
#ifndef CONSOLE_UTIL_H
#define CONSOLE_UTIL_H

#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <wchar.h>

static HANDLE g_con_out;
static BOOL   g_con_is_console;

static void con_init(void)
{
    DWORD mode;
    g_con_out = GetStdHandle(STD_OUTPUT_HANDLE);
    g_con_is_console = GetConsoleMode(g_con_out, &mode);
}

static void con_write(const wchar_t *s, int len)
{
    DWORD written;
    if (len <= 0)
        return;
    if (g_con_is_console) {
        WriteConsoleW(g_con_out, s, (DWORD)len, &written, NULL);
    } else {
        char buf[8192];
        int n = WideCharToMultiByte(CP_UTF8, 0, s, len, buf, (int)sizeof buf, NULL, NULL);
        if (n > 0)
            WriteFile(g_con_out, buf, (DWORD)n, &written, NULL);
    }
}

/* wprintf replacement, up to 2047 chars */
static void out(const wchar_t *fmt, ...)
{
    wchar_t buf[2048];
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = vswprintf(buf, sizeof buf / sizeof buf[0], fmt, ap);
    va_end(ap);
    if (n < 0) { /* truncated, print what we have */
        buf[sizeof buf / sizeof buf[0] - 1] = L'\0';
        n = (int)wcslen(buf);
    }
    con_write(buf, n);
}

static void out_error(const wchar_t *what, DWORD err)
{
    wchar_t *msg = NULL;
    size_t len;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                       FORMAT_MESSAGE_IGNORE_INSERTS,
                   NULL, err, 0, (LPWSTR)&msg, 0, NULL);
    if (msg) {
        len = wcslen(msg);
        while (len > 0 && (msg[len - 1] == L'\r' || msg[len - 1] == L'\n' || msg[len - 1] == L'.'))
            msg[--len] = L'\0';
    }
    out(L"[ERROR] %ls: code %lu - %ls\n", what, (unsigned long)err, msg ? msg : L"no description");
    if (msg)
        LocalFree(msg);
}

#endif /* CONSOLE_UTIL_H */
