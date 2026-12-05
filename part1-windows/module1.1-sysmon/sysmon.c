/*
 * ============================================================================
 *  Модуль 1.1 — Системный монитор и файловый навигатор (Windows, чистый WinAPI)
 * ============================================================================
 *
 *  Что делает программа:
 *    1. Собирает и выводит системную информацию:
 *         - название, версия, сборка и выпуск ОС, архитектура;
 *         - имя компьютера (NetBIOS и DNS), имя пользователя;
 *         - процессоры, размер страницы, гранулярность выделения памяти, ОЗУ;
 *         - системное (UTC) и локальное время, часовой пояс, время работы;
 *         - список логических дисков: тип, файловая система, метка, серийный
 *           номер, размер кластера, флаги тома, свободное/общее место.
 *    2. Интерактивный файловый навигатор: выбор диска, переход по папкам,
 *       вывод содержимого (FindFirstFileExW / FindNextFileW) с атрибутами,
 *       размерами и датами, подробные сведения о файле.
 *    3. Сохраняет и загружает настройки в реестре:
 *         HKEY_CURRENT_USER\Software\OSLab\SysMon
 *           LastPath   (REG_SZ)    — последняя открытая папка
 *           ShowHidden (REG_DWORD) — показывать скрытые файлы (0/1)
 *           SortMode   (REG_DWORD) — 0 = имя, 1 = размер, 2 = дата
 *           PageSize   (REG_DWORD) — строк на странице списка (5..500)
 *
 *  Используется только WinAPI (kernel32 + advapi32) и стандартная библиотека C
 *  для форматирования строк. Вся работа со строками — в UTF-16 (W-версии
 *  функций), поэтому корректно отображаются имена файлов на любом языке.
 *
 *  Сборка (подробнее — в README.md рядом):
 *    MSVC  : cl /nologo /W4 /utf-8 sysmon.c advapi32.lib
 *    MinGW : gcc -municode -O2 -Wall -o sysmon.exe sysmon.c -ladvapi32
 *
 *  Запуск:
 *    sysmon.exe              — интерактивный режим
 *    sysmon.exe --info       — только системная информация и диски
 *    sysmon.exe --list ПУТЬ  — вывести содержимое папки и выйти
 *    sysmon.exe --help       — справка
 * ============================================================================
 */

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif

/* Минимальная версия — Windows 7: нужны FindExInfoBasic,
 * FIND_FIRST_EX_LARGE_FETCH, RegGetValueW, RegDeleteTreeW. */
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#define WIN32_LEAN_AND_MEAN
/* MSVC иначе предупреждает о wcscpy/wcscat: размеры буферов здесь контролируются вручную. */
#define _CRT_SECURE_NO_WARNINGS

#include <windows.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>

#ifdef _MSC_VER
#pragma comment(lib, "advapi32.lib") /* Reg*, GetUserNameW */
#endif

/* ------------------------------------------------------------------------- */
/*  Константы                                                                */
/* ------------------------------------------------------------------------- */

#define PATH_CAP      4096                 /* длина буфера пути в символах   */
#define LINE_CAP      4096                 /* длина строки ввода             */
#define REG_KEY_PATH  L"Software\\OSLab\\SysMon"
#define REG_KEY_PARENT L"Software\\OSLab"

enum { SORT_NAME = 0, SORT_SIZE = 1, SORT_DATE = 2, SORT_COUNT = 3 };
enum { MODE_DRIVES = 0, MODE_DIR = 1 };

/* ------------------------------------------------------------------------- */
/*  Глобальное состояние                                                     */
/* ------------------------------------------------------------------------- */

/* Пользовательские настройки (то, что хранится в реестре). */
typedef struct {
    wchar_t last_path[PATH_CAP];
    DWORD   show_hidden;
    DWORD   sort_mode;
    DWORD   page_size;
} Config;

static Config g_cfg;

/* Консоль. */
static HANDLE g_out, g_in;
static BOOL   g_out_is_console, g_in_is_console;
static BOOL   g_in_eof;

/* Список дисков (не больше 26 букв A..Z). */
static wchar_t g_drives[26][4];
static int     g_drive_count;

/* Содержимое текущей папки. */
static WIN32_FIND_DATAW *g_entries;
static size_t            g_entry_count, g_entry_cap;

/* Навигатор. */
static int     g_mode = MODE_DRIVES;
static wchar_t g_cur[PATH_CAP];   /* текущая папка (без завершающего '\', кроме корня) */
static size_t  g_page;            /* номер страницы списка, с нуля */

/* ========================================================================= */
/*  1. Ввод-вывод в консоль                                                  */
/* ========================================================================= */
/*
 * printf/wprintf в консоли Windows зависят от кодовой страницы (866/1251/65001)
 * и режима CRT, из-за чего кириллица и прочие символы часто превращаются в
 * «кракозябры». Поэтому:
 *   - если вывод идёт в настоящую консоль — пишем UTF-16 напрямую через
 *     WriteConsoleW (кодовая страница вообще не участвует);
 *   - если вывод перенаправлен в файл/канал (sysmon.exe > log.txt) —
 *     WriteConsoleW не работает, поэтому переводим текст в UTF-8
 *     (WideCharToMultiByte) и пишем через WriteFile.
 * Признак «это консоль» — успешный вызов GetConsoleMode для дескриптора.
 * Аналогично для ввода: ReadConsoleW или ReadFile + MultiByteToWideChar.
 */

static void console_init(void)
{
    DWORD mode;
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);
    g_in  = GetStdHandle(STD_INPUT_HANDLE);
    g_out_is_console = GetConsoleMode(g_out, &mode);
    g_in_is_console  = GetConsoleMode(g_in, &mode);
    if (g_out_is_console)
        SetConsoleTitleW(L"SysMon — системный монитор и файловый навигатор");
}

static void con_write(const wchar_t *s, size_t len)
{
    DWORD written;
    if (len == 0)
        return;
    if (g_out_is_console) {
        WriteConsoleW(g_out, s, (DWORD)len, &written, NULL);
        return;
    }
    {
        int need = WideCharToMultiByte(CP_UTF8, 0, s, (int)len, NULL, 0, NULL, NULL);
        char stack_buf[2048];
        char *buf;
        if (need <= 0)
            return;
        buf = (need <= (int)sizeof stack_buf) ? stack_buf : (char *)malloc((size_t)need);
        if (!buf)
            return;
        WideCharToMultiByte(CP_UTF8, 0, s, (int)len, buf, need, NULL, NULL);
        WriteFile(g_out, buf, (DWORD)need, &written, NULL);
        if (buf != stack_buf)
            free(buf);
    }
}

/* Аналог wprintf. Сначала считаем нужную длину (_vscwprintf),
 * затем форматируем в буфер подходящего размера — без обрезки. */
