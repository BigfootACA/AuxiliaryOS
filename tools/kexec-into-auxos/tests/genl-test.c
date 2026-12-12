// SPDX-License-Identifier: GPL-2.0
/*
 * genl-test: check the kexec-auxos family on a device with the module
 * loaded and nothing planned. Run as root; it plans, never arms, and
 * leaves the module idle. Prints PASS/FAIL per check.
 *	kexec-into-auxos-genl-test
 */
#include <errno.h>
#include <inttypes.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <linux/memfd.h>
#include "kexec-into-auxos-genl.h"

static int pass, fail;

static void check(bool ok, const char *name)
{
	printf("%s: %s\n", ok ? "PASS" : "FAIL", name);
	if (ok)
		pass++;
	else
		fail++;
}

static uint32_t state(void)
{
	uint32_t s = UINT32_MAX;

	if (kia_state(&s) < 0)
		return UINT32_MAX;
	return s;
}

/* The start of the first System RAM range in /proc/iomem, page aligned. */
static uint64_t first_ram(void)
{
	FILE *f = fopen("/proc/iomem", "r");
	char line[256];
	uint64_t start = 0;

	if (!f)
		return 0;
	while (fgets(line, sizeof(line), f))
		if (line[0] != ' ' && strstr(line, ": System RAM")) {
			start = strtoull(line, NULL, 16);
			break;
		}
	fclose(f);
	return (start + 0xfff) & ~0xfffULL;
}

/* A one-page destination the module places. */
static int plan_one_page(struct kexec_into_auxos_plan *plan)
{
	memset(plan, 0, sizeof(*plan));
	plan->count = 1;
	plan->range[0].dest = KEXEC_INTO_AUXOS_DEST_AUTO;
	plan->range[0].len = 4096;
	return kia_plan(plan);
}

static void on_alarm(int sig)
{
	(void)sig;
}

static double now(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

int main(void)
{
	static struct kexec_into_auxos_plan plan;
	struct sigaction sa = { .sa_handler = on_alarm };
	uint64_t ram = first_ram();
	int fds[2], r, err, status;
	double t;
	pid_t child;

	setvbuf(stdout, NULL, _IOLBF, 0);
	if (kia_open() < 0) {
		perror("kexec-auxos");
		return 2;
	}
	if (state() != KEXEC_INTO_AUXOS_STATE_IDLE || !ram) {
		fprintf(stderr, "the module must be idle (state %u), RAM at %#" PRIx64 "\n", state(), ram);
		return 2;
	}

	/* an explicit START with a LEN that page alignment wraps to 0 */
	memset(&plan, 0, sizeof(plan));
	plan.count = 1;
	plan.range[0].dest = ram;
	plan.range[0].len = UINT64_MAX;
	r = kia_plan(&plan);
	err = errno;
	check(r < 0 && err == EINVAL, "PLAN refuses an explicit DEST whose length wraps");
	if (!r)
		kia_disarm();

	/* SEGMENT from a pipe nobody writes: refused at once, not read */
	if (plan_one_page(&plan) < 0 || pipe(fds) < 0) {
		perror("plan");
		return 2;
	}
	sigaction(SIGALRM, &sa, NULL);
	alarm(2);
	t = now();
	r = kia_segment_fd(&(struct kexec_into_auxos_segment){ .len = 4096,
			   .dest = plan.range[0].dest }, fds[0]);
	err = errno;
	t = now() - t;
	alarm(0);
	check(r < 0 && err == EBADF && t < 1.0, "SEGMENT refuses a pipe instead of blocking on it");
	close(fds[0]);
	close(fds[1]);
	kia_disarm();

	/* another socket may not add to the plan; it stays planned */
	if (plan_one_page(&plan) < 0) {
		perror("plan");
		return 2;
	}
	child = fork();
	if (!child) {
		static const char page[4096];

		kia_close();	/* the parent's socket stays open */
		if (kia_open() < 0)
			_exit(3);
		r = kia_segment(&(struct kexec_into_auxos_segment){ .len = sizeof(page),
				.dest = plan.range[0].dest }, page);
		err = errno;
		_exit(r < 0 && err == EPERM && state() == KEXEC_INTO_AUXOS_STATE_PLANNED ? 0 : 1);
	}
	waitpid(child, &status, 0);
	check(WIFEXITED(status) && WEXITSTATUS(status) == 0,
	      "another socket's SEGMENT is refused and the plan stays");

	/* closing the owner's socket before ARM drops the plan */
	kia_close();
	if (kia_open() < 0) {
		perror("kexec-auxos");
		return 2;
	}
	check(state() == KEXEC_INTO_AUXOS_STATE_IDLE, "closing the plan's socket drops the plan");

	printf("genl-test: %d passed, %d failed\n", pass, fail);
	return fail != 0;
}
