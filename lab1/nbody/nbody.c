#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <math.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "atomic_csv.h"
#include "timer.h"

static const double G = 6.67430e-11;
static const char collision_error[] = "Положения двух тел совпали (сингулярность).";

typedef struct {
    double x, y, z;
} Vector;

typedef struct {
    double mass;
    Vector position, velocity;
} Body;

typedef enum { PAIRS, DIRECT } Method;

typedef struct {
    double end, dt;
    uint64_t final_step;
    size_t threads;
    Method method;
    bool output;
    const char *input;
} Options;

typedef struct {
    pthread_mutex_t mutex;
    pthread_cond_t changed;
    bool started;
    size_t arrived, generation;
    const char *error;
} Gate;

typedef struct {
    Options options;
    size_t count;
    Body *initial, *buffer;
    Vector *velocity_changes;
    bool ordinary_masses;
    FILE *csv;
    Gate gate;
} Simulation;

typedef struct {
    Simulation *simulation;
    size_t id;
} Worker;

static const char *skip_space(const char *text)
{
    while (isspace((unsigned char)*text))
        ++text;
    return text;
}

static bool parse_double(const char *text, const char **rest, double *value)
{
    char *end;
    errno = 0;
    *value = strtod(text, &end);
    *rest = end;
    return end != text && isfinite(*value) && !(errno == ERANGE && *value == 0.0);
}

static bool parse_count(const char *text, size_t *value)
{
    text = skip_space(text);
    if (*text == '-')
        return false;

    char *end;
    errno = 0;
    uintmax_t count = strtoumax(text, &end, 10);
    if (end == text || errno || *skip_space(end) || count == 0 || count > SIZE_MAX)
        return false;
    *value = (size_t)count;
    return true;
}

typedef struct {
    uint64_t coefficient;
    int twos, fives;
} Decimal;

static void factor_decimal(Decimal *value)
{
    while (value->coefficient % 2 == 0) {
        value->coefficient /= 2;
        ++value->twos;
    }
    while (value->coefficient % 5 == 0) {
        value->coefficient /= 5;
        ++value->fives;
    }
}

static bool read_decimal(const char *text, Decimal *value)
{
    const char *cursor = skip_space(text);
    if (*cursor == '+')
        ++cursor;
    uint64_t coefficient = 0;
    int power = 0;
    bool fraction = false;
    for (; isdigit((unsigned char)*cursor) || (!fraction && *cursor == '.'); ++cursor) {
        if (*cursor == '.') {
            fraction = true;
            continue;
        }
        unsigned digit = (unsigned)(*cursor - '0');
        if (coefficient > (UINT64_MAX - digit) / 10)
            return false;
        coefficient = 10 * coefficient + digit;
        power -= fraction;
    }
    if (*cursor == 'e' || *cursor == 'E') {
        char *end;
        long exponent = strtol(cursor + 1, &end, 10);
        if (end == cursor + 1 || exponent < -10000 || exponent > 10000)
            return false;
        cursor = end;
        power += (int)exponent;
    }
    if (*cursor || !coefficient)
        return false;
    *value = (Decimal){coefficient, power, power};
    factor_decimal(value);
    return true;
}

static uint64_t decimal_final_step(const char *end, const char *dt, double ratio)
{
    // У десятичных кратных округление двоичного шага может дать лишний кадр.
    // Проверяем равенство исходных литералов только у ближайшего номера шага.
    Decimal t, h, step = {.coefficient = (uint64_t)round(ratio)};
    if (!step.coefficient || !read_decimal(end, &t) || !read_decimal(dt, &h))
        return 0;
    uint64_t index = step.coefficient;
    factor_decimal(&step);
    return t.twos == h.twos + step.twos && t.fives == h.fives + step.fives &&
           t.coefficient % h.coefficient == 0 && t.coefficient / h.coefficient == step.coefficient
               ? index : 0;
}

