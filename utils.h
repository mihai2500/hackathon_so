#ifndef SO_UTILS_H
#define SO_UTILS_H

#include <errno.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static inline _Noreturn void utils_die(const char *file, int line,
                                       const char *msg, int error_number)
{
    flockfile(stderr);
    fprintf(stderr, "%s:%d: ", file, line);
    errno = error_number;
    perror(msg);
    funlockfile(stderr);
    exit(EXIT_FAILURE);
}

/* O conditie adevarata indica eroare. Pastreaza errno inainte de mesaj. */
#define DIE(assertion, msg)                                            \
    do {                                                               \
        if ((assertion)) {                                             \
            const int utils_saved_errno = errno;                       \
            utils_die(__FILE__, __LINE__, (msg), utils_saved_errno);   \
        }                                                              \
    } while (0)

#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 1, 2)))
#endif
static inline void log_msg(const char *format, ...)
{
    const int saved_errno = errno;
    struct timespec now;
    va_list args;

    /* Blocarea fluxului serializeaza liniile si intre unitati de compilare. */
    flockfile(stderr);
    DIE(clock_gettime(CLOCK_REALTIME, &now) == -1, "clock_gettime");
    const intmax_t ms = (intmax_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
    DIE(fprintf(stderr, "[%" PRIdMAX " ms] ", ms) < 0, "fprintf");
    va_start(args, format);
    const int written = vfprintf(stderr, format, args);
    va_end(args);
    DIE(written < 0, "vfprintf");
    DIE(fputc('\n', stderr) == EOF, "fputc");
    funlockfile(stderr);
    errno = saved_errno;
}

#endif
