MINGW ?= x86_64-w64-mingw32-gcc

.PHONY: all linux windows clean dist-linux dist-windows c-linux c-windows cbin-linux cbin-windows dist

all: linux

# --- Go-сборки ---

linux: libnonagon.so nonagon

windows: nonagon.dll nonagon.exe

libnonagon.so: csrc/nonagon.c csrc/nonagon.h
	gcc -shared -fPIC -O2 -o $@ csrc/nonagon.c -lX11 -lXext -lm -pthread

nonagon: libnonagon.so main.go wrapper_linux.go
	go build -o $@ .

nonagon.dll: csrc/nonagon_win.c csrc/nonagon.h
	$(MINGW) -shared -o $@ -Wl,--out-implib,libnonagon.dll.a \
	    -O2 csrc/nonagon_win.c -luser32 -lgdi32 -lwinmm

nonagon.exe: nonagon.dll main.go wrapper_windows.go
	GOOS=windows CGO_ENABLED=1 CC=$(MINGW) \
	    go build -ldflags "-H windowsgui" -o nonagon.exe .

# --- Только C ---

c-linux: libnonagon.so
c-windows: nonagon.dll

cbin-linux: nonagon-c
cbin-windows: nonagon-c.exe

nonagon-c: csrc/main.c csrc/nonagon.c csrc/nonagon.h
	gcc -O2 -o $@ csrc/main.c csrc/nonagon.c -lX11 -lXext -lm -pthread

nonagon-c.exe: csrc/main.c csrc/nonagon_win.c csrc/nonagon.h
	$(MINGW) -O2 -mwindows -static-libgcc -o $@ \
	    csrc/main.c csrc/nonagon_win.c -luser32 -lgdi32 -lwinmm

# --- Дистрибутивы с run-файлами ---

dist-linux: libnonagon.so nonagon nonagon-c
	mkdir -p dist-linux
	cp libnonagon.so nonagon nonagon-c dist-linux/
	printf '#!/bin/sh\ncd "$$(dirname "$$0")"\nLD_LIBRARY_PATH=".:$${LD_LIBRARY_PATH}" ./nonagon "$$@"\n' > dist-linux/run.sh
	chmod +x dist-linux/run.sh

dist-windows: nonagon.dll nonagon.exe nonagon-c.exe
	mkdir -p dist-windows
	cp nonagon.dll nonagon.exe nonagon-c.exe dist-windows/
	printf '@echo off\r\n%%~dp0nonagon.exe\r\n' > dist-windows/run.bat

dist: dist-linux dist-windows

clean:
	rm -rf dist-linux dist-windows
	rm -f libnonagon.so nonagon nonagon-c nonagon-c.exe \
	      nonagon.dll nonagon.exe libnonagon.dll.a