static bool parse_options(int argc, char **argv, Options *options)
{
    if (argc < 3)
        return false;

    *options = (Options){.dt = 0.01, .threads = 1, .method = PAIRS,
                         .output = true, .input = argv[2]};
    const char *rest;
    const char *dt = "0.01";
    if (!parse_double(argv[1], &rest, &options->end) ||
        *rest || options->end < 0.0)
        return false;

    for (int i = 3; i < argc; ++i) {
        const char *option = argv[i];
        if (strcmp(option, "--no-output") == 0) {
            options->output = false;
            continue;
        }
        if (++i == argc)
            return false;

        if (strcmp(option, "--threads") == 0) {
            if (!parse_count(argv[i], &options->threads))
                return false;
        } else if (strcmp(option, "--dt") == 0) {
            if (!parse_double(argv[i], &rest, &options->dt) ||
                *rest || options->dt <= 0.0)
                return false;
            dt = argv[i];
        } else if (strcmp(option, "--method") == 0) {
            if (strcmp(argv[i], "pairs") == 0)
                options->method = PAIRS;
            else if (strcmp(argv[i], "direct") == 0)
                options->method = DIRECT;
            else
                return false;
        } else {
            return false;
        }
    }
    double ratio = options->end / options->dt;
    if (ratio < 0x1p53)
        options->final_step = decimal_final_step(argv[1], dt, ratio);
    return true;
}

static bool parse_body(const char *line, Body *body)
{
    double v[7];
    for (size_t i = 0; i < 7; ++i) {
        line = skip_space(line);
        if (!parse_double(line, &line, &v[i]) || (*line && !isspace((unsigned char)*line)))
            return false;
    }
    if (*skip_space(line) || v[0] <= 0.0)
        return false;

    *body = (Body){v[0], {v[1], v[2], v[3]}, {v[4], v[5], v[6]}};
    return true;
}

static Body *read_bodies(const char *path, size_t *count, struct stat *identity)
{
    FILE *input = fopen(path, "r");
    if (!input) {
        perror(path);
        return NULL;
    }

    char *line = NULL;
    size_t capacity = 0;
    Body *bodies = NULL;
    bool valid = false;
    if (fstat(fileno(input), identity) != 0) {
        perror(path);
        goto done;
    }
    ssize_t length = getline(&line, &capacity, input);
    if (length < 0 || memchr(line, '\0', (size_t)length) ||
        !parse_count(line, count) || *count > SIZE_MAX / sizeof(*bodies)) {
        fprintf(stderr, "%s: некорректное число тел в первой строке.\n", path);
        goto done;
    }

    bodies = malloc(*count * sizeof(*bodies));
    if (!bodies) {
        perror("malloc");
        goto done;
    }

    for (size_t i = 0; i < *count; ++i) {
        length = getline(&line, &capacity, input);
        if (length < 0 || memchr(line, '\0', (size_t)length) ||
            !parse_body(line, &bodies[i])) {
            fprintf(stderr, "%s: некорректные данные тела %zu в строке %zu.\n",
                    path, i + 1, i + 2);
            goto done;
        }
    }
    if (getline(&line, &capacity, input) >= 0 || !feof(input) || ferror(input)) {
        fprintf(stderr, "%s: ожидалось ровно %zu строк с данными тел.\n", path, *count);
        goto done;
    }
    valid = true;

done:
    free(line);
    fclose(input);
    if (!valid) {
        free(bodies);
        return NULL;
    }
    return bodies;
}

static bool wait_for_start(Gate *gate)
{
    pthread_mutex_lock(&gate->mutex);
    while (!gate->started && !gate->error)
        pthread_cond_wait(&gate->changed, &gate->mutex);
    bool running = !gate->error;
    pthread_mutex_unlock(&gate->mutex);
    return running;
}

static void stop_simulation(Gate *gate, const char *error)
{
    pthread_mutex_lock(&gate->mutex);
    if (!gate->error)
        gate->error = error;
    pthread_cond_broadcast(&gate->changed);
    pthread_mutex_unlock(&gate->mutex);
}

static bool wait_for_workers(Gate *gate, size_t threads)
{
    pthread_mutex_lock(&gate->mutex);
    if (!gate->error) {
        size_t generation = gate->generation;
        if (++gate->arrived == threads) {
            gate->arrived = 0;
            ++gate->generation;
            pthread_cond_broadcast(&gate->changed);
        } else {
            // Счётчик поколения различает соседние проходы через барьер.
            while (gate->generation == generation && !gate->error)
                pthread_cond_wait(&gate->changed, &gate->mutex);
        }
    }
    bool running = !gate->error;
    pthread_mutex_unlock(&gate->mutex);
    return running;
}

static Vector add(Vector a, Vector b)
{
    return (Vector){a.x + b.x, a.y + b.y, a.z + b.z};
}

static Vector subtract(Vector a, Vector b)
{
    return (Vector){a.x - b.x, a.y - b.y, a.z - b.z};
}

static Vector scale(Vector v, double factor)
{
    return (Vector){v.x * factor, v.y * factor, v.z * factor};
}

static bool finite_vector(Vector v)
{
    return isfinite(v.x) && isfinite(v.y) && isfinite(v.z);
}

