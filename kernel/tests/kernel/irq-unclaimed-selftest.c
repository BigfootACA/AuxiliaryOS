// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "irq-unclaimed-test"
#include <defines.h>
#include <errno.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <kernel/core/irq.h>
#include <kernel/core/log.h>
#include <kernel/tests/selftest.h>

struct unclaimed_test {
	irq_chip chip;
	irq_domain *domain;
	unsigned int claimed, lost, misses;
	unsigned int checks, failures;
	char claimed_text[32], lost_text[32];
	unsigned int claimed_warnings, lost_warnings;
};

static void unclaimed_check(struct unclaimed_test *test, bool ok, const char *what)
{
	test->checks++;
	if (!ok) {
		test->failures++;
		log_error("FAIL: %s", what);
	}
}

/* A handler whose status a poller already consumed: it finds nothing. */
static bool unclaimed_empty(unsigned int irq, void *context)
{
	struct unclaimed_test *test = context;

	(void)irq;
	test->misses++;
	return false;
}

static bool unclaimed_capture(log_level level, const char *str, size_t length, void *data)
{
	struct unclaimed_test *test = data;

	(void)length;
	if (level != LOG_WARNING || !strstr(str, "unclaimed irq "))
		return true;
	if (strstr(str, test->claimed_text))
		test->claimed_warnings++;
	if (strstr(str, test->lost_text))
		test->lost_warnings++;
	return true;
}

static int irq_unclaimed_selftest(void)
{
	static struct unclaimed_test storage;
	struct unclaimed_test *test = &storage;
	log_backend *backend = NULL;
	bool mapped_claimed = false, mapped_lost = false;

	memzero(test, sizeof(*test));
	test->chip.name = "irq-unclaimed";
	test->domain = irq_domain_create("irq-unclaimed", test, 0, 8, &test->chip,
					 NULL, test, NULL, 0);
	unclaimed_check(test, test->domain != NULL, "create a private interrupt domain");
	if (!test->domain)
		goto out;
	mapped_claimed = !irq_domain_create_mapping(test->domain, 1, IRQ_TYPE_LEVEL_HIGH,
						    &test->claimed);
	mapped_lost = !irq_domain_create_mapping(test->domain, 2, IRQ_TYPE_LEVEL_HIGH,
						 &test->lost);
	unclaimed_check(test, mapped_claimed && mapped_lost, "map a claimed and a lost line");
	if (!mapped_claimed || !mapped_lost)
		goto out;
	snprintf(test->claimed_text, sizeof(test->claimed_text), "unclaimed irq %u ",
		 test->claimed);
	snprintf(test->lost_text, sizeof(test->lost_text), "unclaimed irq %u ", test->lost);
	unclaimed_check(test,
			!irq_register(test->claimed, unclaimed_empty, test, "unclaimed-empty"),
			"register a handler that finds nothing");
	irq_enable(test->claimed);
	irq_enable(test->lost);
	backend = log_register_flush_cb_no_replay("irq-unclaimed-test", LOG_DEBUG,
						  unclaimed_capture, test);
	unclaimed_check(test, backend != NULL, "capture interrupt warnings");
	unclaimed_check(test, !irq_dispatch_domain(test->domain, 1, 0) && test->misses == 1,
			"a handler that finds nothing leaves the delivery unclaimed");
	unclaimed_check(test, !irq_dispatch_domain(test->domain, 2, 0),
			"an enabled line without a handler is unclaimed");
	unclaimed_check(test, test->claimed_warnings == 0,
			"an isolated miss of a handled line is not a warning");
	unclaimed_check(test, test->lost_warnings == 1,
			"an enabled line without a handler is reported once as a warning");
	unclaimed_check(test, !irq_dispatch_domain(test->domain, 1, 0) && test->misses == 2,
			"a handled line keeps receiving deliveries after a miss");
out:
	if (backend)
		(void)log_unregister_flush_cb(backend);
	if (mapped_claimed) {
		irq_disable(test->claimed);
		(void)irq_unregister_handler(test->claimed, unclaimed_empty, test);
	}
	if (mapped_lost)
		irq_disable(test->lost);
	if (test->domain) {
		(void)irq_domain_dispose_mappings(test->domain);
		(void)irq_domain_remove(test->domain);
	}
	log_info("IRQ unclaimed self test done: %u checks, %u failures",
		 test->checks, test->failures);
	return test->failures ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(irq_unclaimed, "irq-unclaimed", "unclaimed interrupt reporting",
			irq_unclaimed_selftest, SELFTEST_DEFAULT);
