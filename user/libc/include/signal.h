#ifndef BRUNOS_USER_SIGNAL_H
#define BRUNOS_USER_SIGNAL_H

typedef void (*sighandler_t)(int);
#define SIG_DFL ((sighandler_t)0)
#define SIG_IGN ((sighandler_t)1)
#define SIGINT  2
#define SIGTERM 15
#define SIGSEGV 11
#define SIGFPE  8
#define SIGILL  4
#define SIGABRT 6

static inline sighandler_t signal(int sig, sighandler_t h) {
    (void)sig;
    return h;
}

#endif
