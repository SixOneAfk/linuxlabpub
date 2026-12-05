/*
 * coordproc.h — общий интерфейс библиотеки coordproc.dll (Модуль 1.2).
 *
 * Заголовок подключают и сама DLL, и клиент. Здесь описаны:
 *   - структура результата COORD_RESULT;
 *   - тип функции обратного вызова для подробного лога;
 *   - типы указателей на экспортируемые функции (для GetProcAddress);
 *   - прототипы функций (на случай неявной линковки через .lib).
 *
 * Экспорт задаётся файлом coordproc.def, поэтому имена в таблице экспорта
 * не декорируются (FindFarthestPoint, а не _FindFarthestPoint@20 в x86).
 */
#ifndef COORDPROC_H
#define COORDPROC_H

#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Версия интерфейса: старшее слово — major, младшее — minor.
 * Клиент сверяет major: при несовпадении структура могла измениться. */
#define COORDPROC_VERSION_MAJOR 1
#define COORDPROC_VERSION_MINOR 0
#define COORDPROC_VERSION ((COORDPROC_VERSION_MAJOR << 16) | COORDPROC_VERSION_MINOR)

/* Результат обработки файла. */
typedef struct COORD_RESULT {
    ULONGLONG line;            /* номер строки (с 1) самой удалённой точки; 0 — точек нет */
    LONG      x, y, z;         /* её координаты                                           */
    ULONGLONG dist_sq;         /* квадрат расстояния x²+y²+z² (точно, без плавающей точки)*/
    ULONGLONG file_size;       /* размер файла, байт                                     */
    ULONGLONG lines_total;     /* всего строк в файле                                    */
    ULONGLONG lines_valid;     /* строк с корректной тройкой чисел                       */
    ULONGLONG lines_bad;       /* непустых строк с ошибкой формата                       */
    DWORD     alloc_granularity; /* гранулярность выделения памяти системы, байт         */
    DWORD     chunk_size;      /* фактический размер окна отображения, байт              */
    DWORD     chunks;          /* сколько раз вызывался MapViewOfFile                    */
    DWORD     elapsed_ms;      /* время обработки, мс                                    */
} COORD_RESULT;

/* Обратный вызов для лога. DLL сама ничего не печатает: она не знает,
 * есть ли у процесса консоль, окно или файл журнала. Строку формирует DLL,
 * а куда её вывести — решает клиент. user — произвольный указатель клиента. */
typedef void(CALLBACK *COORD_LOG_PROC)(const wchar_t *message, void *user);

/* Типы указателей на функции — для явной загрузки через GetProcAddress. */
typedef DWORD(WINAPI *PFN_CoordProcGetVersion)(void);
typedef BOOL(WINAPI *PFN_FindFarthestPoint)(const wchar_t *path, DWORD chunk_mb,
                                            COORD_LOG_PROC log, void *user,
                                            COORD_RESULT *result);

/*
 * FindFarthestPoint — найти точку, наиболее удалённую от (0,0,0).
 *   path     — путь к текстовому файлу: в каждой строке "x y z" (целые int32);
 *   chunk_mb — размер окна отображения в МБ (0 = по умолчанию 64 МБ);
 *              округляется вверх до кратного гранулярности выделения;
 *   log      — функция для сообщений лога (может быть NULL);
 *   user     — передаётся в log без изменений;
 *   result   — сюда записывается результат.
 * Возвращает TRUE при успехе. При ошибке — FALSE, код ошибки в GetLastError().
 * При равных расстояниях возвращается первая по порядку строка.
 */
DWORD WINAPI CoordProcGetVersion(void);
BOOL WINAPI FindFarthestPoint(const wchar_t *path, DWORD chunk_mb, COORD_LOG_PROC log, void *user,
                              COORD_RESULT *result);

#ifdef __cplusplus
}
#endif

#endif /* COORDPROC_H */