static bool same_position(Vector a, Vector b)
{
    return a.x == b.x && a.y == b.y && a.z == b.z;
}

static double scaled_component(double delta, double factor, int power)
{
    int delta_power;
    double part = frexp(delta, &delta_power);
    return scalbn(part * factor, power + delta_power);
}

static Vector scaled_velocity_change(Vector delta, double factor, int power, double mass)
{
    int mass_power;
    factor *= frexp(mass, &mass_power);
    power += mass_power;
    return (Vector){
        scaled_component(delta.x, factor, power),
        scaled_component(delta.y, factor, power),
        scaled_component(delta.z, factor, power),
    };
}

// Приращения скорости используют общее направление взаимодействия и массу другого тела.
static const char *pair_velocity_changes(const Body *a, const Body *b, double h, bool ordinary,
                                         Vector *a_change, Vector *b_change)
{
    Vector delta = subtract(b->position, a->position);
    double square = delta.x * delta.x + delta.y * delta.y + delta.z * delta.z;
    if (ordinary && square >= 0x1p-128 && square <= 0x1p128) {
        double factor = (G * h) / (square * sqrt(square));
        *a_change = scale(delta, factor * b->mass);
        if (b_change)
            *b_change = scale(delta, -factor * a->mass);
        return NULL;
    }

    double largest = fmax(fabs(delta.x), fmax(fabs(delta.y), fabs(delta.z)));
    if (largest == 0.0)
        return collision_error;
    if (!isfinite(largest))
        return "Разность координат выходит за пределы представления double.";

    // Собираем степени двойки отдельно, чтобы произведения масс и r³
    // не переполнялись и не терялись до вычисления приращения скорости.
    int radius_power, step_power;
    frexp(largest, &radius_power);
    Vector scaled = {
        scalbn(delta.x, -radius_power),
        scalbn(delta.y, -radius_power),
        scalbn(delta.z, -radius_power),
    };
    square = scaled.x * scaled.x + scaled.y * scaled.y + scaled.z * scaled.z;
    double factor = (G * frexp(h, &step_power)) / (square * sqrt(square));
    int power = step_power - 3 * radius_power;
    *a_change = scaled_velocity_change(delta, factor, power, b->mass);
    if (b_change)
        *b_change = scaled_velocity_change(delta, -factor, power, a->mass);
    if (!finite_vector(*a_change) || (b_change && !finite_vector(*b_change)))
        return "Приращение скорости выходит за пределы представления double.";
    return NULL;
}

static const char *accumulate_pairs(const Simulation *sim, size_t id, const Body *bodies,
                                    double h, bool ordinary)
{
    Vector *local = sim->velocity_changes + id * sim->count;
    memset(local, 0, sim->count * sizeof(*local));

    // У меньших i больше пар, поэтому внешние индексы распределяем циклически.
    for (size_t i = id; i + 1 < sim->count; i += sim->options.threads) {
        for (size_t j = i + 1; j < sim->count; ++j) {
            Vector i_change, j_change;
            const char *error = pair_velocity_changes(&bodies[i], &bodies[j], h, ordinary,
                                                      &i_change, &j_change);
            if (error)
                return error;
            local[i] = add(local[i], i_change);
            local[j] = add(local[j], j_change);
        }
    }
    return NULL;
}

static Vector reduce_velocity_change(const Simulation *sim, size_t i)
{
    Vector total = {0};
    for (size_t worker = 0; worker < sim->options.threads; ++worker)
        total = add(total, sim->velocity_changes[worker * sim->count + i]);
    return total;
}

static const char *direct_velocity_change(size_t count, size_t i, const Body *bodies,
                                          double h, bool ordinary, Vector *total)
{
    *total = (Vector){0};
    for (size_t j = 0; j < count; ++j) {
        if (i == j)
            continue;
        Vector change;
        const char *error = pair_velocity_changes(&bodies[i], &bodies[j], h, ordinary,
                                                  &change, NULL);
        if (error)
            return error;
        *total = add(*total, change);
    }
    return NULL;
}

static bool write_header(FILE *csv, size_t count)
{
    if (fputc('t', csv) == EOF)
        return false;
    for (size_t i = 1; i <= count; ++i) {
        if (fprintf(csv, ",x%zu,y%zu", i, i) < 0)
            return false;
    }
    return fputc('\n', csv) != EOF;
}

