#include <errno.h>
#include <limits.h>
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "my_rand.h"
#include "timer.h"

#ifdef MY_RWLOCK
#include "my_rwlock.h"
typedef my_rwlock_t list_lock_t;
#define list_lock_init(lock) my_rwlock_init(lock)
#define list_lock_rdlock my_rwlock_rdlock
#define list_lock_wrlock my_rwlock_wrlock
#define list_lock_unlock my_rwlock_unlock
#define list_lock_destroy my_rwlock_destroy
#else
typedef pthread_rwlock_t list_lock_t;
#define list_lock_init(lock) pthread_rwlock_init(lock, NULL)
#define list_lock_rdlock pthread_rwlock_rdlock
#define list_lock_wrlock pthread_rwlock_wrlock
#define list_lock_unlock pthread_rwlock_unlock
#define list_lock_destroy pthread_rwlock_destroy
#endif

enum { MIN_KEY_SPACE = 32, MAX_KEY = 100000000 };
enum operation_kind { SEARCH, INSERT, DELETE, OP_KIND_COUNT };

struct list_node_s {
    int data;
    struct list_node_s *next;
};

struct operation {
    enum operation_kind kind;
    int key;
};

struct operation_stats {
    size_t attempts[OP_KIND_COUNT];
    size_t successes[OP_KIND_COUNT];
};

struct thread_work {
    const struct operation *operations;
    size_t begin;
    size_t end;
    struct operation_stats stats;
    int error;
    const char *failed_call;
};

static struct list_node_s *head;
static list_lock_t rwlock;

/* Добавляет ключ в упорядоченный список. Возвращает -1 при отказе malloc,
 * 0 для дубликата, 1 при вставке. */
static int Insert(int value)
{
    struct list_node_s *curr = head;
    struct list_node_s *pred = NULL;
    while (curr != NULL && curr->data < value) {
        pred = curr;
        curr = curr->next;
    }
    if (curr != NULL && curr->data == value) {
        return 0;
    }

    struct list_node_s *node = malloc(sizeof(*node));
    if (node == NULL) {
        return -1;
    }
    node->data = value;
    node->next = curr;
    if (pred == NULL) {
        head = node;
    } else {
        pred->next = node;
    }
    return 1;
}

static int Member(int value)
{
    const struct list_node_s *curr = head;
    while (curr != NULL && curr->data < value) {
        curr = curr->next;
    }
    return curr != NULL && curr->data == value;
}

static int Delete(int value)
{
    struct list_node_s *curr = head;
    struct list_node_s *pred = NULL;
    while (curr != NULL && curr->data < value) {
        pred = curr;
        curr = curr->next;
    }
    if (curr == NULL || curr->data != value) {
        return 0;
    }

    if (pred == NULL) {
        head = curr->next;
    } else {
        pred->next = curr->next;
    }
    free(curr);
    return 1;
}

static void Free_list(void)
{
    while (head != NULL) {
        struct list_node_s *next = head->next;
        free(head);
        head = next;
    }
}

#ifdef OUTPUT
static void Print(void)
{
    printf("list = ");
    for (const struct list_node_s *curr = head; curr != NULL; curr = curr->next) {
        printf("%d ", curr->data);
    }
    putchar('\n');
}
#endif

static int Verify_list(size_t *size, size_t key_space)
{
    int previous = -1;
    *size = 0;
    for (const struct list_node_s *curr = head; curr != NULL; curr = curr->next) {
        if (curr->data <= previous || (size_t)curr->data >= key_space) {
            fprintf(stderr, "List keys must be in range and strictly increasing\n");
            return -1;
        }
        previous = curr->data;
        (*size)++;
    }
    return 0;
}

static int Parse_count(const char *token, int min, int max, size_t *value)
{
    char *end;
    errno = 0;
    long parsed = strtol(token, &end, 10);
    if (errno != 0 || end == token || *end != '\0' || parsed < min || parsed > max) {
        return -1;
    }
    *value = (size_t)parsed;
    return 0;
}

static int Read_token(const char *prompt, char token[128])
{
    puts(prompt);
    fflush(stdout);
    return scanf("%127s", token) == 1 && strlen(token) < 127 ? 0 : -1;
}

static int Read_count(const char *prompt, int max, size_t *value)
{
    char token[128];
    if (Read_token(prompt, token) != 0 || Parse_count(token, 0, max, value) != 0) {
        fprintf(stderr, "Expected an integer between 0 and %d\n", max);
        return -1;
    }
    return 0;
}

