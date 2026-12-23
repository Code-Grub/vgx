/*
 * vgx maths test pack: the checks and benchmarks that need no GPU. Plain
 * C, so the same file runs on the Vita, on a PC (C versions only) and on a
 * PC under qemu-arm (C and NEON versions).
 *
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 */
#ifndef MATHCHECK_H
#define MATHCHECK_H

#include <stdint.h>

/* One finished line of output (no newline). */
typedef void (*mcLogFn)(const char *line);
/* Microseconds from any fixed start. */
typedef uint64_t (*mcClockFn)(void);

typedef struct {
	const char *name;  /* short, upper case, for the result screen */
	const char *what;
	int passed;
	char note[64];     /* largest error or what went wrong */
} mcResult;

#define MC_MAX_TESTS 24

/* Run every check. Fills results, returns how many there are. */
int mathcheckRun(mcLogFn log, mcResult *results);

/* Time each function's C and NEON versions (only C where there is no
 * NEON). minUs is how long each measurement must run at least; the
 * fastest of three is reported. */
void mathcheckBench(mcLogFn log, mcClockFn clock, unsigned int minUs);

/* "1.23e-07" without the C library's float printing. */
void mcFormatE(char *buf, double v);

#endif