static bool write_row(FILE *csv, double time, const Body *bodies, size_t count)
{
    if (fprintf(csv, "%.17g", time) < 0)
        return false;
    for (size_t i = 0; i < count; ++i) {
        if (fprintf(csv, ",%.17g,%.17g", bodies[i].position.x, bodies[i].position.y) < 0)
            return false;
    }
    return fputc('\n', csv) != EOF;
}

static bool ordinary_scale(double value)
{
    return value >= 0x1p-128 && value <= 0x1p128;
}

static Vector advance_position(Body body, double h)
{
    return (Vector){
        fma(h, body.velocity.x, body.position.x),
        fma(h, body.velocity.y, body.position.y),
        fma(h, body.velocity.z, body.position.z),
    };
}

static void *simulate(void *arg)
{
    Worker *worker = arg;
    Simulation *sim = worker->simulation;
    Gate *gate = &sim->gate;
    if (!wait_for_start(gate))
        return NULL;

    size_t threads = sim->options.threads;
    size_t id = worker->id;
    size_t base = sim->count / threads;
    size_t remainder = sim->count % threads;
    size_t begin = id * base + (id < remainder ? id : remainder);
    size_t end = begin + base + (id < remainder);
    Body *previous = sim->initial;
    Body *next = sim->buffer;
    FILE *csv = id == 0 ? sim->csv : NULL;
    const char *error = NULL;

    if (csv && (!write_header(csv, sim->count) || !write_row(csv, 0.0, previous, sim->count))) {
        error = "Не удалось записать начальное состояние в nbody.csv.";
        goto failed;
    }

    double time = 0.0;
    for (uint64_t step = 1; time < sim->options.end; ++step) {
        // Номер шага позволяет вычислять метки без накопления ошибки сложения.
        double target = (double)step * sim->options.dt;
        if (target >= sim->options.end || step == sim->options.final_step)
            target = sim->options.end;
        if (target <= time) {
            error = "Шаг слишком мал для продвижения времени в double.";
            goto failed;
        }
        double h = target - time;
        bool ordinary = sim->ordinary_masses && ordinary_scale(h);

        if (sim->options.method == PAIRS) {
            error = accumulate_pairs(sim, id, previous, h, ordinary);
            if (error)
                goto failed;
            if (!wait_for_workers(gate, threads))
                return NULL;
        }

        for (size_t i = begin; i < end; ++i) {
            Vector change;
            if (sim->options.method == PAIRS) {
                change = reduce_velocity_change(sim, i);
            } else {
                error = direct_velocity_change(sim->count, i, previous, h, ordinary, &change);
                if (error)
                    goto failed;
            }

            Body old = previous[i];
            // Обе правые части явного метода Эйлера берутся на предыдущем шаге.
            next[i] = (Body){
                old.mass,
                advance_position(old, h),
                add(old.velocity, change),
            };
            if (!finite_vector(next[i].position) || !finite_vector(next[i].velocity)) {
                error = "Состояние тела выходит за пределы представления double.";
                goto failed;
            }
        }

        if (!wait_for_workers(gate, threads))
            return NULL;
        // Остальные потоки могут читать next, но запишут в него только через шаг.
        if (csv && !write_row(csv, target, next, sim->count)) {
            error = "Не удалось записать траекторию в nbody.csv.";
            goto failed;
        }
        Body *old = previous;
        previous = next;
        next = old;
        time = target;
    }

    // У последнего кадра (в том числе при t_end=0) нет следующего расчёта силы.
    for (size_t i = id; i + 1 < sim->count; i += threads) {
        for (size_t j = i + 1; j < sim->count; ++j) {
            if (same_position(previous[i].position, previous[j].position)) {
                error = collision_error;
                goto failed;
            }
        }
    }
    return NULL;

failed:
    stop_simulation(gate, error);
    return NULL;
}

static bool run_threads(Simulation *sim, pthread_t *threads, Worker *workers,
                        const AtomicCsv *output, double *elapsed)
{
    double start, finish;
    size_t created = 0;
    int status = 0;
    Gate *gate = &sim->gate;

    GET_TIME(start);
    for (; created < sim->options.threads; ++created) {
        status = pthread_create(&threads[created], NULL, simulate, &workers[created]);
        if (status)
            break;
    }

    if (status) {
        stop_simulation(gate, "Не удалось создать все потоки.");
        fprintf(stderr, "pthread_create: %s\n", strerror(status));
    } else {
        pthread_mutex_lock(&gate->mutex);
        gate->started = true;
        pthread_cond_broadcast(&gate->changed);
        pthread_mutex_unlock(&gate->mutex);
    }

    for (size_t i = 0; i < created; ++i) {
        status = pthread_join(threads[i], NULL);
        if (status) {
            fprintf(stderr, "pthread_join: %s\n", strerror(status));
            if (output->temporary)
                unlink(output->temporary);
            _Exit(EXIT_FAILURE);
        }
    }
    GET_TIME(finish);

    if (gate->error) {
        fprintf(stderr, "%s\n", gate->error);
        return false;
    }
    *elapsed = finish - start;
    return true;
}