static void out(const wchar_t *fmt, ...)
{
    va_list ap, ap2;
    wchar_t stack_buf[1024];
    wchar_t *buf;
    int need;

    va_start(ap, fmt);
    va_copy(ap2, ap);
    need = _vscwprintf(fmt, ap);
    va_end(ap);
    if (need < 0) {
        va_end(ap2);
        return;
    }
    buf = (need < 1024) ? stack_buf : (wchar_t *)malloc(((size_t)need + 1) * sizeof(wchar_t));
    if (buf) {
        vswprintf(buf, (size_t)need + 1, fmt, ap2);
        con_write(buf, (size_t)need);
        if (buf != stack_buf)
            free(buf);
    }
    va_end(ap2);
}

/* Читает одну строку. Возвращает FALSE при конце ввода. */
static BOOL read_line(wchar_t *buf, size_t cap)
{
    size_t n;
    buf[0] = L'\0';
    if (g_in_eof)
        return FALSE;

    if (g_in_is_console) {
        DWORD got = 0;
        if (!ReadConsoleW(g_in, buf, (DWORD)(cap - 1), &got, NULL) || got == 0) {
            g_in_eof = TRUE;
            return FALSE;
        }
        buf[got] = L'\0';
    } else {
        /* Ввод из файла/канала: читаем байты до '\n', считаем их UTF-8. */
        char line[LINE_CAP];
        DWORD i = 0, got = 0;
        char c;
        BOOL any = FALSE;
        while (i < sizeof line - 1) {
            if (!ReadFile(g_in, &c, 1, &got, NULL) || got == 0)
                break;
            any = TRUE;
            if (c == '\n')
                break;
            line[i++] = c;
        }
        if (!any) {
            g_in_eof = TRUE;
            return FALSE;
        }
        n = (size_t)MultiByteToWideChar(CP_UTF8, 0, line, (int)i, buf, (int)(cap - 1));
        buf[n] = L'\0';
    }

    /* Убираем \r\n и пробелы по краям. */
    n = wcslen(buf);
    while (n > 0 && iswspace(buf[n - 1]))
        buf[--n] = L'\0';
    if (buf[0] && iswspace(buf[0])) {
        size_t skip = 0;
        while (buf[skip] && iswspace(buf[skip]))
            skip++;
        memmove(buf, buf + skip, (wcslen(buf + skip) + 1) * sizeof(wchar_t));
    }
    if (!g_in_is_console)
        out(L"%ls\n", buf); /* эхо, чтобы в логе было видно введённую команду */
    return TRUE;
}

/* Печать ошибки WinAPI с текстом от системы (FormatMessageW). */
static void print_error(const wchar_t *what, DWORD err)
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
    out(L"  [ошибка] %ls: код %lu — %ls\n", what, (unsigned long)err, msg ? msg : L"нет описания");
    if (msg)
        LocalFree(msg);
}

/* ========================================================================= */
/*  2. Форматирование                                                        */
/* ========================================================================= */

/* Размер в байтах → «12.3 ГБ». */
static const wchar_t *fmt_size(ULONGLONG bytes, wchar_t *buf, size_t cap)
{
    static const wchar_t *units[] = {L"Б", L"КБ", L"МБ", L"ГБ", L"ТБ", L"ПБ"};
    double v = (double)bytes;
    int u = 0;
    while (v >= 1024.0 && u < 5) {
        v /= 1024.0;
        u++;
    }
    if (u == 0)
        swprintf(buf, cap, L"%u %ls", (unsigned)bytes, units[0]);
    else
        swprintf(buf, cap, L"%.1f %ls", v, units[u]);
    return buf;
}

/* Целое с разделителями разрядов: 1234567 → «1 234 567». */
static const wchar_t *fmt_thousands(ULONGLONG v, wchar_t *buf, size_t cap)
{
    wchar_t tmp[32];
    int len = 0, i, j = 0;
    do {
        tmp[len++] = (wchar_t)(L'0' + (int)(v % 10));
        v /= 10;
    } while (v && len < 31);
    for (i = len - 1; i >= 0 && (size_t)j + 2 < cap; i--) {
        buf[j++] = tmp[i];
        if (i > 0 && i % 3 == 0)
            buf[j++] = L' ';
    }
    buf[j] = L'\0';
    return buf;
}

static const wchar_t *weekday_ru(WORD d)
{
    static const wchar_t *names[] = {L"Вс", L"Пн", L"Вт", L"Ср", L"Чт", L"Пт", L"Сб"};
    return d < 7 ? names[d] : L"??";
}

static void fmt_systemtime(const SYSTEMTIME *t, wchar_t *buf, size_t cap)
{
    swprintf(buf, cap, L"%ls %02u.%02u.%04u %02u:%02u:%02u.%03u", weekday_ru(t->wDayOfWeek),
             t->wDay, t->wMonth, t->wYear, t->wHour, t->wMinute, t->wSecond, t->wMilliseconds);
}

/* FILETIME (UTC, интервалы по 100 нс с 1601 г.) → локальная дата-время. */
static void fmt_filetime(const FILETIME *ft, wchar_t *buf, size_t cap)
{
    SYSTEMTIME utc, loc;
    if ((ft->dwHighDateTime == 0 && ft->dwLowDateTime == 0) ||
        !FileTimeToSystemTime(ft, &utc) ||
        !SystemTimeToTzSpecificLocalTime(NULL, &utc, &loc)) {
        swprintf(buf, cap, L"%ls", L"—");
        return;
    }
    swprintf(buf, cap, L"%02u.%02u.%04u %02u:%02u", loc.wDay, loc.wMonth, loc.wYear, loc.wHour,
             loc.wMinute);
}

/* Атрибуты файла → строка фиксированной ширины, например «D-H----L-». */
static void fmt_attrs(DWORD a, wchar_t *buf)
{
    buf[0] = (a & FILE_ATTRIBUTE_DIRECTORY)     ? L'D' : L'-';
    buf[1] = (a & FILE_ATTRIBUTE_READONLY)      ? L'R' : L'-';
    buf[2] = (a & FILE_ATTRIBUTE_HIDDEN)        ? L'H' : L'-';
    buf[3] = (a & FILE_ATTRIBUTE_SYSTEM)        ? L'S' : L'-';
    buf[4] = (a & FILE_ATTRIBUTE_ARCHIVE)       ? L'A' : L'-';
    buf[5] = (a & FILE_ATTRIBUTE_COMPRESSED)    ? L'C' : L'-';
    buf[6] = (a & FILE_ATTRIBUTE_ENCRYPTED)     ? L'E' : L'-';
    buf[7] = (a & FILE_ATTRIBUTE_REPARSE_POINT) ? L'L' : L'-';
    buf[8] = (a & FILE_ATTRIBUTE_SPARSE_FILE)   ? L'P' : L'-';
    buf[9] = L'\0';
}

static ULONGLONG fd_size(const WIN32_FIND_DATAW *fd)
{
    return ((ULONGLONG)fd->nFileSizeHigh << 32) | fd->nFileSizeLow;
}

static ULONGLONG ft_value(const FILETIME *ft)
{
    return ((ULONGLONG)ft->dwHighDateTime << 32) | ft->dwLowDateTime;
}

