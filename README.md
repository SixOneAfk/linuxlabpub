# OS Lab - system utilities in C (WinAPI and POSIX)

Four small projects for the Operating Systems course. Each module folder has the source,
build instructions and a short README; the full write-ups are in [`reports/`](reports/)
(LaTeX sources and compiled PDFs).

| Part | Module | Topic | Report |
|------|--------|-------|--------|
| 1. Windows (WinAPI) | [1.1 SysMon](part1-windows/module1.1-sysmon/) | System info, drives, file navigator, settings in the registry | [PDF](reports/report_1_1.pdf) |
| | [1.2 MMap + DLL](part1-windows/module1.2-mmap-dll/) | Files > 2 GB via chunked `CreateFileMapping` / `MapViewOfFile`, DLL loaded at run time | [PDF](reports/report_1_2.pdf) |
| 2. Linux (POSIX) | [2.1 IPC](part2-linux/module2.1-ipc/) | Client/server over UNIX domain sockets, one forked worker per client | [PDF](reports/report_2_1.pdf) |
| | [2.2 Sync](part2-linux/module2.2-sync/) | Threads of two processes updating one file; robust `pthread_mutex_t` in `shm_open` vs `sem_open`, `flock`, `fcntl` | [PDF](reports/report_2_2.pdf) |

Every push is checked by GitHub Actions: the Windows modules are built with MSVC (`/W4 /WX`)
and MinGW (`-Wall -Wextra -Werror`) and run on Windows Server; the Linux modules are built
with `-Werror` and their tests run both normally and under AddressSanitizer/UBSan.
The Windows binaries are attached to every run as the `windows-binaries` artifact.

Building the reports (from the `reports/` folder, so the source appendix can find the code):

```sh
cd reports
pdflatex report_1_1.tex && pdflatex report_1_1.tex
```
