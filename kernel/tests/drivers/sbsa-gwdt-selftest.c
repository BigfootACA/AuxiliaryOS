// SPDX-License-Identifier: LGPL-3.0-or-later

#define TAG "sbsa-gwdt-test"
#include <defines.h>
#include <errno.h>
#include <kernel/core/driver.h>
#include <kernel/core/fdt.h>
#include <kernel/core/log.h>
#include <kernel/soc/watchdog.h>
#include <kernel/tests/selftest.h>
#include <libfdt.h>
#include <platform.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define FRAME_SIZE 0x1000U
#define WCS 0x000U
#define WOR 0x008U
#define IIDR 0xfccU

struct sbsa_case {
	uint64_t storage[128];
	fdt tree;
	device dev;
	device_mem memory[2];
	uint32_t control[FRAME_SIZE / sizeof(uint32_t)];
	uint32_t refresh[FRAME_SIZE / sizeof(uint32_t)];
	const driver *driver;
	of_match *match;
	bool probed;
	char id[32];
};

static unsigned int passed, failed;

static void check(bool good, const char *message)
{
	if (good) {
		passed++;
		return;
	}
	failed++;
	log_error("FAIL: %s", message);
}

static bool setup(struct sbsa_case *test, const char *id, unsigned int version, uint32_t timeout,
		  uint32_t control_size, uint32_t refresh_size)
{
	int root, node;

	memset(test, 0, sizeof(*test));
	test->tree = test->storage;
	if (fdt_create_empty_tree(test->tree, sizeof(test->storage)))
		return false;
	root = fdt_path_offset(test->tree, "/");
	node = fdt_add_subnode(test->tree, root, "watchdog");
	if (node < 0 || fdt_setprop_string(test->tree, node, "compatible", "arm,sbsa-gwdt") ||
	    (timeout && fdt_setprop_u32(test->tree, node, "timeout-sec", timeout)))
		return false;
	test->driver =
	    driver_find_by_compatible("arm,sbsa-gwdt", strlen("arm,sbsa-gwdt"), &test->match);
	if (!test->driver || !test->driver->probe || !test->driver->remove)
		return false;
	test->dev.data = calloc(1, test->driver->data_size);
	if (!test->dev.data)
		return false;
	strlcpy(test->id, id, sizeof(test->id));
	strlcpy(test->dev.id, test->id, sizeof(test->dev.id));
	test->dev.status = DEVICE_PROBING;
	test->dev.driver = (driver *)test->driver;
	of_node of = {
	    .fdt = &test->tree,
	    .node = node,
	    .match = test->match,
	};
	test->dev.of = of;
	test->memory[0] = (device_mem){
	    .next = &test->memory[1],
	    .base = (uintptr_t)test->control,
	    .length = control_size,
	};
	test->memory[1] = (device_mem){
	    .base = (uintptr_t)test->refresh,
	    .length = refresh_size,
	};
	test->dev.res = &test->memory[0];
	test->control[IIDR / sizeof(uint32_t)] = version << 16;
	return true;
}

static void teardown(struct sbsa_case *test)
{
	if (test->probed)
		(void)test->driver->remove(&test->dev);
	free(test->dev.data);
	free(test);
}

static bool wait_running(watchdog_device *watchdog)
{
	for (unsigned int i = 0; i < 200; i++) {
		if (__atomic_load_n(&watchdog->running, __ATOMIC_ACQUIRE))
			return true;
		task_msleep(10);
	}
	return false;
}

/* The supervisor, of the highest priority, has run before probe goes on. */
static void supervisor_first(watchdog_device *watchdog)
{
	(void)wait_running(watchdog);
}