/* ========================================================================= */
/*  3. Настройки в реестре                                                   */
/* ========================================================================= */
/*
 * Почему реестр, а не файл конфигурации — подробно в README.md. Кратко:
 *   - HKCU доступен на запись любому пользователю без прав администратора
 *     и автоматически свой у каждого пользователя;
 *   - значения типизированы (REG_SZ, REG_DWORD) — не нужен парсер;
 *   - запись одного значения атомарна: при сбое не останется «полуфайла»;
 *   - RegGetValueW сама проверяет тип и гарантирует завершающий ноль строки.
 */

static void config_defaults(Config *c)
{
    c->last_path[0] = L'\0';
    c->show_hidden = 0;
    c->sort_mode = SORT_NAME;
    c->page_size = 40;
}

static void reg_get_dword(HKEY key, const wchar_t *name, DWORD *dst, DWORD lo, DWORD hi)
{
    DWORD v, cb = sizeof v;
    LSTATUS st = RegGetValueW(key, NULL, name, RRF_RT_REG_DWORD, NULL, &v, &cb);
    if (st == ERROR_SUCCESS && v >= lo && v <= hi)
        *dst = v;
}

static void config_load(Config *c)
{
    HKEY key;
    DWORD cb;
    LSTATUS st;

    config_defaults(c);
    st = RegOpenKeyExW(HKEY_CURRENT_USER, REG_KEY_PATH, 0, KEY_QUERY_VALUE, &key);
    if (st == ERROR_FILE_NOT_FOUND) {
        out(L"[реестр] Ключ HKCU\\%ls не найден — первый запуск, настройки по умолчанию.\n",
            REG_KEY_PATH);
        return;
    }
    if (st != ERROR_SUCCESS) {
        print_error(L"RegOpenKeyExW", (DWORD)st);
        return;
    }

    cb = sizeof c->last_path;
    st = RegGetValueW(key, NULL, L"LastPath", RRF_RT_REG_SZ, NULL, c->last_path, &cb);
    if (st != ERROR_SUCCESS)
        c->last_path[0] = L'\0';

    reg_get_dword(key, L"ShowHidden", &c->show_hidden, 0, 1);
    reg_get_dword(key, L"SortMode", &c->sort_mode, 0, SORT_COUNT - 1);
    reg_get_dword(key, L"PageSize", &c->page_size, 5, 500);
    RegCloseKey(key);

    out(L"[реестр] Настройки загружены из HKCU\\%ls\n", REG_KEY_PATH);
    out(L"         LastPath=\"%ls\" ShowHidden=%lu SortMode=%lu PageSize=%lu\n", c->last_path,
        (unsigned long)c->show_hidden, (unsigned long)c->sort_mode, (unsigned long)c->page_size);
}

static void config_save(const Config *c)
{
    HKEY key;
    DWORD disp;
    LSTATUS st;

    /* RegCreateKeyExW открывает ключ, а если его нет — создаёт. */
    st = RegCreateKeyExW(HKEY_CURRENT_USER, REG_KEY_PATH, 0, NULL, REG_OPTION_NON_VOLATILE,
                         KEY_SET_VALUE, NULL, &key, &disp);
    if (st != ERROR_SUCCESS) {
        print_error(L"RegCreateKeyExW", (DWORD)st);
        return;
    }
    st = RegSetValueExW(key, L"LastPath", 0, REG_SZ, (const BYTE *)c->last_path,
                        (DWORD)((wcslen(c->last_path) + 1) * sizeof(wchar_t)));
    if (st == ERROR_SUCCESS)
        st = RegSetValueExW(key, L"ShowHidden", 0, REG_DWORD, (const BYTE *)&c->show_hidden,
                            sizeof(DWORD));
    if (st == ERROR_SUCCESS)
        st = RegSetValueExW(key, L"SortMode", 0, REG_DWORD, (const BYTE *)&c->sort_mode,
                            sizeof(DWORD));
    if (st == ERROR_SUCCESS)
        st = RegSetValueExW(key, L"PageSize", 0, REG_DWORD, (const BYTE *)&c->page_size,
                            sizeof(DWORD));
    if (st != ERROR_SUCCESS)
        print_error(L"RegSetValueExW", (DWORD)st);
    RegCloseKey(key);
}

static void config_reset(Config *c)
{
    LSTATUS st = RegDeleteTreeW(HKEY_CURRENT_USER, REG_KEY_PATH);
    if (st != ERROR_SUCCESS && st != ERROR_FILE_NOT_FOUND) {
        print_error(L"RegDeleteTreeW", (DWORD)st);
        return;
    }
    /* Родительский ключ удаляем, только если он пуст (иначе RegDeleteKeyW вернёт ошибку). */
    RegDeleteKeyW(HKEY_CURRENT_USER, REG_KEY_PARENT);
    config_defaults(c);
    out(L"[реестр] Ключ HKCU\\%ls удалён, настройки сброшены.\n", REG_KEY_PATH);
}

/* ========================================================================= */
/*  4. Системная информация                                                  */
/* ========================================================================= */

/* Строковое значение из HKLM (только чтение). */
static BOOL reg_hklm_string(const wchar_t *subkey, const wchar_t *name, wchar_t *buf, DWORD cap)
{
    DWORD cb = cap * sizeof(wchar_t);
    buf[0] = L'\0';
    return RegGetValueW(HKEY_LOCAL_MACHINE, subkey, name, RRF_RT_REG_SZ, NULL, buf, &cb) ==
           ERROR_SUCCESS;
}

/*
 * Точная версия ОС.
 * GetVersionExW начиная с Windows 8.1 «врёт»: без манифеста приложения
 * возвращает 6.2 (Windows 8). Поэтому берём RtlGetVersion из ntdll.dll
 * (документированная функция, всегда возвращает настоящие числа).
 * Её нет в заголовках user-mode SDK как импорт, поэтому — через
 * GetModuleHandleW + GetProcAddress.
 */
typedef LONG(WINAPI *RtlGetVersion_t)(PRTL_OSVERSIONINFOW);

static void get_os_version(RTL_OSVERSIONINFOW *v)
{
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    RtlGetVersion_t fn = NULL;
    ZeroMemory(v, sizeof *v);
    v->dwOSVersionInfoSize = sizeof *v;
    if (ntdll)
        fn = (RtlGetVersion_t)(void *)GetProcAddress(ntdll, "RtlGetVersion");
    if (fn)
        fn(v);
}

static const wchar_t *arch_name(WORD a)
{
    switch (a) {
    case PROCESSOR_ARCHITECTURE_AMD64: return L"x64 (AMD64)";
    case PROCESSOR_ARCHITECTURE_INTEL: return L"x86";
    case PROCESSOR_ARCHITECTURE_ARM:   return L"ARM";
#ifdef PROCESSOR_ARCHITECTURE_ARM64
    case PROCESSOR_ARCHITECTURE_ARM64: return L"ARM64";
#endif
    case PROCESSOR_ARCHITECTURE_IA64:  return L"Itanium";
    default:                           return L"неизвестно";
    }
}

