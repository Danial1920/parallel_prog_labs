CC ?= cc
PYTHON ?= python3
BIN_DIR ?= bin
CFLAGS ?= -O3

LAB_CPPFLAGS = -Icommon -D_XOPEN_SOURCE=700
LAB_CFLAGS = -std=c11 -Wall -Wextra -Wpedantic -pthread
LAB_LDLIBS = -lm
MANDELBROT_CFLAGS = -ffp-contract=off
ifneq ($(strip $(SANITIZE)),)
SANITIZER_FLAGS = -g -O1 -fno-omit-frame-pointer -fsanitize=$(SANITIZE)
endif

PROGRAMS = $(BIN_DIR)/mandelbrot $(BIN_DIR)/nbody \
           $(BIN_DIR)/pth_ll_rwl $(BIN_DIR)/pth_ll_my_rwl
TESTS = $(BIN_DIR)/test_mandelbrot_points $(BIN_DIR)/test_rwlock
COMPILE = $(CC) $(CPPFLAGS) $(LAB_CPPFLAGS) $(CFLAGS) $(LAB_CFLAGS) $(SANITIZER_FLAGS)
LINK = $(LDFLAGS) $(LDLIBS) $(LAB_LDLIBS)

.PHONY: all test clean compiler-info
all: $(PROGRAMS) $(TESTS)

$(BIN_DIR):
	mkdir -p "$@"

$(BIN_DIR)/mandelbrot: mandelbrot/mandelbrot.c mandelbrot/membership.h common/atomic_csv.h common/timer.h | $(BIN_DIR)
	$(COMPILE) $(MANDELBROT_CFLAGS) $(filter %.c,$^) -o "$@" $(LINK)

$(BIN_DIR)/test_mandelbrot_points: mandelbrot/test_points.c mandelbrot/membership.h | $(BIN_DIR)
	$(COMPILE) $(MANDELBROT_CFLAGS) $(filter %.c,$^) -o "$@" $(LINK)

$(BIN_DIR)/nbody: nbody/nbody.c common/atomic_csv.h common/timer.h | $(BIN_DIR)
	$(COMPILE) $(filter %.c,$^) -o "$@" $(LINK)

$(BIN_DIR)/pth_ll_rwl: rwlock/pth_ll_rwl.c common/my_rand.c common/my_rand.h common/timer.h | $(BIN_DIR)
	$(COMPILE) $(filter %.c,$^) -o "$@" $(LINK)

$(BIN_DIR)/pth_ll_my_rwl: rwlock/pth_ll_rwl.c rwlock/my_rwlock.c rwlock/my_rwlock.h common/my_rand.c common/my_rand.h common/timer.h | $(BIN_DIR)
	$(COMPILE) -DMY_RWLOCK $(filter %.c,$^) -o "$@" $(LINK)

$(BIN_DIR)/test_rwlock: rwlock/test_rwlock.c rwlock/my_rwlock.c rwlock/my_rwlock.h | $(BIN_DIR)
	$(COMPILE) $(filter %.c,$^) -o "$@" $(LINK)

test: all
	LAB1_BIN_DIR="$(abspath $(BIN_DIR))" $(PYTHON) mandelbrot/test_mandelbrot.py
	LAB1_BIN_DIR="$(abspath $(BIN_DIR))" $(PYTHON) nbody/test_nbody.py
	LAB1_BIN_DIR="$(abspath $(BIN_DIR))" $(PYTHON) rwlock/test_list.py

compiler-info:
	@$(CC) --version

clean:
	rm -f $(PROGRAMS) $(TESTS)
	@if [ -d "$(BIN_DIR)" ]; then rmdir "$(BIN_DIR)" 2>/dev/null || true; fi