static int Read_fraction(const char *prompt, double *value)
{
    char token[128];
    if (Read_token(prompt, token) != 0) {
        fprintf(stderr, "Expected a fraction between 0 and 1\n");
        return -1;
    }
    char *end;
    errno = 0;
    double parsed = strtod(token, &end);
    if (errno != 0 || end == token || *end != '\0' ||
        !isfinite(parsed) || parsed < 0.0 || parsed > 1.0) {
        fprintf(stderr, "Expected a fraction between 0 and 1\n");
        return -1;
    }
    *value = parsed;
    return 0;
}

static int Fill_list(size_t target, size_t key_space)
{
    unsigned seed = 1;
    struct list_node_s **link = &head;
    size_t begin = 0;
    /* Один ключ в каждом непустом интервале: дубликатов нет, порядок уже задан. */
    for (size_t i = 0; i < target; i++) {
        size_t end = (uint64_t)(i + 1) * key_space / target;
        struct list_node_s *node = malloc(sizeof(*node));
        if (node == NULL) {
            fprintf(stderr, "Could not allocate a list node\n");
            return -1;
        }
        node->data = (int)(begin + my_rand(&seed) % (end - begin));
        node->next = NULL;
        *link = node;
        link = &node->next;
        begin = end;
    }
    printf("Inserted %zu keys in empty list\n", target);
    return 0;
}

static void Prepare_operations(struct operation *operations, size_t total_ops,
                               double search_fraction, double insert_fraction, size_t key_space)
{
    unsigned seed = 2;
    double insert_limit = search_fraction + insert_fraction;
    for (size_t i = 0; i < total_ops; i++) {
        double choice = my_drand(&seed);
        if (choice < search_fraction) {
            operations[i].kind = SEARCH;
        } else if (choice < insert_limit) {
            operations[i].kind = INSERT;
        } else {
            operations[i].kind = DELETE;
        }
        operations[i].key = (int)(my_rand(&seed) % key_space);
    }
}

static void *Thread_work(void *arg)
{
    struct thread_work *work = arg;
    struct operation_stats stats = {0};
    for (size_t i = work->begin; i < work->end; i++) {
        struct operation op = work->operations[i];
        int status = op.kind == SEARCH ? list_lock_rdlock(&rwlock) : list_lock_wrlock(&rwlock);
        if (status != 0) {
            work->error = status;
            work->failed_call = op.kind == SEARCH ? "rdlock" : "wrlock";
            return NULL;
        }

        int success;
        switch (op.kind) {
        case SEARCH:
            success = Member(op.key);
            break;
        case INSERT:
            success = Insert(op.key);
            break;
        case DELETE:
            success = Delete(op.key);
            break;
        default:
            abort();
        }

        status = list_lock_unlock(&rwlock);
        if (status != 0 || success < 0) {
            work->error = status != 0 ? status : ENOMEM;
            work->failed_call = status != 0 ? "unlock" : "Insert";
            return NULL;
        }
        stats.attempts[op.kind]++;
        stats.successes[op.kind] += (size_t)success;
    }
    work->stats = stats;
    return NULL;
}

static int Run_threads(pthread_t *threads, struct thread_work *work, size_t thread_count,
                       double *elapsed, struct operation_stats *totals)
{
    int create_status = 0;
    size_t created = 0;
    double start, finish;
    GET_TIME(start);
    for (; created < thread_count; created++) {
        create_status = pthread_create(&threads[created], NULL, Thread_work, &work[created]);
        if (create_status != 0) {
            break;
        }
    }

    int join_status = 0;
    for (size_t i = 0; i < created; i++) {
        int status = pthread_join(threads[i], NULL);
        if (status != 0) {
            join_status = status;
        }
    }
    GET_TIME(finish);

    if (join_status != 0) {
        fprintf(stderr, "pthread_join: %s\n", strerror(join_status));
        /* При неизвестном состоянии потока нельзя освобождать его данные. */
        exit(EXIT_FAILURE);
    }
    if (create_status != 0) {
        fprintf(stderr, "pthread_create: %s\n", strerror(create_status));
        return -1;
    }

    for (size_t i = 0; i < thread_count; i++) {
        if (work[i].error != 0) {
            fprintf(stderr, "%s: %s\n", work[i].failed_call, strerror(work[i].error));
            return -1;
        }
        for (size_t kind = 0; kind < OP_KIND_COUNT; kind++) {
            totals->attempts[kind] += work[i].stats.attempts[kind];
            totals->successes[kind] += work[i].stats.successes[kind];
        }
    }
    *elapsed = finish - start;
    return 0;
}