static void print_system_info(void)
{
    static const wchar_t *CV = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
    RTL_OSVERSIONINFOW ver;
    SYSTEM_INFO si;
    MEMORYSTATUSEX ms;
    SYSTEMTIME st_utc, st_loc;
    DYNAMIC_TIME_ZONE_INFORMATION tz;
    wchar_t product[256], edition[128], display[64], tmp[512], s1[64], s2[64];
    DWORD ubr = 0, cb, n;
    LONG bias;
    DWORD tzid;
    ULONGLONG up;

    out(L"\n================ СИСТЕМНАЯ ИНФОРМАЦИЯ ================\n");

    /* --- ОС --- */
    get_os_version(&ver);
    if (!reg_hklm_string(CV, L"ProductName", product, 256))
        swprintf(product, 256, L"%ls", L"Windows");
    /* В реестре Windows 11 до сих пор пишет «Windows 10» — признак 11-й: сборка >= 22000. */
    if (ver.dwBuildNumber >= 22000 && wcsncmp(product, L"Windows 10", 10) == 0)
        product[9] = L'1';
    if (!reg_hklm_string(CV, L"DisplayVersion", display, 64))
        reg_hklm_string(CV, L"ReleaseId", display, 64); /* до 20H2 был ReleaseId */
    reg_hklm_string(CV, L"EditionID", edition, 128);
    cb = sizeof ubr;
    RegGetValueW(HKEY_LOCAL_MACHINE, CV, L"UBR", RRF_RT_REG_DWORD, NULL, &ubr, &cb);

    GetNativeSystemInfo(&si); /* «Native» — честная архитектура даже для 32-бит процесса в WOW64 */

    out(L"\n[ОС]\n");
    out(L"  Название            : %ls\n", product);
    out(L"  Редакция            : %ls\n", edition[0] ? edition : L"—");
    out(L"  Версия ядра         : %lu.%lu, сборка %lu.%lu\n", (unsigned long)ver.dwMajorVersion,
        (unsigned long)ver.dwMinorVersion, (unsigned long)ver.dwBuildNumber, (unsigned long)ubr);
    out(L"  Выпуск              : %ls\n", display[0] ? display : L"—");
    out(L"  Архитектура         : %ls\n", arch_name(si.wProcessorArchitecture));

    /* --- Компьютер и пользователь --- */
    out(L"\n[Компьютер]\n");
    n = 256;
    if (GetComputerNameW(tmp, &n))
        out(L"  Имя (NetBIOS)       : %ls\n", tmp);
    else
        print_error(L"GetComputerNameW", GetLastError());
    n = 256;
    if (GetComputerNameExW(ComputerNameDnsFullyQualified, tmp, &n))
        out(L"  Имя (DNS, полное)   : %ls\n", tmp);
    n = 256;
    if (GetUserNameW(tmp, &n))
        out(L"  Пользователь        : %ls\n", tmp);
    out(L"  Логических CPU      : %lu\n", (unsigned long)si.dwNumberOfProcessors);
    out(L"  Размер страницы     : %lu Б\n", (unsigned long)si.dwPageSize);
    out(L"  Гранулярность выдел.: %lu Б (кратность адресов VirtualAlloc/MapViewOfFile)\n",
        (unsigned long)si.dwAllocationGranularity);

    ms.dwLength = sizeof ms;
    if (GlobalMemoryStatusEx(&ms)) {
        out(L"  ОЗУ                 : свободно %ls из %ls (загрузка %lu%%)\n",
            fmt_size(ms.ullAvailPhys, s1, 64), fmt_size(ms.ullTotalPhys, s2, 64),
            (unsigned long)ms.dwMemoryLoad);
        out(L"  Файл подкачки+ОЗУ   : свободно %ls из %ls\n", fmt_size(ms.ullAvailPageFile, s1, 64),
            fmt_size(ms.ullTotalPageFile, s2, 64));
    }
    up = GetTickCount64() / 1000;
    out(L"  Время работы        : %u д %02u:%02u:%02u\n", (unsigned)(up / 86400),
        (unsigned)(up / 3600 % 24), (unsigned)(up / 60 % 60), (unsigned)(up % 60));

    /* --- Время --- */
    GetSystemTime(&st_utc); /* UTC */
    GetLocalTime(&st_loc);  /* с учётом часового пояса и летнего времени */
    tzid = GetDynamicTimeZoneInformation(&tz);
    bias = tz.Bias + (tzid == TIME_ZONE_ID_DAYLIGHT ? tz.DaylightBias : tz.StandardBias);
    bias = -bias; /* Bias = UTC − local, нам нужно local − UTC */

    out(L"\n[Время]\n");
    fmt_systemtime(&st_utc, tmp, 512);
    out(L"  Системное (UTC)     : %ls\n", tmp);
    fmt_systemtime(&st_loc, tmp, 512);
    out(L"  Локальное           : %ls\n", tmp);
    out(L"  Часовой пояс        : %ls, UTC%lc%02ld:%02ld, летнее время %ls\n",
        tz.TimeZoneKeyName[0] ? tz.TimeZoneKeyName : tz.StandardName, bias < 0 ? L'-' : L'+',
        (long)(labs(bias) / 60), (long)(labs(bias) % 60),
        tzid == TIME_ZONE_ID_DAYLIGHT ? L"действует" : L"не действует");
}

/* ========================================================================= */
/*  5. Логические диски                                                      */
/* ========================================================================= */

static const wchar_t *drive_type_name(UINT t)
{
    switch (t) {
    case DRIVE_REMOVABLE:   return L"съёмный";
    case DRIVE_FIXED:       return L"жёсткий";
    case DRIVE_REMOTE:      return L"сетевой";
    case DRIVE_CDROM:       return L"CD/DVD";
    case DRIVE_RAMDISK:     return L"RAM-диск";
    case DRIVE_NO_ROOT_DIR: return L"нет корня";
    default:                return L"неизвестно";
    }
}

/* Обновляет g_drives через GetLogicalDriveStringsW. */
static void refresh_drives(void)
{
    wchar_t buf[26 * 4 + 1];
    const wchar_t *p;
    DWORD len = GetLogicalDriveStringsW((DWORD)(sizeof buf / sizeof buf[0]), buf);
    g_drive_count = 0;
    if (len == 0 || len > sizeof buf / sizeof buf[0]) {
        print_error(L"GetLogicalDriveStringsW", GetLastError());
        return;
    }
    /* Формат буфера: "C:\\\0D:\\\0\0" — строки подряд, в конце двойной ноль. */
    for (p = buf; *p && g_drive_count < 26; p += wcslen(p) + 1) {
        wcsncpy(g_drives[g_drive_count], p, 3);
        g_drives[g_drive_count][3] = L'\0';
        g_drive_count++;
    }
}

