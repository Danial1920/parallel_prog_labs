#ifndef MY_RWLOCK_H
#define MY_RWLOCK_H

#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>

typedef struct {
    pthread_mutex_t mutex;
    pthread_cond_t readers;
    pthread_cond_t writers;
    size_t active_readers;
    size_t waiting_readers;
    size_t waiting_writers;
    bool active_writer;
} my_rwlock_t;

/* Вызывающий поток освобождает свою блокировку ровно один раз.
 * Рекурсивный захват и отмена ожидающих потоков не поддерживаются.
 * Перед destroy все использующие блокировку потоки должны завершить работу. */
int my_rwlock_init(my_rwlock_t *lock);
int my_rwlock_rdlock(my_rwlock_t *lock);
int my_rwlock_wrlock(my_rwlock_t *lock);
int my_rwlock_unlock(my_rwlock_t *lock);
int my_rwlock_destroy(my_rwlock_t *lock);

#endif
