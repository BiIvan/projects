#ifndef NONAGON_H
    #define NONAGON_H
    #ifdef __cplusplus
        extern "C" {
    #endif
    void *nonagon_init(void);
    void  nonagon_move(void *h, int x, int y);
    int   nonagon_done(void *h);
    void  nonagon_close(void *h);
    #ifdef __cplusplus
        }
    #endif
#endif
