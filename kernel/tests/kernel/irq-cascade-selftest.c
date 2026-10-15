// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "irq-cascade-test"
#include <defines.h>
#include <errno.h>
#include <stdlib.h>
#include <kernel/core/irq.h>
#include <kernel/core/log.h>
#include <kernel/tests/selftest.h>

struct cascade_test {
	irq_domain *root, *cascade[2], *raw, *late;
	irq_chip root_chip, cascade_chip[2], raw_chip, late_chip;
	unsigned int parent, unrelated, child[2], extra;
	unsigned int hits[3], eois, selected, checks, failures, quiesces;
	bool parent_action, root_action, child_action[2], refuse_quiesce;
};

static bool cascade_count(unsigned int irq, void *context)
{
	unsigned int *count = context;

	(void)irq;
	(*count)++;
	return true;
}

static void cascade_eoi(irq_data *data, uint64_t token)
{
	struct cascade_test *test = data->chip_data;

	(void)token;
	test->eois++;
}

static bool cascade_parent(unsigned int irq, void *context)
{
	struct cascade_test *test = context;

	(void)irq;
	(void)irq_dispatch_domain(test->cascade[test->selected], 3, 0);
	return true;
}

static int cascade_raw_map(irq_domain *domain, irq_data *data)
{
	struct cascade_test *test = domain->host_data;

	data->parent_data = irq_get_data(test->parent);
	return 0;
}

static int cascade_late_map(irq_domain *domain, irq_data *data)
{
	(void)data;
	return irq_domain_close(domain);
}

static int cascade_quiesce(void *context)
{
	struct cascade_test *test = context;
	irq_domain *attempt;

	test->quiesces++;
	attempt = irq_domain_create_cascade("irq-cascade-reserved", 8,
					   &test->late_chip, NULL, test, test->parent);
	if (attempt || errno != EBUSY ||
	    irq_register(test->parent, cascade_count, &test->hits[0], "reserved") != ENXIO)
		return EINVAL;
	return test->refuse_quiesce ? EIO : 0;
}

#define cascade_require(condition, message) do { \
	test->checks++; \
	if (!(condition)) { \
		test->failures++; \
		log_error("FAIL: %s", message); \
		r = EIO; \
		goto out; \
	} \
} while (0)