static void print_volume_flags(DWORD f)
{
    out(L"      флаги тома: ");
    if (f & FILE_CASE_SENSITIVE_SEARCH)  out(L"регистрозависимые имена; ");
    if (f & FILE_UNICODE_ON_DISK)        out(L"Unicode-имена; ");
    if (f & FILE_PERSISTENT_ACLS)        out(L"ACL (права NTFS); ");
    if (f & FILE_FILE_COMPRESSION)       out(L"сжатие; ");
    if (f & FILE_SUPPORTS_ENCRYPTION)    out(L"шифрование EFS; ");
    if (f & FILE_VOLUME_QUOTAS)          out(L"квоты; ");
    if (f & FILE_SUPPORTS_SPARSE_FILES)  out(L"разреженные файлы; ");
    if (f & FILE_SUPPORTS_REPARSE_POINTS) out(L"точки повторного анализа; ");
#ifdef FILE_SUPPORTS_HARD_LINKS
    if (f & FILE_SUPPORTS_HARD_LINKS)    out(L"жёсткие ссылки; ");
#endif
    if (f & FILE_READ_ONLY_VOLUME)       out(L"ТОЛЬКО ЧТЕНИЕ; ");
    out(L"\n");
}

static void print_drives(BOOL detailed)
{
    int i;
    DWORD mask = GetLogicalDrives(); /* битовая маска: бит 0 = A:, бит 2 = C: ... */

    refresh_drives();
    out(L"\n================ ЛОГИЧЕСКИЕ ДИСКИ ================\n");
    out(L"Битовая маска GetLogicalDrives(): 0x%08lX, найдено дисков: %d\n\n", (unsigned long)mask,
        g_drive_count);
    out(L"  #  Диск  Тип         ФС      Метка             Свободно      Всего   Занято\n");
    out(L"  -- ----  ----------  ------  ----------------  ----------  ----------  ------\n");

    for (i = 0; i < g_drive_count; i++) {
        const wchar_t *root = g_drives[i];
        UINT type = GetDriveTypeW(root);
        wchar_t label[MAX_PATH + 1] = L"", fs[MAX_PATH + 1] = L"";
        wchar_t s_free[32], s_total[32];
        DWORD serial = 0, maxcomp = 0, flags = 0;
        ULARGE_INTEGER free_caller, total, total_free;
        DWORD spc = 0, bps = 0, fc = 0, tc = 0;
        BOOL vol_ok, space_ok;

        /* Для пустого CD-привода/кардридера вернётся ERROR_NOT_READY —
         * благодаря SetErrorMode(SEM_FAILCRITICALERRORS) без диалога «Вставьте диск». */
        vol_ok = GetVolumeInformationW(root, label, MAX_PATH + 1, &serial, &maxcomp, &flags, fs,
                                       MAX_PATH + 1);
        space_ok = GetDiskFreeSpaceExW(root, &free_caller, &total, &total_free);

        if (!vol_ok) {
            DWORD err = GetLastError();
            out(L"  %-2d %-4ls  %-10ls  %ls\n", i + 1, root, drive_type_name(type),
                err == ERROR_NOT_READY ? L"(устройство не готово / нет носителя)"
                                       : L"(нет доступа к тому)");
            continue;
        }
        if (space_ok) {
            unsigned used = total.QuadPart
                                ? (unsigned)(100.0 * (double)(total.QuadPart - total_free.QuadPart) /
                                             (double)total.QuadPart + 0.5)
                                : 0;
            out(L"  %-2d %-4ls  %-10ls  %-6ls  %-16.16ls  %10ls  %10ls  %5u%%\n", i + 1, root,
                drive_type_name(type), fs, label[0] ? label : L"(без метки)",
                fmt_size(free_caller.QuadPart, s_free, 32), fmt_size(total.QuadPart, s_total, 32),
                used);
        } else {
            out(L"  %-2d %-4ls  %-10ls  %-6ls  %-16.16ls  (размер недоступен)\n", i + 1, root,
                drive_type_name(type), fs, label[0] ? label : L"(без метки)");
        }

        if (detailed) {
            out(L"      серийный номер тома: %04lX-%04lX, макс. длина имени: %lu симв.",
                (unsigned long)(serial >> 16), (unsigned long)(serial & 0xFFFF),
                (unsigned long)maxcomp);
            if (GetDiskFreeSpaceW(root, &spc, &bps, &fc, &tc))
                out(L", кластер: %lu Б (%lu сект. × %lu Б)", (unsigned long)(spc * bps),
                    (unsigned long)spc, (unsigned long)bps);
            out(L"\n");
            if (space_ok && free_caller.QuadPart != total_free.QuadPart) {
                wchar_t s3[32];
                out(L"      свободно всего: %ls (вам доступно меньше из-за квот)\n",
                    fmt_size(total_free.QuadPart, s3, 32));
            }
            print_volume_flags(flags);
        }
    }
}

/* ========================================================================= */
/*  6. Пути                                                                  */
/* ========================================================================= */

