#ifndef ATOMIC_CSV_H
#define ATOMIC_CSV_H

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Вызывающая программа держит открытым только один CSV за раз. */
typedef struct {
    FILE *stream;
    const char *path;
    char *temporary;
    struct sigaction previous_sigxfsz;
} AtomicCsv;

static inline int atomic_csv_check_path(const char *path)
{
    struct stat status;
    if (lstat(path, &status) != 0) {
        return errno == ENOENT ? 0 : -1;
    }
    if (S_ISREG(status.st_mode)) {
        return 0;
    }
    errno = S_ISLNK(status.st_mode) ? ELOOP : EINVAL;
    return -1;
}

static inline int atomic_csv_open(AtomicCsv *csv, const char *path)
{
    *csv = (AtomicCsv){.path = path};
    if (atomic_csv_check_path(path) != 0) {
        return -1;
    }
    const char suffix[] = ".XXXXXX";
    size_t length = strlen(path);
    char *temporary = malloc(length + sizeof(suffix));
    if (!temporary) {
        return -1;
    }
    memcpy(temporary, path, length);
    memcpy(temporary + length, suffix, sizeof(suffix));
    int descriptor = mkstemp(temporary);
    if (descriptor < 0) {
        int error = errno;
        free(temporary);
        errno = error;
        return -1;
    }

    /* Превращаем превышение RLIMIT_FSIZE в ошибку записи EFBIG. */
    struct sigaction ignore_limit = {.sa_handler = SIG_IGN};
    sigemptyset(&ignore_limit.sa_mask);
    if (sigaction(SIGXFSZ, &ignore_limit, &csv->previous_sigxfsz) == 0) {
        FILE *stream = fdopen(descriptor, "w");
        if (stream) {
            csv->stream = stream;
            csv->temporary = temporary;
            return 0;
        }
        int error = errno;
        sigaction(SIGXFSZ, &csv->previous_sigxfsz, NULL);
        errno = error;
    }

    int error = errno;
    close(descriptor);
    unlink(temporary);
    free(temporary);
    errno = error;
    return -1;
}

static inline void atomic_csv_abort(AtomicCsv *csv)
{
    int error = errno;
    if (csv->temporary) {
        if (csv->stream) {
            fclose(csv->stream);
        }
        unlink(csv->temporary);
        free(csv->temporary);
        csv->temporary = NULL;
        csv->stream = NULL;
        sigaction(SIGXFSZ, &csv->previous_sigxfsz, NULL);
    }
    errno = error;
}

static inline int atomic_csv_commit(AtomicCsv *csv)
{
    int error = ferror(csv->stream) ? EIO : 0;
    if (fclose(csv->stream) != 0) {
        error = errno;
    }
    csv->stream = NULL;
    if (error == 0 && (atomic_csv_check_path(csv->path) != 0
                      || rename(csv->temporary, csv->path) != 0)) {
        error = errno;
    }
    if (error != 0) {
        errno = error;
        atomic_csv_abort(csv);
        return -1;
    }
    free(csv->temporary);
    csv->temporary = NULL;
    sigaction(SIGXFSZ, &csv->previous_sigxfsz, NULL);
    return 0;
}

#endif