static void test_version(unsigned int version, uint32_t timeout)
{
	struct sbsa_case *test = zalloc(sizeof(*test));
	watchdog_device *watchdog;
	uint64_t ticks, written;
	uint32_t word;

	if (!test) {
		check(false, "allocate an SBSA watchdog fixture");
		return;
	}
	if (!setup(test, version ? "sbsa-v1" : "sbsa-v0", version, timeout, FRAME_SIZE,
		   FRAME_SIZE)) {
		check(false, "build an SBSA watchdog fixture");
		free(test);
		return;
	}
	watchdog_test_registered = supervisor_first;
	check(test->driver->probe(&test->dev) == 0, "probe an SBSA watchdog fixture");
	watchdog_test_registered = NULL;
	test->probed = true;
	watchdog = watchdog_get(test->id);
	check(watchdog && wait_running(watchdog), "arm the SBSA watchdog through its supervisor");
	if (!watchdog) {
		teardown(test);
		return;
	}
	check(test->control[WCS / 4] == 1U, "enable the SBSA control register");
	ticks = (uint64_t)arm_read_cntfrq() * watchdog->timeout / 2U;
	if (version)
		ticks = MIN(ticks, ULL(0x0000ffffffffffff));
	else
		ticks = MIN(ticks, (uint64_t)UINT32_MAX);
	written = test->control[WOR / 4];
	if (version)
		written |= (uint64_t)test->control[WOR / 4 + 1] << 32;
	check(written == ticks, "program the SBSA timeout width");
	if (version && timeout >= 100000)
		check(written >> 32, "use the v1 high timeout word");
	word = 0xdeadbeefU;
	test->refresh[0] = word;
	check(watchdog_ping(watchdog) == 0 && test->refresh[0] == 0, "refresh the SBSA watchdog");
	check(watchdog->handoff.ops &&
		  watchdog->handoff.ops->stop(&watchdog->handoff, watchdog) == 0,
	      "stop the SBSA watchdog for handoff");
	check(test->control[WCS / 4] == 0, "clear the SBSA enable bit");
	teardown(test);
}

static unsigned int takeovers, takeover_attempts;
static bool takeover_fails;

static int takeover_start(watchdog_device *watchdog)
{
	int r = EIO;

	__atomic_add_fetch(&takeover_attempts, 1, __ATOMIC_RELEASE);
	if (!__atomic_load_n(&takeover_fails, __ATOMIC_ACQUIRE) && !(r = watchdog->ops->start(watchdog)))
		__atomic_add_fetch(&takeovers, 1, __ATOMIC_RELEASE);
	return r;
}

static bool wait_count(const unsigned int *count, unsigned int wanted)
{
	for (unsigned int i = 0; i < 300; i++) {
		if (__atomic_load_n(count, __ATOMIC_ACQUIRE) >= wanted)
			return true;
		task_msleep(10);
	}
	return false;
}

static bool wait_word(const uint32_t *word, uint32_t wanted)
{
	for (unsigned int i = 0; i < 300; i++) {
		if (__atomic_load_n(word, __ATOMIC_ACQUIRE) == wanted)
			return true;
		task_msleep(10);
	}
	return false;
}

/* A takeover that fails leaves it counting: it is fed until one succeeds. */
static void test_takeover_retry(void)
{
	struct sbsa_case *test = zalloc(sizeof(*test));
	watchdog_device *watchdog;
	uint32_t ticks;

	if (!test) {
		check(false, "allocate a failing takeover fixture");
		return;
	}
	if (!setup(test, "sbsa-takeover", 0, 10, FRAME_SIZE, FRAME_SIZE)) {
		check(false, "build a failing takeover fixture");
		free(test);
		return;
	}
	test->control[WCS / 4] = 1U;
	takeovers = takeover_attempts = 0;
	takeover_fails = true;
	watchdog_test_start = takeover_start;
	check(test->driver->probe(&test->dev) == 0, "probe a watchdog whose takeover fails");
	test->probed = true;
	watchdog = watchdog_get(test->id);
	check(watchdog && wait_count(&takeover_attempts, 3), "try the takeover again");
	if (watchdog) {
		__atomic_store_n(&test->refresh[0], 0xdeadbeefU, __ATOMIC_RELEASE);
		check(wait_word(&test->refresh[0], 0), "feed a watchdog that was not taken over");
		ticks = test->control[WOR / 4];
		__atomic_store_n(&test->control[WOR / 4], 1U, __ATOMIC_RELEASE);
		__atomic_store_n(&takeover_fails, false, __ATOMIC_RELEASE);
		check(wait_count(&takeovers, 1) && test->control[WOR / 4] == ticks, "program our timeout once taken over");
	}
	teardown(test);
	watchdog_test_start = NULL;
}