static BOOL is_dir_path(const wchar_t *p)
{
    DWORD a = GetFileAttributesW(p);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

/* Убирает завершающий '\' (кроме корня вида "C:\" и "\\server\share\"). */
static void strip_trailing_slash(wchar_t *p)
{
    wchar_t root[PATH_CAP];
    size_t n = wcslen(p);
    if (n <= 3)
        return;
    if (GetVolumePathNameW(p, root, PATH_CAP) && _wcsicmp(root, p) == 0)
        return; /* это корень тома — оставляем как есть */
    while (n > 3 && p[n - 1] == L'\\')
        p[--n] = L'\0';
}

/* Является ли путь корнем тома (C:\, \\server\share\, точка монтирования). */
static BOOL is_volume_root(const wchar_t *p)
{
    wchar_t root[PATH_CAP], tmp[PATH_CAP];
    size_t n;
    if (!GetVolumePathNameW(p, root, PATH_CAP))
        return wcslen(p) <= 3;
    swprintf(tmp, PATH_CAP, L"%ls", p);
    n = wcslen(tmp);
    if (n && tmp[n - 1] != L'\\' && n + 1 < PATH_CAP) {
        tmp[n] = L'\\';
        tmp[n + 1] = L'\0';
    }
    return _wcsicmp(root, tmp) == 0;
}

/* Склеивает dir + "\" + name. */
static void join_path(const wchar_t *dir, const wchar_t *name, wchar_t *res, size_t cap)
{
    size_t n = wcslen(dir);
    if (n && dir[n - 1] == L'\\')
        swprintf(res, cap, L"%ls%ls", dir, name);
    else
        swprintf(res, cap, L"%ls\\%ls", dir, name);
}

/*
 * Строит шаблон поиска "<папка>\*" для FindFirstFileExW.
 * Если путь длиннее MAX_PATH (260), добавляем префикс "\\?\" —
 * он отключает разбор пути и снимает ограничение длины.
 */
static void make_search_pattern(const wchar_t *dir, wchar_t *res, size_t cap)
{
    wchar_t joined[PATH_CAP];
    join_path(dir, L"*", joined, PATH_CAP);
    if (wcslen(joined) >= MAX_PATH && wcsncmp(joined, L"\\\\?\\", 4) != 0) {
        if (joined[0] == L'\\' && joined[1] == L'\\')
            swprintf(res, cap, L"\\\\?\\UNC\\%ls", joined + 2); /* \\srv\share → \\?\UNC\srv\share */
        else
            swprintf(res, cap, L"\\\\?\\%ls", joined);
    } else {
        swprintf(res, cap, L"%ls", joined);
    }
}

/* Абсолютный ли путь: "C:..." или "\\..." */
static BOOL is_absolute(const wchar_t *p)
{
    return (iswalpha(p[0]) && p[1] == L':') || (p[0] == L'\\' && p[1] == L'\\');
}

/* ========================================================================= */
/*  7. Чтение каталога                                                       */
/* ========================================================================= */

static int cmp_entries(const void *pa, const void *pb)
{
    const WIN32_FIND_DATAW *a = (const WIN32_FIND_DATAW *)pa;
    const WIN32_FIND_DATAW *b = (const WIN32_FIND_DATAW *)pb;
    BOOL da = (a->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    BOOL db = (b->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    if (da != db)
        return da ? -1 : 1; /* папки всегда сверху */
    if (g_cfg.sort_mode == SORT_SIZE) {
        ULONGLONG sa = fd_size(a), sb = fd_size(b);
        if (sa != sb)
            return sa > sb ? -1 : 1; /* по убыванию */
    } else if (g_cfg.sort_mode == SORT_DATE) {
        ULONGLONG ta = ft_value(&a->ftLastWriteTime), tb = ft_value(&b->ftLastWriteTime);
        if (ta != tb)
            return ta > tb ? -1 : 1; /* новые сверху */
    }
    return lstrcmpiW(a->cFileName, b->cFileName); /* по алфавиту с учётом языка */
}

static const wchar_t *sort_name(DWORD m)
{
    return m == SORT_SIZE ? L"по размеру" : m == SORT_DATE ? L"по дате изменения" : L"по имени";
}

/*
 * Загружает содержимое папки в g_entries.
 * FindFirstFileExW вместо FindFirstFileW:
 *   - FindExInfoBasic  — не запрашивать короткое имя 8.3 (cAlternateFileName),
 *                        это заметно ускоряет обход больших папок;
 *   - FIND_FIRST_EX_LARGE_FETCH — система забирает записи из ФС большими
 *                        пакетами, меньше переходов в режим ядра.
 */
static BOOL load_dir(const wchar_t *dir, size_t *hidden_skipped)
{
    wchar_t pattern[PATH_CAP];
    WIN32_FIND_DATAW fd;
    HANDLE h;
    DWORD err;

    g_entry_count = 0;
    *hidden_skipped = 0;
    make_search_pattern(dir, pattern, PATH_CAP);

    h = FindFirstFileExW(pattern, FindExInfoBasic, &fd, FindExSearchNameMatch, NULL,
                         FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) {
        err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND)
            return TRUE; /* пустой корень диска — это не ошибка */
        print_error(L"FindFirstFileExW", err);
        return FALSE;
    }

    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0)
            continue;
        if (!g_cfg.show_hidden && (fd.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN)) {
            (*hidden_skipped)++;
            continue;
        }
        if (g_entry_count == g_entry_cap) {
            size_t ncap = g_entry_cap ? g_entry_cap * 2 : 256;
            WIN32_FIND_DATAW *p =
                (WIN32_FIND_DATAW *)realloc(g_entries, ncap * sizeof(WIN32_FIND_DATAW));
            if (!p) {
                out(L"  [ошибка] не хватает памяти для списка файлов\n");
                break;
            }
            g_entries = p;
            g_entry_cap = ncap;
        }
        g_entries[g_entry_count++] = fd;
    } while (FindNextFileW(h, &fd));

    err = GetLastError();
    FindClose(h);
    if (err != ERROR_NO_MORE_FILES && err != ERROR_SUCCESS)
        print_error(L"FindNextFileW", err);

    qsort(g_entries, g_entry_count, sizeof(WIN32_FIND_DATAW), cmp_entries);
    return TRUE;
}

