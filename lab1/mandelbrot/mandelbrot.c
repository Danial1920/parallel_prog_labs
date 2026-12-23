#include <errno.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "atomic_csv.h"
#include "membership.h"
#include "timer.h"

enum { MAX_BLOCKS = 64 };
static const uint64_t random_step = UINT64_C(0x9e3779b97f4a7c15);

typedef struct {
    int32_t x;
    int32_t y;
} Point;

typedef struct {
    Point *points;
    size_t point_count;
    size_t block_count;
    size_t first_block;
    size_t end_block;
} Worker;

/* Смещение группы index при распределении остатка по первым группам. */
static size_t group_offset(size_t count, size_t groups, size_t index)
{
    size_t remainder = count % groups;
    return count / groups * index + (index < remainder ? index : remainder);
}

/* SplitMix64. Старшие биты дают равномерные координаты сетки. */
static uint32_t random_coordinate(uint64_t *state)
{
    const uint64_t width = 5 * GRID_SCALE / 2;
    uint32_t coordinate;
    do {
        *state += random_step;
        uint64_t value = *state;
        value = (value ^ (value >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
        value = (value ^ (value >> 27)) * UINT64_C(0x94d049bb133111eb);
        coordinate = (uint32_t)((value ^ (value >> 31)) >> 32);
    } while (coordinate >= width);
    return coordinate;
}

static void *sample_points(void *argument)
{
    const Worker *worker = argument;
    for (size_t block = worker->first_block; block < worker->end_block; ++block) {
        size_t index = group_offset(worker->point_count, worker->block_count, block);
        size_t end = group_offset(worker->point_count, worker->block_count, block + 1);
        /* Начала последовательностей блоков разнесены на 2^56 шагов. */
        uint64_t state = UINT64_C(0xa6e8f318f84c1b29)
            + random_step * ((uint64_t)block << 56);

        while (index < end) {
            int64_t x = (int64_t)random_coordinate(&state) - 2 * GRID_SCALE;
            int64_t y = (int64_t)random_coordinate(&state) - 5 * GRID_SCALE / 4;
            if (mandelbrot_certify(x, y, 2)) {
                worker->points[index++] = (Point){(int32_t)x, (int32_t)y};
            }
        }
    }
    return NULL;
}

static bool positive_size(const char *text, size_t *result)
{
    if (*text < '0' || *text > '9') {
        return false;
    }
    errno = 0;
    char *end;
    uintmax_t value = strtoumax(text, &end, 10);
    if (errno != 0 || *end != '\0' || value == 0 || value > SIZE_MAX) {
        return false;
    }
    *result = (size_t)value;
    return true;
}

static void format_coordinate(char *text, int64_t coordinate)
{
    if (coordinate < 0) {
        *text++ = '-';
        coordinate = -coordinate;
    }
    *text++ = (char)('0' + coordinate / GRID_SCALE);
    *text++ = '.';
    uint64_t fraction = (uint64_t)coordinate % GRID_SCALE;
    /* Знаменатель 2^30 даёт не более 30 десятичных знаков. */
    for (int digit = 0; digit < GRID_BITS; ++digit) {
        fraction *= 10;
        *text++ = (char)('0' + fraction / GRID_SCALE);
        fraction %= GRID_SCALE;
    }
    *text = '\0';
}

static bool write_points(const Point *points, size_t count)
{
    const char *path = "mandelbrot.csv";
    AtomicCsv csv;
    if (atomic_csv_open(&csv, path) != 0) {
        perror(path);
        return false;
    }
    int written = fputs("x,y\n", csv.stream);
    for (size_t i = 0; written >= 0 && i < count; ++i) {
        char x[GRID_BITS + 4], y[GRID_BITS + 4];
        format_coordinate(x, points[i].x);
        format_coordinate(y, points[i].y);
        written = fprintf(csv.stream, "%s,%s\n", x, y);
    }
    if (written < 0) {
        atomic_csv_abort(&csv);
        perror(path);
        return false;
    }
    if (atomic_csv_commit(&csv) != 0) {
        perror(path);
        return false;
    }
    return true;
}

int main(int argc, char **argv)
{
    size_t thread_count, point_count;
    if ((argc != 3 && argc != 4)
        || !positive_size(argv[1], &thread_count)
        || !positive_size(argv[2], &point_count)
        || (argc == 4 && strcmp(argv[3], "--no-output") != 0)) {
        fprintf(stderr, "Использование: %s nthreads npoints [--no-output]\n", argv[0]);
        return EXIT_FAILURE;
    }
    if (thread_count > SIZE_MAX / sizeof(pthread_t)
        || thread_count > SIZE_MAX / sizeof(Worker)
        || point_count > SIZE_MAX / sizeof(Point)) {
        fprintf(stderr, "Запрошенный размер слишком велик\n");
        return EXIT_FAILURE;
    }
    pthread_t *threads = malloc(thread_count * sizeof(*threads));
    Worker *workers = malloc(thread_count * sizeof(*workers));
    Point *points = malloc(point_count * sizeof(*points));
    if (!threads || !workers || !points) {
        fprintf(stderr, "Не удалось выделить память\n");
        free(points);
        free(workers);
        free(threads);
        return EXIT_FAILURE;
    }

    size_t block_count = point_count < MAX_BLOCKS ? point_count : MAX_BLOCKS;
    for (size_t i = 0; i < thread_count; ++i) {
        workers[i] = (Worker){
            .points = points,
            .point_count = point_count,
            .block_count = block_count,
            .first_block = group_offset(block_count, thread_count, i),
            .end_block = group_offset(block_count, thread_count, i + 1),
        };
    }

    size_t started = 0;
    double start, finish;
    GET_TIME(start);
    for (; started < thread_count; ++started) {
        int error = pthread_create(&threads[started], NULL, sample_points, &workers[started]);
        if (error != 0) {
            fprintf(stderr, "pthread_create: %s\n", strerror(error));
            break;
        }
    }
    for (size_t i = 0; i < started; ++i) {
        int error = pthread_join(threads[i], NULL);
        if (error != 0) {
            fprintf(stderr, "pthread_join: %s\n", strerror(error));
            return EXIT_FAILURE;
        }
    }
    GET_TIME(finish);

    bool ok = started == thread_count && (argc == 4 || write_points(points, point_count));
    if (ok) {
        printf("Elapsed time = %.9f seconds\n", finish - start);
    }
    free(points);
    free(workers);
    free(threads);
    return ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
