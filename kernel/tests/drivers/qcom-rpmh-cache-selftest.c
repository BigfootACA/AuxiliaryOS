// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "qcom-rpmh-cache-test"

#include"../../drivers/soc/qcom/rpmh-rsc/rpmh-rsc.h"
#include<kernel/tests/selftest.h>

#define CACHE_TEST_REGS 8192U
#define CACHE_TEST_PD_ADDR 0x00010000U
#define CACHE_TEST_BCM_ADDR 0x00020000U

typedef struct cache_test_rsc {
	rpmh_rsc rsc;
	uint8_t *regs;
	device owner;
	device client[2];
} cache_test_rsc;

static bool cache_test_vote(cache_test_rsc *fixture, unsigned int state,
			    uint32_t address, uint32_t data)
{
	rpmh_tcs_group *group = &fixture->rsc.groups[state];

	for (unsigned int i = 0; i < group->count * group->commands_per_tcs; i++) {
		unsigned int tcs = group->offset + i / group->commands_per_tcs;
		unsigned int command = i % group->commands_per_tcs;
		uint8_t *slot = fixture->regs + fixture->rsc.tcs_stride * tcs +
			rpmh_layout_v3.command_stride * command;
		if (mmio_read32(slot + rpmh_layout_v3.command_address) == address &&
		    mmio_read32(slot + rpmh_layout_v3.command_data) == data)
			return true;
	}
	return false;
}

static unsigned int cache_test_slots(cache_test_rsc *fixture, unsigned int state)
{
	uint64_t slots = fixture->rsc.groups[state].slots;
	unsigned int count = 0;

	while (slots) {
		count += slots & 1U;
		slots >>= 1;
	}
	return count;
}

static int cache_test_init(cache_test_rsc *fixture, const char *name)
{
	int r;

	fixture->regs = zalloc(CACHE_TEST_REGS);
	if (!fixture->regs)
		return ENOMEM;
	snprintf(fixture->owner.id, sizeof(fixture->owner.id), "%s", name);
	fixture->client[0] = (device){.parent = &fixture->owner};
	snprintf(fixture->client[0].id, sizeof(fixture->client[0].id),
		 "cache-test-client-0");
	fixture->client[1] = (device){.parent = &fixture->owner};
	snprintf(fixture->client[1].id, sizeof(fixture->client[1].id),
		 "cache-test-client-1");
	fixture->rsc = (rpmh_rsc){
		.dev = &fixture->owner,
		.base = fixture->regs,
		.tcs_base = fixture->regs,
		.size = CACHE_TEST_REGS,
		.tcs_size = CACHE_TEST_REGS,
		.registers = &rpmh_layout_v3,
		.tcs_stride = rpmh_layout_v3.tcs_stride,
		.groups[RPMH_SLEEP_TCS] = {
			.type = RPMH_SLEEP_TCS, .offset = 0, .count = 1,
			.commands_per_tcs = RPMH_MAX_COMMANDS,
		},
		.groups[RPMH_WAKE_TCS] = {
			.type = RPMH_WAKE_TCS, .offset = 1, .count = 1,
			.commands_per_tcs = RPMH_MAX_COMMANDS,
		},
		.groups[RPMH_ACTIVE_TCS] = {
			.type = RPMH_ACTIVE_TCS, .offset = 2, .count = 1,
			.commands_per_tcs = RPMH_MAX_COMMANDS,
		},
	};
	spinlock_init(&fixture->rsc.lock);
	r = rpmh_register_controller(&fixture->rsc);
	if (r != 0) {
		free(fixture->regs);
		fixture->regs = NULL;
	}
	return r;
}

static void cache_test_free(cache_test_rsc *fixture)
{
	(void)rpmh_unregister_controller(&fixture->rsc);
	free(fixture->regs);
	memzero(fixture, sizeof(*fixture));
}

