/*
 * Host runner for the maths test pack's checks (examples/mathtest/
 * mathcheck.c). Built twice by tests/host/CMakeLists.txt: for this PC
 * (C versions only) and, when an ARM cross compiler and qemu-arm are
 * installed, for ARMv7 with NEON, run under qemu-arm -cpu cortex-a9.
 *   mathcheck_host [--bench]
 * Exit status 0 when every check passed.
 *
 * Copyright (c) 2026 the vgx contributors. zlib license, see LICENSE.
 */
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "mathcheck.h"

static void log_line(const char *line) { puts(line); fflush(stdout); }

static uint64_t now_us(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}

int main(int argc, char **argv)
{
	mcResult res[MC_MAX_TESTS];
	int n = mathcheckRun(log_line, res);
	int failed = 0;
	for (int i = 0; i < n; i++)
		failed += !res[i].passed;
	printf("DONE: %d of %d passed\n", n - failed, n);
	if (argc > 1 && strcmp(argv[1], "--bench") == 0)
		mathcheckBench(log_line, now_us, 20000);
	return failed ? 1 : 0;
}