static int irq_cascade_selftest(void)
{
	static const irq_domain_ops raw_ops = {.map = cascade_raw_map};
	static const irq_domain_ops late_ops = {.map = cascade_late_map};
	struct cascade_test *test = zalloc(sizeof(*test));
	irq_domain *attempt;
	irq_fwspec spec = {.node = -1, .param_count = 1, .param = {3}};
	uint64_t hwirq;
	irq_type type;
	unsigned int scratch;
	int r = 0, cleanup;

	if (!test)
		return ENOMEM;
	test->root_chip = (irq_chip) {.name = "irq-cascade-root", .eoi = cascade_eoi};
	test->cascade_chip[0].name = "irq-cascade-first";
	test->cascade_chip[1].name = "irq-cascade-second";
	test->raw_chip.name = "irq-cascade-raw";
	test->late_chip.name = "irq-cascade-late";
	test->root = irq_domain_create("irq-cascade-root", test, 0, 128,
				      &test->root_chip, NULL, test, NULL, 0);
	cascade_require(test->root, "create a private native parent domain");
	cascade_require(!irq_domain_create_mapping(test->root, 77, IRQ_TYPE_EDGE_RISING,
						  &test->parent) &&
			!irq_domain_create_mapping(test->root, 3, IRQ_TYPE_LEVEL_HIGH,
						   &test->unrelated), "create parent and colliding root mappings");
	for (unsigned int i = 0; i < 2; i++) {
		test->cascade[i] = irq_domain_create_cascade("irq-cascade-native", 128,
							   &test->cascade_chip[i], NULL, test,
							   test->parent);
		cascade_require(test->cascade[i], "independent anonymous cascades can share a parent");
		cascade_require(test->cascade[i]->parent == test->root &&
				test->cascade[i]->parent_irq == test->parent &&
				irq_domain_find(NULL, -1) != test->cascade[i] &&
				irq_domain_translate(test->cascade[i], &spec, &hwirq, &type) == ENOTSUP,
				"cascade identity is explicit and cannot resolve as firmware");
		cascade_require(irq_domain_dispose_mapping(test->parent) == EBUSY,
				"even an empty cascade pins its exact parent mapping");
		cascade_require(!irq_domain_create_mapping(test->cascade[i], 3,
							   IRQ_TYPE_LEVEL_HIGH, &test->child[i]) &&
				!irq_get_data(test->child[i])->parent_data &&
				irq_find_mapping_hierarchy(test->root, 77) == test->parent,
				"cascade mappings cannot bypass the parent action");
		cascade_require(!irq_register(test->child[i], cascade_count, &test->hits[i],
					      "cascade-child"), "register exact child action");
		test->child_action[i] = true;
		irq_enable(test->child[i]);
	}
	cascade_require(!irq_domain_create_mapping(test->cascade[0], 84, IRQ_TYPE_LEVEL_HIGH,
						  &test->extra) &&
			irq_find_mapping_hierarchy(test->root, 84) == IRQ_SPURIOUS,
			"legacy hierarchy fallback excludes local cascade numbers");
	cascade_require(!irq_register(test->parent, cascade_parent, test, "cascade-parent"),
			"register explicit parent demultiplexer");
	test->parent_action = true;
	cascade_require(!irq_register(test->unrelated, cascade_count, &test->hits[2], "root-local"),
			"register unrelated colliding root action");
	test->root_action = true;
	irq_enable(test->parent);
	irq_enable(test->unrelated);
	cascade_require(irq_dispatch_domain(test->root, 77, 77) && test->hits[0] == 1 &&
			!test->hits[1] && !test->hits[2] && test->eois == 1,
			"parent dispatch selects one cascade and acknowledges the root once");
	test->selected = 1;
	cascade_require(irq_dispatch_domain(test->root, 77, 77) && test->hits[0] == 1 &&
			test->hits[1] == 1 && !test->hits[2] && test->eois == 2,
			"shared parent still dispatches the explicitly selected domain");
	cascade_require(irq_dispatch_domain(test->root, 3, 3) && test->hits[2] == 1 &&
			test->hits[0] == 1 && test->hits[1] == 1 && test->eois == 3,
			"a root number collision does not dispatch a local child");
	test->raw = irq_domain_create("irq-cascade-raw", test, 1, 128, &test->raw_chip,
				     &raw_ops, test, test->root, 0);
	cascade_require(test->raw &&
			irq_domain_create_mapping(test->raw, 77, IRQ_TYPE_LEVEL_HIGH, &scratch) == EBUSY &&
			!test->raw->map_count &&
			!(irq_get_data(test->parent)->flags & IRQ_DATA_HAS_CHILD),
			"a raw child cannot steal a parent pinned for explicit dispatch");
	cascade_require(!irq_domain_close(test->cascade[0]) &&
			irq_register(test->child[0], cascade_count, &test->hits[2], "closed") == ENXIO &&
			irq_domain_create_mapping(test->cascade[0], 4, IRQ_TYPE_LEVEL_HIGH, &scratch) == EBUSY &&
			irq_domain_remove(test->cascade[0]) == EBUSY,
			"close rejects new actions and mappings while retaining live resources");
	for (unsigned int i = 0; i < 2; i++) {
		irq_domain *retired = test->cascade[i];

		cascade_require(!irq_unregister_handler(test->child[i], cascade_count, &test->hits[i]),
				"existing child action can drain after admission closes");
		test->child_action[i] = false;
		cascade_require(!irq_domain_dispose_mappings(retired) && !irq_domain_remove(retired),
				"retire all local mappings and release that cascade's parent pin");
		test->cascade[i] = NULL;
		cascade_require(!retired->registered &&
				irq_domain_create_mapping(retired, 3, IRQ_TYPE_LEVEL_HIGH, &scratch) == ENOENT &&
				irq_domain_close(retired) == ENOENT,
				"a removed domain cannot republish stale mappings");
		if (!i)
			cascade_require(irq_domain_dispose_mapping(test->parent) == EBUSY,
					"the second cascade retains its own parent pin");
	}
	cascade_require(!irq_domain_create_mapping(test->raw, 77, IRQ_TYPE_LEVEL_HIGH, &scratch),
			"ordinary hierarchy remains available after both cascade pins drain");
	attempt = irq_domain_create_cascade("irq-cascade-raw-conflict", 8,
					   &test->late_chip, NULL, test, test->parent);
	cascade_require(!attempt && errno == EBUSY &&
			!irq_domain_dispose_mappings(test->raw) && !irq_domain_remove(test->raw),
			"an existing raw route rejects a conflicting cascade");
	test->raw = NULL;
	test->late = irq_domain_create("irq-cascade-late", test, 2, 8, &test->late_chip,
				      &late_ops, test, NULL, 0);
	cascade_require(test->late &&
			irq_domain_create_mapping(test->late, 1, IRQ_TYPE_LEVEL_HIGH, &scratch) == EBUSY &&
			!test->late->map_count && irq_find_mapping(test->late, 1) == IRQ_SPURIOUS,
			"closing during a map callback prevents its later publication");
	cascade_require(!irq_domain_remove(test->late), "retire the closed empty domain");
	test->late = NULL;
	cascade_require(!irq_unregister_handler(test->parent, cascade_parent, test),
			"synchronize exact parent action before checked mapping retirement");
	test->parent_action = false;
	test->refuse_quiesce = true;
	cascade_require(irq_domain_dispose_mapping_checked(test->parent, cascade_quiesce, test) == EIO &&
			irq_get_data(test->parent) && test->quiesces == 1,
			"failed quiescence retains the same reserved parent mapping");
	test->refuse_quiesce = false;
	cascade_require(!irq_domain_dispose_mapping_checked(test->parent, cascade_quiesce, test) &&
			!irq_get_data(test->parent) && test->quiesces == 2,
			"checked retry blocks new cascades and actions during quiescence");
out:
	if (test->parent_action)
		(void)irq_unregister_handler(test->parent, cascade_parent, test);
	if (test->root_action)
		(void)irq_unregister_handler(test->unrelated, cascade_count, &test->hits[2]);
	for (unsigned int i = 0; i < 2; i++) {
		if (test->child_action[i])
			(void)irq_unregister_handler(test->child[i], cascade_count, &test->hits[i]);
		if (test->cascade[i]) {
			if (!irq_domain_dispose_mappings(test->cascade[i]))
				(void)irq_domain_remove(test->cascade[i]);
		}
	}
	if (test->raw && !irq_domain_dispose_mappings(test->raw))
		(void)irq_domain_remove(test->raw);
	if (test->late && !irq_domain_dispose_mappings(test->late))
		(void)irq_domain_remove(test->late);
	if (test->root) {
		cleanup = irq_domain_dispose_mappings(test->root);
		if (!cleanup)
			cleanup = irq_domain_remove(test->root);
		if (cleanup) {
			test->failures++;
			r = cleanup;
		}
	}
	log_info("IRQ cascade self test done: %u checks, %u failures", test->checks, test->failures);
	return r;
}

REGISTER_DRIVER_SELFTEST(irq_cascade, "irq-cascade", "explicit IRQ cascade ownership",
			irq_cascade_selftest, SELFTEST_DEFAULT);