static int qcom_rpmh_cache_selftest(void)
{
	static cache_test_rsc a, b;
	qcom_rpmh_command pd = {.address = CACHE_TEST_PD_ADDR, .data = 1};
	qcom_rpmh_command wake = {.address = CACHE_TEST_PD_ADDR, .data = 3};
	qcom_rpmh_command batch = {.address = CACHE_TEST_BCM_ADDR, .data = 0xaa};
	qcom_rpmh_command other = {.address = CACHE_TEST_BCM_ADDR, .data = 0xbb};
	qcom_rpmh_command many[RPMH_MAX_COMMANDS + 1];
	size_t one[1] = {1};
	unsigned int passed = 0, failed = 0;
	rpmh_cache_entry *cached;
	int r;

#define check(condition, what) do { \
	if (condition) \
		passed++; \
	else { \
		failed++; \
		log_error("FAIL: %s", what); \
	} \
} while (0)

	memzero(&a, sizeof(a));
	memzero(&b, sizeof(b));
	check(!cache_test_init(&a, "cache-test-rsc-a") &&
	      !cache_test_init(&b, "cache-test-rsc-b"),
	      "register two independent fake RPMh controllers");
	check(!qcom_rpmh_write(&a.client[0], QCOM_RPMH_SLEEP_STATE, &pd, 1) &&
	      !qcom_rpmh_write(&a.client[0], QCOM_RPMH_WAKE_ONLY_STATE, &wake, 1),
	      "record sleep and wake votes for a power domain");
	check(cache_test_vote(&a, RPMH_SLEEP_TCS, CACHE_TEST_PD_ADDR, 1) &&
	      cache_test_vote(&a, RPMH_WAKE_TCS, CACHE_TEST_PD_ADDR, 3),
	      "program the sleep and wake TCS values");
	check(cache_test_slots(&a, RPMH_SLEEP_TCS) == 1 &&
	      cache_test_slots(&a, RPMH_WAKE_TCS) == 1,
	      "allocate one slot for the power-domain address in each set");
	pd.data = 2;
	check(!qcom_rpmh_write(&a.client[1], QCOM_RPMH_SLEEP_STATE, &pd, 1) &&
	      cache_test_slots(&a, RPMH_SLEEP_TCS) == 1,
	      "share one RSC cache entry between two clients");
	pd.data = 1;
	check(!qcom_rpmh_write(&a.client[0], QCOM_RPMH_SLEEP_STATE, &pd, 1) &&
	      cache_test_slots(&a, RPMH_SLEEP_TCS) == 1,
	      "update a repeated address without consuming another slot");
	cached = rpmh_cache_find(&a.rsc, QCOM_RPMH_SLEEP_STATE, CACHE_TEST_PD_ADDR);
	check(cached && cached->valid && !cached->batch && cached->data == 1,
	      "keep the command data in the shared cache entry");

	check(!qcom_rpmh_write_batch(&a.client[0], QCOM_RPMH_SLEEP_STATE, &batch, one, 1),
	      "store a BCM sleep batch independently");
	check(a.rsc.dirty && a.rsc.batches[0].valid && a.rsc.batches[0].count == 1,
	      "mark the RSC dirty and retain the batch payload");
	check(!qcom_rpmh_invalidate(&a.client[0]) &&
	      !a.rsc.batches[0].valid && a.rsc.dirty &&
	      rpmh_cache_find(&a.rsc, QCOM_RPMH_SLEEP_STATE, CACHE_TEST_PD_ADDR),
	      "invalidate only the batch and preserve the single vote");
	check(!qcom_rpmh_write_batch(&a.client[0], QCOM_RPMH_SLEEP_STATE, &other, one, 1),
	      "replace the invalidated batch with a new payload");
	check(!qcom_rpmh_flush(&a.client[0]) && !a.rsc.dirty,
	      "flush the new batch and the preserved single votes");
	check(cache_test_vote(&a, RPMH_SLEEP_TCS, CACHE_TEST_PD_ADDR, 1) &&
	      cache_test_vote(&a, RPMH_WAKE_TCS, CACHE_TEST_PD_ADDR, 3),
	      "keep the power-domain sleep and wake values after batch replacement");
	check(cache_test_vote(&a, RPMH_SLEEP_TCS, CACHE_TEST_BCM_ADDR, 0xbb),
	      "flush only the replacement batch payload");

	check(!qcom_rpmh_invalidate(&a.client[0]) &&
	      !qcom_rpmh_write_batch(&a.client[1], QCOM_RPMH_WAKE_ONLY_STATE,
				     &batch, one, 1),
	      "store a wake-only batch after invalidation");
	a.rsc.tcs_size = rpmh_layout_v3.tcs_stride +
		rpmh_layout_v3.command_status + sizeof(uint32_t);
	check(qcom_rpmh_flush(&a.client[0]) == ERANGE && a.rsc.dirty,
	      "retain dirty state after a partial TCS write failure");
	a.rsc.tcs_size = CACHE_TEST_REGS;
	check(!qcom_rpmh_flush(&a.client[0]) && !a.rsc.dirty,
	      "retry the same batch successfully after the write range recovers");

	pd.data = 9;
	check(!qcom_rpmh_invalidate(&a.client[0]) &&
	      !qcom_rpmh_write(&b.client[0], QCOM_RPMH_SLEEP_STATE, &pd, 1),
	      "prepare two isolated controllers");
	check(cache_test_vote(&a, RPMH_SLEEP_TCS, CACHE_TEST_PD_ADDR, 1) &&
	      a.rsc.cache[0].data == 1 && b.rsc.cache[0].data == 9,
	      "keep controller caches and hardware values isolated");

	for (unsigned int i = 0; i < RPMH_MAX_COMMANDS; i++)
		many[i] = (qcom_rpmh_command){.address = 0x30000U + i, .data = i};
	check(!qcom_rpmh_invalidate(&a.client[0]) &&
	      !qcom_rpmh_write_batch(&a.client[0], QCOM_RPMH_SLEEP_STATE,
				     many, one, 1),
	      "store a batch with the maximum command count");
	one[0] = RPMH_MAX_COMMANDS + 1;
	check(qcom_rpmh_write_batch(&a.client[0], QCOM_RPMH_SLEEP_STATE,
				    many, one, 1) == EINVAL,
	      "reject an oversized batch");
	one[0] = 1;
	(void)qcom_rpmh_invalidate(&a.client[0]);
	for (unsigned int i = 0; i < RPMH_BATCH_ENTRIES; i++)
		check(!qcom_rpmh_write_batch(&a.client[0], QCOM_RPMH_SLEEP_STATE,
					     &batch, one, 1),
		      "fill a batch-cache entry");
	check(qcom_rpmh_write_batch(&a.client[0], QCOM_RPMH_SLEEP_STATE,
				    &batch, one, 1) == ENOSPC,
	      "report ENOSPC when the independent batch cache is full");

	for (unsigned int i = 0; i < RPMH_MAX_COMMANDS + 1; i++)
		many[i] = (qcom_rpmh_command){.address = 0x40000U + i, .data = i};
	for (unsigned int i = 0; i < RPMH_MAX_COMMANDS - 1; i++)
		check(!qcom_rpmh_write(&b.client[0], QCOM_RPMH_SLEEP_STATE, &many[i], 1),
		      "fill a sleep TCS slot");
	check(qcom_rpmh_write(&b.client[0], QCOM_RPMH_SLEEP_STATE,
			      &many[RPMH_MAX_COMMANDS - 1], 1) == ENOSPC,
	      "report ENOSPC when a static TCS group is full");

	cache_test_free(&a);
	check(!cache_test_init(&a, "cache-test-replay"),
	      "register a controller for mixed static replay");
	a.rsc.groups[RPMH_ACTIVE_TCS].count = 0;
	pd.data = 1;
	many[0] = batch;
	many[1] = other;
	many[1].address += 4;
	one[0] = 2;
	check(!qcom_rpmh_write(&a.client[0], QCOM_RPMH_SLEEP_STATE, &pd, 1) &&
	      !qcom_rpmh_write(&a.client[0], QCOM_RPMH_WAKE_ONLY_STATE, &wake, 1) &&
	      !qcom_rpmh_write_batch(&a.client[0], QCOM_RPMH_SLEEP_STATE, many, one, 1) &&
	      !qcom_rpmh_write_batch(&a.client[0], QCOM_RPMH_WAKE_ONLY_STATE, many, one, 1) &&
	      !qcom_rpmh_flush(&a.client[0]),
	      "flush BCM batches alongside power-domain single votes");
	mmio_write32(a.regs + rpmh_layout_v3.command_enable, BIT(7) | 7U);
	mmio_write32(a.regs + a.rsc.tcs_stride + rpmh_layout_v3.command_status,
		     RPMH_CMD_STATUS_COMPLETE);
	check(!qcom_rpmh_write(&a.client[0], QCOM_RPMH_ACTIVE_ONLY_STATE, &pd, 1) &&
	      a.rsc.dirty && !qcom_rpmh_flush(&a.client[0]),
	      "replay mixed static votes after borrowing the wake TCS");
	for (unsigned int state = RPMH_SLEEP_TCS; state <= RPMH_WAKE_TCS; state++) {
		uint8_t *tcs = a.regs + a.rsc.groups[state].offset * a.rsc.tcs_stride;

		check(mmio_read32(tcs + rpmh_layout_v3.command_enable) == 7U,
		      "invalidate stale command enables before static replay");
		check(mmio_read32(tcs + rpmh_layout_v3.command_address) == batch.address &&
		      mmio_read32(tcs + rpmh_layout_v3.command_stride +
				  rpmh_layout_v3.command_address) == many[1].address &&
		      mmio_read32(tcs + 2 * rpmh_layout_v3.command_stride +
				  rpmh_layout_v3.command_address) == pd.address,
		      "repack batches before single votes as Linux does");
	}
	a.rsc.dirty = true;
	a.rsc.tcs_in_use = BIT(a.rsc.groups[RPMH_WAKE_TCS].offset);
	check(qcom_rpmh_flush(&a.client[0]) == EBUSY && a.rsc.dirty,
	      "do not invalidate an in-flight borrowed wake TCS");
	a.rsc.tcs_in_use = 0;
	check(!qcom_rpmh_flush(&a.client[0]),
	      "retry static replay after the borrower completes");

	r = failed ? EIO : 0;
	log_info("Qualcomm RPMh cache self test: %u passed, %u failed", passed, failed);
	cache_test_free(&b);
	cache_test_free(&a);
#undef check
	return r;
}

REGISTER_DRIVER_SELFTEST(qcom_rpmh_cache, "qcom-rpmh-cache",
	"Qualcomm RPMh single and batch cache semantics",
	qcom_rpmh_cache_selftest, SELFTEST_DEFAULT);
