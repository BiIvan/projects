#include <stdio.h>
#include "nonagon.h"

#ifdef _WIN32
#include <windows.h>
#define SLEEP_MS(ms) Sleep(ms)
#else
#include <time.h>
static void SLEEP_MS(int ms) {
    struct timespec t = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&t, NULL);
}
#endif

int main(void)
{
    void *h = nonagon_init();
    if (!h) {
        printf("nonagon_init failed\n");
        return 1;
    }
    while (nonagon_done(h) == 1)
        SLEEP_MS(100);
    nonagon_close(h);
    return 0;
}

