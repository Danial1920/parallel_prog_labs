#include "my_rwlock.h"

#include <errno.h>

static int finish_locked(my_rwlock_t *lock, int status)
{
    int unlock_status = pthread_mutex_unlock(&lock->mutex);
    return status != 0 ? status : unlock_status;
}

/* Приоритет писателей действует, пока очередь писателей не опустеет. */
static int wake_waiters(my_rwlock_t *lock)
{
    if (lock->waiting_writers > 0) {
        return lock->active_readers == 0 ? pthread_cond_signal(&lock->writers) : 0;
    }
    if (lock->waiting_readers > 0) {
        return pthread_cond_broadcast(&lock->readers);
    }
    return 0;
}

int my_rwlock_init(my_rwlock_t *lock)
{
    int status = pthread_mutex_init(&lock->mutex, NULL);
    if (status != 0) {
        return status;
    }
    status = pthread_cond_init(&lock->readers, NULL);
    if (status != 0) {
        pthread_mutex_destroy(&lock->mutex);
        return status;
    }
    status = pthread_cond_init(&lock->writers, NULL);
    if (status != 0) {
        pthread_cond_destroy(&lock->readers);
        pthread_mutex_destroy(&lock->mutex);
        return status;
    }
    lock->active_readers = 0;
    lock->waiting_readers = 0;
    lock->waiting_writers = 0;
    lock->active_writer = false;
    return 0;
}

int my_rwlock_rdlock(my_rwlock_t *lock)
{
    int status = pthread_mutex_lock(&lock->mutex);
    if (status != 0) {
        return status;
    }
    if (lock->active_writer || lock->waiting_writers > 0) {
        lock->waiting_readers++;
        while (status == 0 && (lock->active_writer || lock->waiting_writers > 0)) {
            status = pthread_cond_wait(&lock->readers, &lock->mutex);
        }
        lock->waiting_readers--;
    }
    if (status == 0) {
        lock->active_readers++;
    }
    return finish_locked(lock, status);
}

int my_rwlock_wrlock(my_rwlock_t *lock)
{
    int status = pthread_mutex_lock(&lock->mutex);
    if (status != 0) {
        return status;
    }
    if (lock->active_writer || lock->active_readers > 0) {
        lock->waiting_writers++;
        while (status == 0 && (lock->active_writer || lock->active_readers > 0)) {
            status = pthread_cond_wait(&lock->writers, &lock->mutex);
        }
        lock->waiting_writers--;
    }
    if (status == 0) {
        lock->active_writer = true;
    } else if (!lock->active_writer) {
        /* Выход писателя из очереди может сделать ожидание читателей лишним. */
        wake_waiters(lock);
    }
    return finish_locked(lock, status);
}

int my_rwlock_unlock(my_rwlock_t *lock)
{
    int status = pthread_mutex_lock(&lock->mutex);
    if (status != 0) {
        return status;
    }
    if (lock->active_writer) {
        lock->active_writer = false;
        status = wake_waiters(lock);
    } else if (lock->active_readers > 0) {
        lock->active_readers--;
        if (lock->active_readers == 0) {
            status = wake_waiters(lock);
        }
    } else {
        status = EPERM;
    }
    return finish_locked(lock, status);
}

int my_rwlock_destroy(my_rwlock_t *lock)
{
    int status = pthread_cond_destroy(&lock->writers);
    if (status != 0) {
        return status;
    }
    status = pthread_cond_destroy(&lock->readers);
    if (status != 0) {
        return status;
    }
    return pthread_mutex_destroy(&lock->mutex);
}