static bool check_output_file(const char *path, const struct stat *input)
{
    struct stat destination;
    if (stat(path, &destination) != 0) {
        if (errno == ENOENT)
            return true;
        perror(path);
        return false;
    }
    if (input->st_dev == destination.st_dev && input->st_ino == destination.st_ino) {
        fprintf(stderr, "%s: входной и выходной файлы совпадают.\n", path);
        return false;
    }
    return true;
}

int main(int argc, char **argv)
{
    Simulation sim = {0};
    if (!parse_options(argc, argv, &sim.options)) {
        fprintf(stderr,
                "Использование: %s t_end input_file "
                "[--threads P] [--dt H] [--method pairs|direct] [--no-output]\n",
                argv[0]);
        return EXIT_FAILURE;
    }

    // При таком отношении конца интервала к шагу метки могут повторяться.
    if (sim.options.dt < sim.options.end - nextafter(sim.options.end, 0.0) ||
        sim.options.end / sim.options.dt >= 0x1p53) {
        fprintf(stderr, "Шаг слишком мал для заданного интервала времени.\n");
        return EXIT_FAILURE;
    }

    const char *path = "nbody.csv";
    struct stat input;
    sim.initial = read_bodies(sim.options.input, &sim.count, &input);
    if (!sim.initial)
        return EXIT_FAILURE;

    int result = EXIT_FAILURE;
    size_t p = sim.options.threads;
    pthread_t *threads = NULL;
    Worker *workers = NULL;
    if (sim.options.output && !check_output_file(path, &input))
        goto done;

    if (p > SIZE_MAX / sizeof(*threads) || p > SIZE_MAX / sizeof(*workers) ||
        (sim.options.method == PAIRS && p > SIZE_MAX / sizeof(*sim.velocity_changes) / sim.count)) {
        fprintf(stderr, "Слишком много потоков для заданного числа тел.\n");
        goto done;
    }

    sim.buffer = malloc(sim.count * sizeof(*sim.buffer));
    threads = malloc(p * sizeof(*threads));
    workers = malloc(p * sizeof(*workers));
    if (sim.options.method == PAIRS)
        sim.velocity_changes = calloc(p * sim.count, sizeof(*sim.velocity_changes));
    if (!sim.buffer || !threads || !workers ||
        (sim.options.method == PAIRS && !sim.velocity_changes)) {
        fprintf(stderr, "Не удалось выделить память для расчёта.\n");
        goto done;
    }
    for (size_t i = 0; i < p; ++i)
        workers[i] = (Worker){&sim, i};

    sim.ordinary_masses = true;
    for (size_t i = 0; i < sim.count; ++i)
        sim.ordinary_masses = sim.ordinary_masses && ordinary_scale(sim.initial[i].mass);

    int status = pthread_mutex_init(&sim.gate.mutex, NULL);
    if (status) {
        fprintf(stderr, "pthread_mutex_init: %s\n", strerror(status));
        goto done;
    }
    status = pthread_cond_init(&sim.gate.changed, NULL);
    if (status) {
        fprintf(stderr, "pthread_cond_init: %s\n", strerror(status));
        pthread_mutex_destroy(&sim.gate.mutex);
        goto done;
    }

    double elapsed;
    AtomicCsv output = {0};
    if (sim.options.output && atomic_csv_open(&output, path) != 0) {
        perror(path);
    } else {
        sim.csv = output.stream;
        if (run_threads(&sim, threads, workers, &output, &elapsed) &&
            (!sim.options.output || check_output_file(path, &input))) {
            if (sim.options.output && atomic_csv_commit(&output) != 0) {
                perror(path);
            } else {
                printf("Elapsed time = %.9f seconds\n", elapsed);
                result = EXIT_SUCCESS;
            }
        }
        atomic_csv_abort(&output);
    }

    pthread_cond_destroy(&sim.gate.changed);
    pthread_mutex_destroy(&sim.gate.mutex);
done:
    free(sim.velocity_changes);
    free(workers);
    free(threads);
    free(sim.buffer);
    free(sim.initial);
    return result;
}
