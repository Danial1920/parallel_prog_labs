#include "my_rwlock.h"

#include <errno.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct actor {
    bool writer;
    bool entered;
    bool may_leave;
};

static my_rwlock_t rwlock;
static pthread_mutex_t state_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t state_changed = PTHREAD_COND_INITIALIZER;
static size_t readers_inside;
static bool writer_inside;

static void check_call(int status, const char *call)
{
    if (status != 0) {
        fprintf(stderr, "%s: %s\n", call, strerror(status));
        exit(EXIT_FAILURE);
    }
}

static void require(bool condition, const char *message)
{
    if (!condition) {
        fprintf(stderr, "%s\n", message);
        exit(EXIT_FAILURE);
    }
}

static void *hold_lock(void *arg)
{
    struct actor *actor = arg;
    if (actor->writer) {
        check_call(my_rwlock_wrlock(&rwlock), "wrlock");
    } else {
        check_call(my_rwlock_rdlock(&rwlock), "rdlock");
    }

    check_call(pthread_mutex_lock(&state_mutex), "state mutex lock");
    require(!writer_inside, "A new actor overlapped an active writer");
    if (actor->writer) {
        require(readers_inside == 0, "Writer overlapped active readers");
        writer_inside = true;
    } else {
        readers_inside++;
    }
    actor->entered = true;
    check_call(pthread_cond_broadcast(&state_changed), "state broadcast");
    while (!actor->may_leave) {
        check_call(pthread_cond_wait(&state_changed, &state_mutex), "state wait");
    }
    if (actor->writer) {
        writer_inside = false;
    } else {
        readers_inside--;
    }
    check_call(pthread_mutex_unlock(&state_mutex), "state mutex unlock");
    check_call(my_rwlock_unlock(&rwlock), "unlock");
    return NULL;
}

static void await_entry(const struct actor *actor)
{
    check_call(pthread_mutex_lock(&state_mutex), "state mutex lock");
    while (!actor->entered) {
        check_call(pthread_cond_wait(&state_changed, &state_mutex), "state wait");
    }
    check_call(pthread_mutex_unlock(&state_mutex), "state mutex unlock");
}

static void let_leave(struct actor *actor)
{
    check_call(pthread_mutex_lock(&state_mutex), "state mutex lock");
    actor->may_leave = true;
    check_call(pthread_cond_broadcast(&state_changed), "state broadcast");
    check_call(pthread_mutex_unlock(&state_mutex), "state mutex unlock");
}

static void await_queues(size_t readers, size_t writers)
{
    for (;;) {
        check_call(pthread_mutex_lock(&rwlock.mutex), "rwlock mutex lock");
        bool queued = rwlock.waiting_readers == readers && rwlock.waiting_writers == writers;
        check_call(pthread_mutex_unlock(&rwlock.mutex), "rwlock mutex unlock");
        if (queued) {
            return;
        }
        /* Наблюдаем реальное ожидание потоков. Тайм-аут задаёт test_list.py. */
        sched_yield();
    }
}

int main(void)
{
    enum { EARLY_READER, FIRST_WRITER, READER_A, READER_B, READER_C, SECOND_WRITER, ACTOR_COUNT };
    struct actor actors[ACTOR_COUNT] = {
        [FIRST_WRITER] = {.writer = true},
        [SECOND_WRITER] = {.writer = true},
    };
    pthread_t threads[ACTOR_COUNT];
    check_call(my_rwlock_init(&rwlock), "init");
    check_call(my_rwlock_rdlock(&rwlock), "main rdlock");
    readers_inside = 1;

    /* Второй читатель подтвердит вход, пока первый читатель держит замок. */
    check_call(pthread_create(&threads[EARLY_READER], NULL, hold_lock, &actors[EARLY_READER]),
               "create early reader");
    await_entry(&actors[EARLY_READER]);
    check_call(pthread_create(&threads[FIRST_WRITER], NULL, hold_lock, &actors[FIRST_WRITER]),
               "create first writer");
    await_queues(0, 1);
    for (size_t i = READER_A; i <= READER_B; i++) {
        check_call(pthread_create(&threads[i], NULL, hold_lock, &actors[i]), "create late reader");
    }
    await_queues(2, 1);

    /* Писатель ждёт последнего из исходных читателей. */
    check_call(pthread_mutex_lock(&state_mutex), "state mutex lock");
    require(readers_inside == 2, "Two readers must hold the lock simultaneously");
    readers_inside--;
    check_call(pthread_mutex_unlock(&state_mutex), "state mutex unlock");
    check_call(my_rwlock_unlock(&rwlock), "main unlock");
    await_queues(2, 1);
    let_leave(&actors[EARLY_READER]);
    await_entry(&actors[FIRST_WRITER]);

    /* Даже при пустой очереди писателей активный писатель исключает читателя. */
    check_call(pthread_create(&threads[READER_C], NULL, hold_lock, &actors[READER_C]),
               "create reader during write");
    await_queues(3, 0);
    check_call(pthread_create(&threads[SECOND_WRITER], NULL, hold_lock, &actors[SECOND_WRITER]),
               "create second writer");
    await_queues(3, 1);

    let_leave(&actors[FIRST_WRITER]);
    await_entry(&actors[SECOND_WRITER]);
    check_call(pthread_mutex_lock(&state_mutex), "state mutex lock");
    require(!actors[READER_A].entered && !actors[READER_B].entered && !actors[READER_C].entered,
            "Readers entered ahead of queued writers");
    check_call(pthread_mutex_unlock(&state_mutex), "state mutex unlock");
    let_leave(&actors[SECOND_WRITER]);

    /* Для завершения этой фазы должны проснуться все ожидающие читатели. */
    for (size_t i = READER_A; i <= READER_C; i++) {
        await_entry(&actors[i]);
    }
    for (size_t i = READER_A; i <= READER_C; i++) {
        let_leave(&actors[i]);
    }
    for (size_t i = 0; i < ACTOR_COUNT; i++) {
        check_call(pthread_join(threads[i], NULL), "join");
    }
    require(my_rwlock_unlock(&rwlock) == EPERM, "Unlocking an idle lock must fail");
    check_call(my_rwlock_destroy(&rwlock), "destroy");
    check_call(pthread_cond_destroy(&state_changed), "state cond destroy");
    check_call(pthread_mutex_destroy(&state_mutex), "state mutex destroy");
    puts("Concurrent readers, writer exclusion, and waiter wakeups: OK");
    return EXIT_SUCCESS;
}