/* One the firmware left counting is known as running from the start and stops at handoff. */
static void test_found_running(void)
{
	struct sbsa_case *test = zalloc(sizeof(*test));
	watchdog_device *watchdog;

	if (!test) {
		check(false, "allocate a running SBSA fixture");
		return;
	}
	if (!setup(test, "sbsa-running", 0, 10, FRAME_SIZE, FRAME_SIZE)) {
		check(false, "build a running SBSA fixture");
		free(test);
		return;
	}
	test->control[WCS / 4] = 1U;
	takeovers = takeover_attempts = 0;
	takeover_fails = false;
	watchdog_test_start = takeover_start;
	check(test->driver->probe(&test->dev) == 0, "probe a running SBSA watchdog");
	test->probed = true;
	watchdog = watchdog_get(test->id);
	check(watchdog && wait_running(watchdog), "know a watchdog found counting as running");
	check(wait_count(&takeovers, 1), "start a watchdog found running again");
	/* A ping waits for the takeover to let go of the watchdog. */
	if (watchdog)
		check(watchdog_ping(watchdog) == 0 && watchdog->handoff.ops->stop(&watchdog->handoff, watchdog) == 0 &&
			  test->control[WCS / 4] == 0,
		      "stop a watchdog found running at handoff");
	teardown(test);
	watchdog_test_start = NULL;
}

static void test_reject(void)
{
	struct sbsa_case *test = zalloc(sizeof(*test));

	if (!test) {
		check(false, "allocate a rejected SBSA fixture");
		return;
	}
	if (!setup(test, "sbsa-v2", 2, 10, FRAME_SIZE, FRAME_SIZE)) {
		check(false, "build an unsupported-version fixture");
		free(test);
		return;
	}
	check(test->driver->probe(&test->dev) == EINVAL,
	      "reject an unsupported SBSA watchdog version");
	test->probed = true;
	teardown(test);
	test = zalloc(sizeof(*test));
	if (!test) {
		check(false, "allocate a short SBSA fixture");
		return;
	}
	if (!setup(test, "sbsa-short-control", 0, 10, IIDR, FRAME_SIZE)) {
		check(false, "build a short control fixture");
		free(test);
		return;
	}
	check(test->driver->probe(&test->dev) == ERANGE, "reject a short SBSA control frame");
	test->probed = true;
	teardown(test);
	test = zalloc(sizeof(*test));
	if (!test) {
		check(false, "allocate a short refresh fixture");
		return;
	}
	if (!setup(test, "sbsa-short-refresh", 0, 10, FRAME_SIZE, 0)) {
		check(false, "build a short refresh fixture");
		free(test);
		return;
	}
	check(test->driver->probe(&test->dev) == ERANGE, "reject a short SBSA refresh frame");
	test->probed = true;
	teardown(test);
}

static int sbsa_gwdt_test(void)
{
	passed = failed = 0;
	test_version(0, 10);
	test_version(1, 100000);
	test_found_running();
	test_takeover_retry();
	test_reject();
	log_info("SBSA watchdog: %u passed, %u failed", passed, failed);
	return failed ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(sbsa_gwdt, "sbsa-gwdt", "ARM SBSA generic watchdog", sbsa_gwdt_test,
			 SELFTEST_ALLOW_ENODEV);
