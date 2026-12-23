#include <stdio.h>
#include <stdlib.h>

#include "membership.h"

int main(void)
{
    if (!mandelbrot_contains(0.0, 0.0)
        || !mandelbrot_contains(-1.0, 0.0)
        || !mandelbrot_contains(-0.122561, 0.744862)
        || mandelbrot_contains(1.0, 0.0)
        || mandelbrot_contains(-2.0, 0.0)
        || mandelbrot_contains(0.250001, 0.0)
        || mandelbrot_contains(-0.21996357614101925, -0.77454637474055565)
        || mandelbrot_contains(NAN, 0.0)
        || mandelbrot_contains(-0.0314863614488452, -0.6516576206665261)) {
        fprintf(stderr, "Ошибка классификации контрольных точек\n");
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
