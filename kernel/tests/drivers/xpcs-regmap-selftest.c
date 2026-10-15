// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "xpcs-regmap-test"
#include <kernel/net/pcs-xpcs.h>
#include <kernel/tests/selftest.h>

struct xpcs_fixture {
	device parent;
	regmap *map;
	mii_bus *bus, *held;
	struct {
		uint32_t reg, value;
		bool used;
	} cells[8];
	uint32_t page, last_reg, last_value;
	unsigned int pages, reads, writes, checks;
	int page_error, read_error, write_error, destroy_result;
	bool indirect, yield, destroy_in_page, block_in_page;
	completion ready, release;
	struct task *workers[2];
	struct xpcs_worker {
		struct xpcs_fixture *fixture;
		unsigned int id;
	} args[2];
};

static struct xpcs_fixture *retained;

static uint32_t *xpcs_cell(struct xpcs_fixture *test, uint32_t reg)
{
	for (unsigned int i = 0; i < ARRAY_SIZE(test->cells); i++) {
		if (test->cells[i].used && test->cells[i].reg != reg)
			continue;
		test->cells[i].used = true;
		test->cells[i].reg = reg;
		return &test->cells[i].value;
	}
	return NULL;
}

static int xpcs_ram_read(void *context, uint32_t reg, uint32_t *value)
{
	struct xpcs_fixture *test = context;
	uint32_t csr = test->indirect ? (test->page << 8) | (reg / 4) : reg / 4;
	uint32_t *cell;

	test->reads++;
	test->last_reg = reg;
	if (test->read_error)
		return test->read_error;
	if (test->indirect && reg == 0x3fc) {
		*value = test->page;
		return 0;
	}
	cell = xpcs_cell(test, csr);
	if (!cell)
		return ENOSPC;
	*value = *cell;
	return 0;
}

static int xpcs_ram_write(void *context, uint32_t reg, uint32_t value)
{
	struct xpcs_fixture *test = context;
	uint32_t csr = test->indirect ? (test->page << 8) | (reg / 4) : reg / 4;
	uint32_t *cell;

	test->last_reg = reg;
	test->last_value = value;
	if (test->indirect && reg == 0x3fc) {
		test->pages++;
		if (test->page_error)
			return test->page_error;
		test->page = value;
		if (test->destroy_in_page) {
			test->destroy_in_page = false;
			test->destroy_result = xpcs_regmap_mdiobus_destroy(&test->bus);
		}
		if (test->block_in_page) {
			test->block_in_page = false;
			complete(&test->ready);
			if (wait_for_completion(&test->release))
				return EINTR;
		}
		if (test->yield)
			task_yield();
		return 0;
	}
	test->writes++;
	if (test->write_error)
		return test->write_error;
	cell = xpcs_cell(test, csr);
	if (!cell)
		return ENOSPC;
	*cell = value;
	return 0;
}

static const regmap_bus xpcs_ram_ops = {
	.read = xpcs_ram_read,
	.write = xpcs_ram_write,
};

static bool xpcs_check(struct xpcs_fixture *test, bool success, const char *message)
{
	test->checks++;
	if (!success)
		log_error("FAIL: %s", message);
	return success;
}

#define require(condition, message) \
	do { \
		if (!xpcs_check(test, condition, message)) \
			goto out; \
	} while (0)

static int xpcs_transaction_worker(void *arg)
{
	struct xpcs_worker *work = arg;
	struct xpcs_fixture *test = work->fixture;
	unsigned int devad = work->id + 3;
	uint16_t reg = work->id ? 0x3442 : 0x1242;

	for (unsigned int i = 1; i <= 64; i++) {
		uint16_t value = (work->id << 15) | i;
		int r = mdiobus_write_c45(test->bus, 0, devad, reg, value);

		if (r)
			return EIO;
		if (mdiobus_read_c45(test->bus, 0, devad, reg) != value)
			return EIO;
	}
	return 0;
}

static int xpcs_read_worker(void *arg)
{
	struct xpcs_fixture *test = arg;

	return mdiobus_read_c45(test->bus, 0, 1, 0x1234) == 0xbeef ? 0 : EIO;
}

static int xpcs_start(task **out, int (*run)(void *), void *arg)
{
	task *worker = task_create_kernel_ex("xpcs-ram", run, arg,
					   TASK_PRIORITY_DEFAULT, false);
	int r;

	if (!worker)
		return ENOMEM;
	r = task_start(worker);
	if (r) {
		task_free(worker);
		return r;
	}
	*out = worker;
	return 0;
}

