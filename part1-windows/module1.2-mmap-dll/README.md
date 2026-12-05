# Module 1.2 - large files through memory mapping, DLL

- `coordproc.dll` maps a text file of any size in 64 MB views (`CreateFileMapping` /
  `MapViewOfFile`, offsets aligned to the allocation granularity) and returns the line
  of the point farthest from (0,0,0).
- `coordclient.exe` loads the dll with `LoadLibraryExW` / `GetProcAddress` and logs
  every step together with the process working set.
- `gen_coords.exe` writes `Coordinates.dat` (2100 MB by default) with a known answer.

Tested in CI on 2.1 GB and 4.2 GB files, peak memory 67 MB.
Details: [report_1_2.pdf](../../reports/report_1_2.pdf).

## Build

```bat
cl /nologo /W4 /utf-8 /LD coordproc.c /link /DEF:coordproc.def
cl /nologo /W4 /utf-8 coordclient.c
cl /nologo /W4 /utf-8 gen_coords.c
```

or with MinGW:

```bat
gcc -O2 -Wall -shared -o coordproc.dll coordproc.c coordproc.def -Wl,--out-implib,libcoordproc.a
gcc -municode -O2 -Wall -o coordclient.exe coordclient.c
gcc -municode -O2 -Wall -o gen_coords.exe gen_coords.c
```

## Run

```bat
gen_coords.exe
coordclient.exe
coordclient.exe Coordinates.dat --chunk 16 --expect <line printed by the generator>
coordclient.exe tests\edge.txt --expect 7
```
