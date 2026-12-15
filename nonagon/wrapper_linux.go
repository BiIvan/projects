//go:build linux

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
