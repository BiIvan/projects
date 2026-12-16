MINGW ?= x86_64-w64-mingw32-gcc

.PHONY: all linux windows clean

all: linux

linux: libnonagon.so nonagon

windows: nonagon.dll nonagon.exe

libnonagon.so: csrc/nonagon.c csrc/nonagon.h
	gcc -shared -fPIC -O2 -o $@ csrc/nonagon.c -lX11 -lXext -lm -pthread

nonagon: libnonagon.so main.go wrapper_linux.go wrapper_windows.go
	go build -o $@ .

nonagon.dll: csrc/nonagon_win.c csrc/nonagon.h
	$(MINGW) -shared -o $@ -Wl,--out-implib,libnonagon.dll.a \
	    -O2 csrc/nonagon_win.c -luser32 -lgdi32

nonagon.exe: nonagon.dll main.go wrapper_linux.go wrapper_windows.go
	GOOS=windows CGO_ENABLED=1 CC=$(MINGW) \
	    go build -ldflags "-H windowsgui" -o nonagon.exe .
clean:
	rm -f libnonagon.so nonagon nonagon.dll nonagon.exe libnonagon.dll.a
