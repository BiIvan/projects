package main

/*
#cgo LDFLAGS: -L${SRCDIR} -lnonagon -Wl,-rpath,${SRCDIR} -lX11 -lXext -lm
#include <stdlib.h>
void *nonagon_init(void);
void nonagon_move(void *h, int x, int y);
int nonagon_done(void *h);
void nonagon_close(void *h);
*/
import "C"

import (
	"fmt"
	"time"
	"unsafe"
)

func main() {
	h := C.nonagon_init()
	if h == nil {
		fmt.Println("не удалось открыть дисплей")
		return
	}
	defer C.nonagon_close(h)

	// пример программного перемещения через 5 секунд:
	time.Sleep(5 * time.Second)
	C.nonagon_move(h, C.int(100), C.int(100))

	// ждём, пока фигуру закроют (Esc или правый клик)
	for C.nonagon_done(h) == 1 {
		time.Sleep(100 * time.Millisecond)
	}
	_ = unsafe.Pointer(h) // тип хранится для наглядности
}