static int xpcs_join(task **worker)
{
	int result, r;

	r = task_join(*worker, &result);
	if (r)
		return r;
	*worker = NULL;
	return result;
}

static int xpcs_run(unsigned int mode, unsigned int *checks)
{
	struct xpcs_fixture *test = zalloc(sizeof(*test));
	regmap_config config = {
		.reg_bits = 32, .val_bits = 32, .reg_stride = 4,
		.max_register = mode == 1 ? 0x7ffffc : 0x3fc,
	};
	int r = EIO, cleanup;

	if (!test)
		return ENOMEM;
	test->indirect = mode != 1;
	completion_init(&test->ready, "xpcs-page-ready");
	completion_init(&test->release, "xpcs-page-release");
	test->map = regmap_init(&test->parent, &xpcs_ram_ops, test, &config);
	require(test->map != NULL, "native RAM register provider registers");
	test->bus = xpcs_regmap_mdiobus_create(&test->parent, test->map, test->indirect);
	require(test->bus && test->bus->registered && test->bus->phy_mask == UINT32_MAX,
		"transport publishes a native MDIO bus without scanning physical PHYs");
	if (mode == 0) {
		require(!mdiobus_write_c45(test->bus, 0, 1, 0x1234, 0xbeef) &&
			test->page == 0x112 && test->last_reg == 0xd0 &&
			test->last_value == 0xbeef && test->pages == 1 && test->writes == 1,
			"indirect page and byte offset use the complete MMD register address");
		*xpcs_cell(test, 0x11234) = 0xdeadbeef;
		require(mdiobus_read_c45(test->bus, 0, 1, 0x1234) == 0xbeef,
			"32-bit transport values return only the low sixteen PCS bits");
		require(!mdiobus_write(test->bus, 0, 3, 0x5a5a) &&
			test->page == 0x1f00 && test->last_reg == 12 &&
			mdiobus_read_c45(test->bus, 0, 31, 3) == 0x5a5a,
			"Clause22 accesses vendor MMD31 through the same serialized bus");
		require(!mdiobus_write_c45(test->bus, 0, 31, 0xfffe, 0x2468) &&
			test->page == 0x1fff && test->last_reg == 0x3f8,
			"highest indirect page is neither truncated nor treated as a byte address");
	} else if (mode == 1) {
		require(!mdiobus_write_c45(test->bus, 0, 31, 0xffff, 0x1357) &&
			test->last_reg == 0x7ffffc && !test->pages &&
			mdiobus_read_c45(test->bus, 0, 31, 0xffff) == 0x1357,
			"direct mapping reaches the final CSR without a viewport write");
		require(!mdiobus_write(test->bus, 0, 2, 0xabcd) &&
			test->last_reg == 0x7c0008 && mdiobus_read(test->bus, 0, 2) == 0xabcd,
			"direct Clause22 access retains the vendor MMD address");
	} else if (mode == 2) {
		unsigned int accesses = test->pages + test->reads + test->writes;

		require(mdiobus_read(test->bus, 1, 0) == -ENODEV &&
			mdiobus_read(test->bus, 0, 32) == -EINVAL &&
			mdiobus_read(test->bus, -1, 0) == -EINVAL &&
			mdiobus_read_c45(test->bus, 0, 32, 0) == -EINVAL &&
			accesses == test->pages + test->reads + test->writes,
			"invalid PHY or register fields fail before register transactions");
		require(!xpcs_regmap_mdiobus_create(&test->parent, test->map, true) &&
			errno == EBUSY,
			"a second transport cannot interleave pages on the same map");
		regmap_config saved = test->map->config;

		test->map->config.reg_stride = 2;
		require(!xpcs_regmap_mdiobus_create(&test->parent, test->map, true) &&
			errno == EINVAL,
			"transport requires a word stride in the byte-addressed map");
		test->map->config = saved;
		test->map->config.max_register = 0x3f8;
		require(!xpcs_regmap_mdiobus_create(&test->parent, test->map, true) &&
			errno == EINVAL,
			"indirect transport requires the complete viewport window");
		test->map->config = saved;
	} else if (mode == 3) {
		test->page_error = EIO;
		require(mdiobus_read_c45(test->bus, 0, 1, 2) == -EIO && !test->reads,
			"page-select errors prevent data access and preserve negative MDIO errno");
		test->page_error = 0;
		test->read_error = EIO;
		require(mdiobus_read_c45(test->bus, 0, 1, 2) == -EIO,
			"data read errors are propagated");
		test->read_error = 0;
		test->write_error = EIO;
		require(mdiobus_write_c45(test->bus, 0, 1, 2, 0xabcd) == -EIO,
			"data write errors are propagated");
		test->write_error = 0;
		require(!mdiobus_write_c45(test->bus, 0, 1, 2, 0x9876) &&
			mdiobus_read_c45(test->bus, 0, 1, 2) == 0x9876,
			"a failed transaction does not poison later register access");
	} else if (mode == 4) {
		test->yield = true;
		for (unsigned int i = 0; i < 2; i++) {
			test->args[i] = (struct xpcs_worker){ .fixture = test, .id = i };
			require(!xpcs_start(&test->workers[i], xpcs_transaction_worker,
					    &test->args[i]),
				"concurrent register consumer starts");
		}
		for (unsigned int i = 0; i < 2; i++)
			require(!xpcs_join(&test->workers[i]),
				"page and data remain atomic across two real kernel workers");
		require(test->writes == 128 && test->reads == 128 && test->pages == 256,
			"both consumers complete every read and write across different pages");
	} else if (mode == 5) {
		require(!mdiobus_write_c45(test->bus, 0, 1, 0x1234, 0xbeef),
			"seed register for reentrant teardown");
		test->held = mdiobus_get(test->bus);
		mii_bus *original = test->bus;

		test->destroy_in_page = true;
		require(mdiobus_read_c45(test->bus, 0, 1, 0x1234) == 0xbeef &&
			test->destroy_result == EBUSY && test->bus == original &&
			test->bus->registered && test->map->registered,
			"teardown from an active page callback retains exact bus and context");
		require(!xpcs_regmap_mdiobus_destroy(&test->bus) && !test->bus,
			"same owner can retire after its transport callback finishes");
		unsigned int accesses = test->pages + test->reads + test->writes;

		require(mdiobus_read_c45(test->held, 0, 1, 0x1234) == -ENODEV &&
			accesses == test->pages + test->reads + test->writes,
			"external bus reference survives teardown without entering freed context");
	} else if (mode == 6) {
		require(!mdiobus_write_c45(test->bus, 0, 1, 0x1234, 0xbeef),
			"seed register for concurrent teardown");
		test->block_in_page = true;
		require(!xpcs_start(&test->workers[0], xpcs_read_worker, test) &&
			!wait_for_completion_timeout(&test->ready, 500),
			"read worker is inside the page-select callback");
		mii_bus *original = test->bus;

		require(xpcs_regmap_mdiobus_destroy(&test->bus) == EBUSY &&
			test->bus == original && test->bus->registered,
			"parallel teardown cannot unpublish an active transport");
		complete_all(&test->release);
		require(!xpcs_join(&test->workers[0]),
			"retained transport finishes its pending data access");
		require(!xpcs_regmap_mdiobus_destroy(&test->bus) && !test->bus,
			"parallel teardown retry finishes after the worker leaves");
	}
	r = 0;
out:
	complete_all(&test->release);
	for (unsigned int i = 0; i < 2; i++) {
		if (!test->workers[i])
			continue;
		cleanup = xpcs_join(&test->workers[i]);
		if (cleanup && test->workers[i]) {
			retained = test;
			*checks = test->checks;
			return cleanup;
		}
		if (cleanup && !r)
			r = cleanup;
	}
	test->page_error = test->read_error = test->write_error = 0;
	cleanup = xpcs_regmap_mdiobus_destroy(&test->bus);
	if (cleanup) {
		log_error("retained XPCS fixture after cleanup failure %d", cleanup);
		retained = test;
		*checks = test->checks;
		return cleanup;
	}
	if (test->held)
		mdiobus_put(test->held);
	if (test->map) {
		cleanup = regmap_exit(test->map);
		if (cleanup && !r)
			r = cleanup;
	}
	*checks = test->checks;
	free(test);
	return r;
}

static int xpcs_regmap_selftest(void)
{
	unsigned int total = 0;

	if (retained)
		return EBUSY;
	for (unsigned int mode = 0; mode < 7; mode++) {
		unsigned int checks = 0;
		int r = xpcs_run(mode, &checks);

		total += checks;
		log_info("XPCS regmap RAM mode %u: %u checks, result %d", mode, checks, r);
		if (r)
			return r;
	}
	log_info("XPCS regmap RAM self test done: 7 modes, %u checks, 0 failures", total);
	return 0;
}

REGISTER_DRIVER_SELFTEST(xpcs_regmap, "xpcs-regmap",
			 "XPCS MDIO register transport and teardown passed",
			 xpcs_regmap_selftest, SELFTEST_DEFAULT);
