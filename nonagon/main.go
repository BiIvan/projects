package main

/*
#include <stdlib.h>
void *nonagon_init(void);
void nonagon_move(void *h, int x, int y);
int nonagon_done(void *h);
void nonagon_close(void *h);
#cgo CFLAGS: -O2
#include "csrc/nonagon.h"
*/
import "C"

import (
	"fmt"
	"time"
)

func main() {
	h := C.nonagon_init()
	if h == nil {
		fmt.Println("не удалось создать окно")
		return
	}
	defer C.nonagon_close(h)

	/*	time.Sleep(5 * time.Second)
		C.nonagon_move(h, C.int(100), C.int(100))*/

	for C.nonagon_done(h) == 1 {
		time.Sleep(100 * time.Millisecond)
	}
}