int main(int argc, char *argv[])
{
    size_t thread_count, initial_keys, total_ops;
    double search_fraction, insert_fraction;
    if (argc != 2 || Parse_count(argv[1], 1, INT_MAX, &thread_count) != 0) {
        fprintf(stderr, "Usage: %s <thread_count>\n", argv[0]);
        return EXIT_FAILURE;
    }
    if (Read_count("How many keys should be inserted in the main thread?",
                   MAX_KEY, &initial_keys) != 0 ||
        Read_count("How many ops total should be executed?", INT_MAX, &total_ops) != 0 ||
        Read_fraction("Percent of ops that should be searches? (between 0 and 1)",
                      &search_fraction) != 0 ||
        Read_fraction("Percent of ops that should be inserts? (between 0 and 1)",
                      &insert_fraction) != 0) {
        return EXIT_FAILURE;
    }
    if (search_fraction + insert_fraction > 1.0) {
        fprintf(stderr, "The search and insert fractions must sum to at most 1\n");
        return EXIT_FAILURE;
    }

    if (thread_count > SIZE_MAX / sizeof(pthread_t) ||
        thread_count > SIZE_MAX / sizeof(struct thread_work) ||
        total_ops > SIZE_MAX / sizeof(struct operation)) {
        fprintf(stderr, "The workload exceeds addressable memory\n");
        return EXIT_FAILURE;
    }
    pthread_t *threads = malloc(thread_count * sizeof(*threads));
    struct thread_work *work = calloc(thread_count, sizeof(*work));
    struct operation *operations = total_ops > 0 ? malloc(total_ops * sizeof(*operations)) : NULL;
    int result = EXIT_FAILURE;
    if (threads == NULL || work == NULL || (total_ops > 0 && operations == NULL)) {
        fprintf(stderr, "Could not allocate thread or operation data\n");
        goto cleanup;
    }
    size_t key_space = 2 * initial_keys;
    if (key_space < MIN_KEY_SPACE) {
        key_space = MIN_KEY_SPACE;
    }
    if (key_space > MAX_KEY) {
        key_space = MAX_KEY;
    }
    if (Fill_list(initial_keys, key_space) != 0) {
        goto cleanup;
    }
#ifdef OUTPUT
    puts("Before starting threads, list =");
    Print();
#endif

    Prepare_operations(operations, total_ops, search_fraction, insert_fraction, key_space);
    size_t quotient = total_ops / thread_count;
    size_t remainder = total_ops % thread_count;
    for (size_t i = 0, offset = 0; i < thread_count; i++) {
        work[i].operations = operations;
        work[i].begin = offset;
        offset += quotient + (i < remainder);
        work[i].end = offset;
    }

    int status = list_lock_init(&rwlock);
    if (status != 0) {
        fprintf(stderr, "rwlock init: %s\n", strerror(status));
        goto cleanup;
    }
    double elapsed;
    struct operation_stats totals = {0};
    int run_status = Run_threads(threads, work, thread_count, &elapsed, &totals);
    status = list_lock_destroy(&rwlock);
    if (status != 0) {
        fprintf(stderr, "rwlock destroy: %s\n", strerror(status));
    }
    if (run_status != 0 || status != 0) {
        goto cleanup;
    }

    size_t list_size;
    if (Verify_list(&list_size, key_space) != 0) {
        /* Список с нарушенным инвариантом может содержать цикл. */
        return EXIT_FAILURE;
    }
    if (totals.attempts[SEARCH] + totals.attempts[INSERT] + totals.attempts[DELETE] != total_ops ||
        initial_keys + totals.successes[INSERT] != list_size + totals.successes[DELETE]) {
        fprintf(stderr, "List statistics do not match the workload\n");
        goto cleanup;
    }
    printf("Elapsed time = %.9f seconds\n", elapsed);
    printf("Key space = %zu\n", key_space);
    printf("Total ops = %zu\n", total_ops);
    printf("member ops = %zu\n", totals.attempts[SEARCH]);
    printf("insert ops = %zu\n", totals.attempts[INSERT]);
    printf("delete ops = %zu\n", totals.attempts[DELETE]);
    printf("member hits = %zu\n", totals.successes[SEARCH]);
    printf("insert successes = %zu\n", totals.successes[INSERT]);
    printf("delete successes = %zu\n", totals.successes[DELETE]);
    printf("List size = %zu\n", list_size);
#ifdef OUTPUT
    puts("After threads terminate, list =");
    Print();
#endif
    result = EXIT_SUCCESS;

cleanup:
    Free_list();
    free(operations);
    free(work);
    free(threads);
    return result;
}