/* Печать одной страницы списка. */
static void print_dir_page(const wchar_t *dir, size_t hidden_skipped)
{
    size_t i, from, to, pages, dirs = 0, files = 0;
    ULONGLONG total = 0;
    wchar_t attrs[16], date[32], size[32], num[32];

    for (i = 0; i < g_entry_count; i++) {
        if (g_entries[i].dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            dirs++;
        else {
            files++;
            total += fd_size(&g_entries[i]);
        }
    }
    pages = g_entry_count ? (g_entry_count + g_cfg.page_size - 1) / g_cfg.page_size : 1;
    if (g_page >= pages)
        g_page = pages - 1;
    from = g_page * g_cfg.page_size;
    to = from + g_cfg.page_size;
    if (to > g_entry_count)
        to = g_entry_count;

    out(L"\n[Папка] %ls\n", dir);
    out(L"   папок: %u, файлов: %u (%ls), сортировка %ls, скрытые %ls",
        (unsigned)dirs, (unsigned)files, fmt_size(total, size, 32), sort_name(g_cfg.sort_mode),
        g_cfg.show_hidden ? L"показаны" : L"скрыты");
    if (hidden_skipped)
        out(L" (скрыто: %u)", (unsigned)hidden_skipped);
    out(L"\n\n");

    if (g_entry_count == 0) {
        out(L"   (папка пуста)\n");
    } else {
        out(L"  %5ls  %-9ls  %-16ls  %14ls  %ls\n", L"#", L"Атрибуты", L"Изменён", L"Размер",
            L"Имя");
        for (i = from; i < to; i++) {
            const WIN32_FIND_DATAW *e = &g_entries[i];
            BOOL is_dir = (e->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            fmt_attrs(e->dwFileAttributes, attrs);
            fmt_filetime(&e->ftLastWriteTime, date, 32);
            out(L"  %5u  %-9ls  %-16ls  %14ls  %ls%ls\n", (unsigned)(i + 1), attrs, date,
                is_dir ? L"<ПАПКА>" : fmt_thousands(fd_size(e), num, 32), e->cFileName,
                is_dir ? L"\\" : L"");
        }
    }
    out(L"\n   страница %u из %u   атрибуты: D-папка R-чтение H-скрытый S-системный "
        L"A-архивный C-сжатый E-шифр. L-ссылка P-разреж.\n",
        (unsigned)(g_page + 1), (unsigned)pages);
}

/* Подробные сведения о файле/папке по номеру в списке. */
static void print_entry_details(size_t idx)
{
    const WIN32_FIND_DATAW *e = &g_entries[idx];
    wchar_t full[PATH_CAP], t[32], s[32], num[32], attrs[16];
    DWORD bin_type;
    HANDLE h;

    join_path(g_cur, e->cFileName, full, PATH_CAP);
    fmt_attrs(e->dwFileAttributes, attrs);

    out(L"\n--- Сведения ---\n");
    out(L"  Полный путь  : %ls\n", full);
    out(L"  Тип          : %ls\n",
        (e->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? L"папка" : L"файл");
    if (!(e->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
        out(L"  Размер       : %ls байт (%ls)\n", fmt_thousands(fd_size(e), num, 32),
            fmt_size(fd_size(e), s, 32));
    out(L"  Атрибуты     : %ls (0x%08lX)\n", attrs, (unsigned long)e->dwFileAttributes);
    fmt_filetime(&e->ftCreationTime, t, 32);
    out(L"  Создан       : %ls\n", t);
    fmt_filetime(&e->ftLastWriteTime, t, 32);
    out(L"  Изменён      : %ls\n", t);
    fmt_filetime(&e->ftLastAccessTime, t, 32);
    out(L"  Открыт       : %ls\n", t);

    /* GetBinaryTypeW — является ли файл исполняемым и какого типа. */
    if (!(e->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && GetBinaryTypeW(full, &bin_type)) {
        static const wchar_t *bt[] = {L"Win32 (32-бит)", L"MS-DOS", L"Win16", L"PIF", L"POSIX",
                                      L"OS/2 16-бит", L"Win64 (64-бит)"};
        out(L"  Исполняемый  : %ls\n", bin_type < 7 ? bt[bin_type] : L"да");
    }

    /* Открываем без доступа к данным (только атрибуты), чтобы узнать
     * число жёстких ссылок и идентификатор файла на томе.
     * FILE_FLAG_BACKUP_SEMANTICS нужен, чтобы можно было открыть папку. */
    h = CreateFileW(full, FILE_READ_ATTRIBUTES,
                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
                    FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        BY_HANDLE_FILE_INFORMATION bhfi;
        if (GetFileInformationByHandle(h, &bhfi)) {
            out(L"  Жёстких ссылок: %lu\n", (unsigned long)bhfi.nNumberOfLinks);
            out(L"  ID файла     : %08lX%08lX (том %08lX)\n", (unsigned long)bhfi.nFileIndexHigh,
                (unsigned long)bhfi.nFileIndexLow, (unsigned long)bhfi.dwVolumeSerialNumber);
        }
        CloseHandle(h);
    }
}

/* ========================================================================= */
/*  8. Навигатор                                                             */
/* ========================================================================= */

static void show_help(void)
{
    out(L"\nКоманды:\n"
        L"  <номер>      в списке дисков — открыть диск; в папке — войти в папку\n"
        L"               или показать сведения о файле\n"
        L"  ..           на уровень вверх (из корня диска — к списку дисков)\n"
        L"  cd <путь>    перейти по пути (абсолютному или относительному)\n"
        L"  d            список дисков\n"
        L"  di           список дисков с подробностями (кластер, серийный номер, флаги)\n"
        L"  n / p        следующая / предыдущая страница\n"
        L"  l            перерисовать текущий список\n"
        L"  i            системная информация\n"
        L"  i <номер>    сведения о файле или папке\n"
        L"  h            показать / скрыть скрытые файлы\n"
        L"  s            сменить сортировку (имя → размер → дата)\n"
        L"  k <число>    строк на странице (5..500)\n"
        L"  cfg          показать сохранённые настройки\n"
        L"  reset        удалить настройки из реестра\n"
        L"  ?            эта справка\n"
        L"  q            выход\n");
}

/* Перейти в папку; при успехе запоминает путь в реестре. */
static BOOL enter_dir(const wchar_t *path)
{
    wchar_t full[PATH_CAP];
    size_t hidden;
    DWORD n = GetFullPathNameW(path, PATH_CAP, full, NULL); /* нормализует "..", "." и "/" */
    if (n == 0 || n >= PATH_CAP) {
        print_error(L"GetFullPathNameW", GetLastError());
        return FALSE;
    }
    if (!is_dir_path(full)) {
        DWORD a = GetFileAttributesW(full);
        if (a == INVALID_FILE_ATTRIBUTES)
            print_error(full, GetLastError());
        else
            out(L"  [ошибка] %ls — это файл, а не папка\n", full);
        return FALSE;
    }
    strip_trailing_slash(full);
    if (!load_dir(full, &hidden))
        return FALSE;

    wcscpy(g_cur, full);
    g_mode = MODE_DIR;
    g_page = 0;
    print_dir_page(g_cur, hidden);

    wcscpy(g_cfg.last_path, g_cur);
    config_save(&g_cfg);
    return TRUE;
}

static void reload_current(void)
{
    size_t hidden;
    if (g_mode == MODE_DIR && load_dir(g_cur, &hidden))
        print_dir_page(g_cur, hidden);
    else if (g_mode == MODE_DRIVES)
        print_drives(FALSE);
}

static void go_up(void)
{
    wchar_t parent[PATH_CAP];
    wchar_t *slash;
    if (g_mode == MODE_DRIVES) {
        out(L"  Вы уже в списке дисков.\n");
        return;
    }
    if (is_volume_root(g_cur)) {
        g_mode = MODE_DRIVES;
        print_drives(FALSE);
        return;
    }
    wcscpy(parent, g_cur);
    slash = wcsrchr(parent, L'\\');
    if (!slash) {
        g_mode = MODE_DRIVES;
        print_drives(FALSE);
        return;
    }
    *slash = L'\0';
    if (wcslen(parent) == 2 && parent[1] == L':')
        wcscat(parent, L"\\"); /* "C:" → "C:\" (иначе это «текущая папка на C:») */
    enter_dir(parent);
}

static void cmd_cd(const wchar_t *arg)
{
    wchar_t target[PATH_CAP];
    if (!*arg) {
        out(L"  Укажите путь: cd C:\\Windows\n");
        return;
    }
    if (iswalpha(arg[0]) && arg[1] == L':' && arg[2] == L'\0') {
        swprintf(target, PATH_CAP, L"%lc:\\", arg[0]); /* "D:" → "D:\" */
    } else if (is_absolute(arg)) {
        swprintf(target, PATH_CAP, L"%ls", arg);
    } else if (g_mode == MODE_DIR) {
        if (arg[0] == L'\\') /* "\Users" → от корня текущего диска */
            swprintf(target, PATH_CAP, L"%lc:%ls", g_cur[0], arg);
        else
            join_path(g_cur, arg, target, PATH_CAP);
    } else {
        out(L"  Относительный путь возможен только внутри папки. Пример: cd C:\\Users\n");
        return;
    }
    enter_dir(target);
}

static void cmd_number(long num)
{
    if (g_mode == MODE_DRIVES) {
        if (num < 1 || num > g_drive_count) {
            out(L"  Нет диска с номером %ld\n", num);
            return;
        }
        enter_dir(g_drives[num - 1]);
        return;
    }
    if (num < 1 || (size_t)num > g_entry_count) {
        out(L"  Нет элемента с номером %ld\n", num);
        return;
    }
    if (g_entries[num - 1].dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
        wchar_t next[PATH_CAP];
        join_path(g_cur, g_entries[num - 1].cFileName, next, PATH_CAP);
        enter_dir(next);
    } else {
        print_entry_details((size_t)(num - 1));
    }
}

static void print_config(void)
{
    out(L"\nНастройки (HKCU\\%ls):\n", REG_KEY_PATH);
    out(L"  LastPath   = %ls\n", g_cfg.last_path[0] ? g_cfg.last_path : L"(не задан)");
    out(L"  ShowHidden = %lu\n", (unsigned long)g_cfg.show_hidden);
    out(L"  SortMode   = %lu (%ls)\n", (unsigned long)g_cfg.sort_mode, sort_name(g_cfg.sort_mode));
    out(L"  PageSize   = %lu\n", (unsigned long)g_cfg.page_size);
    out(L"  Проверить вручную: reg query HKCU\\%ls\n", REG_KEY_PATH);
}

static void navigator_loop(void)
{
    wchar_t line[LINE_CAP];

    /* Восстанавливаем последнюю папку, если она ещё существует. */
    if (g_cfg.last_path[0] && is_dir_path(g_cfg.last_path)) {
        out(L"\nВосстанавливаю последнюю папку из реестра: %ls\n", g_cfg.last_path);
        if (!enter_dir(g_cfg.last_path))
            g_mode = MODE_DRIVES;
    } else {
        if (g_cfg.last_path[0])
            out(L"\nСохранённая папка %ls больше не существует.\n", g_cfg.last_path);
        out(L"\nВыберите диск по номеру (? — справка).\n");
    }

    for (;;) {
        wchar_t *arg, *end;
        long num;

        out(L"\n%ls> ", g_mode == MODE_DIR ? g_cur : L"Диски");
        if (!read_line(line, LINE_CAP)) {
            out(L"\n");
            break;
        }
        if (!line[0])
            continue;

        /* Разделяем команду и аргумент. */
        arg = line;
        while (*arg && !iswspace(*arg))
            arg++;
        if (*arg) {
            *arg++ = L'\0';
            while (iswspace(*arg))
                arg++;
        }

        num = wcstol(line, &end, 10);
        if (*end == L'\0' && end != line) {
            cmd_number(num);
        } else if (!_wcsicmp(line, L"q") || !_wcsicmp(line, L"exit")) {
            break;
        } else if (!wcscmp(line, L"..")) {
            go_up();
        } else if (!_wcsicmp(line, L"cd")) {
            cmd_cd(arg);
        } else if (!_wcsicmp(line, L"d")) {
            g_mode = MODE_DRIVES;
            print_drives(FALSE);
        } else if (!_wcsicmp(line, L"di")) {
            g_mode = MODE_DRIVES;
            print_drives(TRUE);
        } else if (!_wcsicmp(line, L"n") || !_wcsicmp(line, L"p")) {
            if (g_mode != MODE_DIR)
                continue;
            if (line[0] == L'n' || line[0] == L'N')
                g_page++;
            else if (g_page > 0)
                g_page--;
            print_dir_page(g_cur, 0);
        } else if (!_wcsicmp(line, L"l")) {
            reload_current();
        } else if (!_wcsicmp(line, L"i")) {
            if (*arg) {
                num = wcstol(arg, &end, 10);
                if (g_mode == MODE_DIR && num >= 1 && (size_t)num <= g_entry_count)
                    print_entry_details((size_t)(num - 1));
                else
                    out(L"  Нет элемента с номером %ls\n", arg);
            } else {
                print_system_info();
            }
        } else if (!_wcsicmp(line, L"h")) {
            g_cfg.show_hidden = !g_cfg.show_hidden;
            config_save(&g_cfg);
            out(L"  Скрытые файлы теперь %ls (сохранено в реестр)\n",
                g_cfg.show_hidden ? L"показываются" : L"скрыты");
            reload_current();
        } else if (!_wcsicmp(line, L"s")) {
            g_cfg.sort_mode = (g_cfg.sort_mode + 1) % SORT_COUNT;
            config_save(&g_cfg);
            out(L"  Сортировка: %ls (сохранено в реестр)\n", sort_name(g_cfg.sort_mode));
            reload_current();
        } else if (!_wcsicmp(line, L"k")) {
            num = wcstol(arg, &end, 10);
            if (num < 5 || num > 500) {
                out(L"  Укажите число от 5 до 500: k 30\n");
                continue;
            }
            g_cfg.page_size = (DWORD)num;
            g_page = 0;
            config_save(&g_cfg);
            out(L"  Строк на странице: %ld (сохранено в реестр)\n", num);
            reload_current();
        } else if (!_wcsicmp(line, L"cfg")) {
            print_config();
        } else if (!_wcsicmp(line, L"reset")) {
            config_reset(&g_cfg);
        } else if (!wcscmp(line, L"?") || !_wcsicmp(line, L"help")) {
            show_help();
        } else {
            out(L"  Неизвестная команда «%ls». ? — справка.\n", line);
        }
    }
}

/* ========================================================================= */
/*  9. Точка входа                                                           */
/* ========================================================================= */

int wmain(int argc, wchar_t **argv)
{
    console_init();

    /* Не показывать системные окна «Нет диска в устройстве» при обращении
     * к пустому CD-приводу или кардридеру — вместо этого функции вернут
     * ошибку ERROR_NOT_READY, и мы её аккуратно обработаем. */
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX);

    if (argc > 1 && (!_wcsicmp(argv[1], L"--help") || !_wcsicmp(argv[1], L"/?"))) {
        out(L"SysMon — системный монитор и файловый навигатор (WinAPI)\n\n"
            L"  sysmon.exe              интерактивный режим\n"
            L"  sysmon.exe --info       системная информация и диски, затем выход\n"
            L"  sysmon.exe --list ПУТЬ  содержимое папки, затем выход\n");
        return 0;
    }
    if (argc > 1 && !_wcsicmp(argv[1], L"--info")) {
        print_system_info();
        print_drives(TRUE);
        return 0;
    }
    if (argc > 2 && !_wcsicmp(argv[1], L"--list")) {
        wchar_t full[PATH_CAP];
        size_t hidden;
        config_defaults(&g_cfg);
        g_cfg.page_size = 500;
        if (!GetFullPathNameW(argv[2], PATH_CAP, full, NULL) || !is_dir_path(full)) {
            out(L"Папка не найдена: %ls\n", argv[2]);
            return 1;
        }
        strip_trailing_slash(full);
        wcscpy(g_cur, full);
        if (!load_dir(full, &hidden))
            return 1;
        print_dir_page(full, hidden);
        return 0;
    }

    out(L"SysMon — системный монитор и файловый навигатор (WinAPI)\n");
    config_load(&g_cfg);
    print_system_info();
    print_drives(FALSE);
    navigator_loop();

    out(L"Выход. Настройки сохранены в HKCU\\%ls\n", REG_KEY_PATH);
    free(g_entries);
    return 0;
}
