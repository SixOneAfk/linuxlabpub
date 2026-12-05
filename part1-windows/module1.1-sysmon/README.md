# Module 1.1 - system monitor and file navigator (WinAPI)

`sysmon.exe` prints OS / computer / memory / time information and the list of logical
drives, lets you browse drives and folders (`FindFirstFileExW` / `FindNextFileW`) and keeps
its settings in `HKCU\Software\OSLab\SysMon`.

Full description, API choices and test output: [report_1_1.pdf](../../reports/report_1_1.pdf).

## Build

```bat
cl /nologo /W4 /utf-8 sysmon.c advapi32.lib
gcc -municode -O2 -Wall -o sysmon.exe sysmon.c -ladvapi32
```

## Run

```bat
sysmon.exe              :: interactive mode, type ? for help
sysmon.exe --info       :: system info and drives, then exit
sysmon.exe --list PATH  :: list one folder, then exit
reg query HKCU\Software\OSLab\SysMon
```

Commands: `<number>` open drive / folder / file details, `..`, `cd <path>`, `d`, `di`,
`n`, `p`, `i`, `i <n>`, `h` (hidden files), `s` (sorting), `k <n>` (page size), `cfg`,
`reset`, `q`.
