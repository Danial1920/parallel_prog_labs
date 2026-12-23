#ifndef MANDELBROT_MEMBERSHIP_H
#define MANDELBROT_MEMBERSHIP_H

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

enum { GRID_BITS = 30, MAX_STEPS = 1000 };
#define GRID_SCALE (INT64_C(1) << GRID_BITS)

static inline uint64_t ceil_norm(uint64_t squared)
{
    uint64_t root = (uint64_t)sqrt((double)squared);
    /* sqrt даёт начальную оценку, обе границы проверяются точно. */
    while (root * root < squared) {
        ++root;
    }
    while (root > 0 && (root - 1) * (root - 1) >= squared) {
        --root;
    }
    return root;
}

static inline uint64_t next_radius(uint64_t radius, uint64_t norm, uint64_t rounding)
{
    /* |z² − u²| ≤ (2|u| + r)r. Все аргументы в единицах сетки. */
    return ((2 * norm + radius) * radius + GRID_SCALE - 1) / GRID_SCALE + rounding;
}

/* Сертификат для c=(x+i*y)/GRID_SCALE. rounding покрывает округление
 * центра при каждом шаге и возможную погрешность представления c. */
static inline bool mandelbrot_certify(int64_t x, int64_t y, uint64_t rounding)
{
    const int64_t limit = 2 * GRID_SCALE;
    const uint64_t capture_radius = GRID_SCALE / 65536;
    int64_t real = 0, imag = 0;
    int64_t capture_real = 0, capture_imag = 0;
    uint64_t orbit_radius = 0, image_radius = capture_radius;
    int capture_start = 0, restart = 16;

    for (int step = 0; step <= MAX_STEPS; ++step) {
        if (real <= -limit || real >= limit || imag <= -limit || imag >= limit) {
            return false;
        }
        int64_t real_squared = real * real;
        int64_t imag_squared = imag * imag;
        uint64_t norm = ceil_norm((uint64_t)real_squared + (uint64_t)imag_squared);
        if (norm + orbit_radius >= (uint64_t)limit) {
            return false;
        }

        if (image_radius > 0) {
            if (norm + image_radius >= (uint64_t)limit) {
                image_radius = 0;
            } else if (step > capture_start) {
                uint64_t distance = (uint64_t)llabs(real - capture_real)
                    + (uint64_t)llabs(imag - capture_imag);
                /* Весь образ попал в исходный круг. Значит этот отрезок
                 * орбиты можно повторять для любой точки в круге. */
                if (distance + image_radius <= capture_radius) {
                    return true;
                }
            }
        }
        if (step == MAX_STEPS) {
            break;
        }
        if (step == restart) {
            restart *= 2;
            if (orbit_radius <= capture_radius && norm + capture_radius < (uint64_t)limit) {
                capture_real = real;
                capture_imag = imag;
                capture_start = step;
                image_radius = capture_radius;
            }
        }

        int64_t next_real = x + (real_squared - imag_squared) / GRID_SCALE;
        imag = y + (2 * real * imag) / GRID_SCALE;
        real = next_real;
        orbit_radius = next_radius(orbit_radius, norm, rounding);
        if (image_radius > 0) {
            image_radius = next_radius(image_radius, norm, rounding);
        }
    }
    return false;
}

static inline bool mandelbrot_contains(double x, double y)
{
    if (!(fabs(x) < 2 && fabs(y) < 2)) {
        return false;
    }
    double scaled_x = x * GRID_SCALE, scaled_y = y * GRID_SCALE;
    int64_t grid_x = (int64_t)scaled_x, grid_y = (int64_t)scaled_y;
    /* Округление z² даёт <√2 единиц сетки. При округлении самого c
     * добавляется ещё <√2. */
    uint64_t rounding = scaled_x == (double)grid_x && scaled_y == (double)grid_y ? 2 : 3;
    return mandelbrot_certify(grid_x, grid_y, rounding);
}

#endif
