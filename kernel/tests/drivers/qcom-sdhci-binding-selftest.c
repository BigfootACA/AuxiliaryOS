/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "sdhci-binding-test"
#include "../../drivers/storage/mmc/sdhci-msm/sdhci-msm.h"
#include <kernel/tests/selftest.h>

typedef struct sdhci_binding_test {
	uint8_t storage[8192];
	fdt tree;
	unsigned passed;
	unsigned failed;
} sdhci_binding_test;

static const driver sdhci_binding_test_driver = {
	.id = "sdhci-binding-test",
	.name = "SDCC binding test",
	.type = DRIVER_GENERIC,
};

static void check(sdhci_binding_test *test, bool ok, const char *what)
{
	if (ok) {
		test->passed++;
		return;
	}
	test->failed++;
	log_error("FAIL: %s", what);
}

static device *make_device(sdhci_binding_test *test, int node)
{
	device *dev = device_create_by_driver(&sdhci_binding_test_driver);
	device_mem **tail;
	uint64_t base, length;

	if (!dev)
		return NULL;
	dev->of = (of_node){ .fdt = &test->tree, .node = node };
	tail = &dev->res;
	for (unsigned int index = 0; fdt_get_reg(test->tree, node, index,
						&base, &length); index++) {
		device_mem *resource = zalloc(sizeof(*resource));

		if (!resource) {
			device_mem_free_all(dev);
			free(dev);
			return NULL;
		}
		resource->base = base;
		resource->real = base;
		resource->length = length;
		*tail = resource;
		tail = &resource->next;
	}
	return dev;
}

static int add_node(sdhci_binding_test *test, const char *name)
{
	return fdt_add_subnode(test->tree, fdt_path_offset(test->tree, "/soc"),
			       name);
}

static int set_strings(sdhci_binding_test *test, int node, const char *name,
		       const char *const *values, unsigned int count)
{
	char buffer[256];
	size_t used = 0;

	for (unsigned int index = 0; index < count; index++) {
		size_t length = strlen(values[index]) + 1;

		if (used + length > sizeof(buffer))
			return -FDT_ERR_NOSPACE;
		memcpy(buffer + used, values[index], length);
		used += length;
	}
	return fdt_setprop(test->tree, node, name, buffer, used);
}

static const qcom_sdhci_variant *variant_of(sdhci_binding_test *test, int node,
					    of_match **match)
{
	const driver *driver = driver_find_by_node(test->tree, node, match);

	return driver && *match ? (*match)->data : NULL;
}

static int map(sdhci_binding_test *test, int node, qcom_sdhci *sdhci,
	       const qcom_sdhci_variant *variant)
{
	device *dev;
	int r;

	dev = make_device(test, node);
	if (!dev)
		return ENOMEM;
	sdhci->variant = variant;
	r = qcom_sdhci_map_resources(dev, sdhci);
	device_mem_free_all(dev);
	free(dev);
	return r;
}

static void test_resources(sdhci_binding_test *test)
{
	static const char *const v4[] = {
		"qcom,msm8998-sdhci", "qcom,sdhci-msm-v4",
	};
	static const char *const v4_names[] = { "hc", "core" };
	static const char *const v5[] = { "qcom,sm8750-sdhci", "qcom,sdhci-msm-v5" };
	static const char *const cqhci[] = { "hc", "cqhci", "ice" };
	static const char *const swapped[] = { "core", "hc" };
	static const char *const bogus[] = { "hc", "bogus" };
	fdt32_t v4_reg[] = {
		cpu_to_fdt32(0), cpu_to_fdt32(0x1000), cpu_to_fdt32(0), cpu_to_fdt32(0x314),
		cpu_to_fdt32(0), cpu_to_fdt32(0x2000), cpu_to_fdt32(0), cpu_to_fdt32(0x800),
	};
	fdt32_t v4_swapped[] = {
		cpu_to_fdt32(0), cpu_to_fdt32(0x2000), cpu_to_fdt32(0), cpu_to_fdt32(0x800),
		cpu_to_fdt32(0), cpu_to_fdt32(0x1000), cpu_to_fdt32(0), cpu_to_fdt32(0x314),
	};
	fdt32_t short_reg[] = {
		cpu_to_fdt32(0), cpu_to_fdt32(0x3000), cpu_to_fdt32(0), cpu_to_fdt32(0xff),
		cpu_to_fdt32(0), cpu_to_fdt32(0x4000), cpu_to_fdt32(0), cpu_to_fdt32(0x800),
	};
	fdt32_t v5_reg[] = {
		cpu_to_fdt32(0), cpu_to_fdt32(0x5000), cpu_to_fdt32(0), cpu_to_fdt32(0x1000),
	};
	fdt32_t v5_short[] = {
		cpu_to_fdt32(0), cpu_to_fdt32(0x6000), cpu_to_fdt32(0), cpu_to_fdt32(0x100),
	};
	fdt32_t v5_extra[] = {
		cpu_to_fdt32(0), cpu_to_fdt32(0x7000), cpu_to_fdt32(0), cpu_to_fdt32(0x1000),
		cpu_to_fdt32(0), cpu_to_fdt32(0x8000), cpu_to_fdt32(0), cpu_to_fdt32(0x1000),
		cpu_to_fdt32(0), cpu_to_fdt32(0x9000), cpu_to_fdt32(0), cpu_to_fdt32(0x8000),
	};
	static const char *const msm8916[] = { "qcom,msm8916-sdhci", "qcom,sdhci-msm-v4" };
	static const char *const sdm845[] = { "qcom,sdm845-sdhci", "qcom,sdhci-msm-v5" };
	qcom_sdhci sdhci = { 0 };
	const qcom_sdhci_variant *variant;
	of_match *match = NULL;
	int node, r;

	node = add_node(test, "mmc@1000");
	if (node >= 0) {
		set_strings(test, node, "compatible", v4, 2);
		set_strings(test, node, "reg-names", v4_names, 2);
		fdt_setprop(test->tree, node, "reg", v4_reg, sizeof(v4_reg));
		variant = variant_of(test, node, &match);
		r = map(test, node, &sdhci, variant);
		check(test, !r && sdhci.variant == variant && !variant->mci_removed &&
		      sdhci.base == (uint8_t *)(uintptr_t)0x1000 &&
		      sdhci.core_base == (uint8_t *)(uintptr_t)0x2000,
		      "v4 named host and core windows map independently");
	}

	node = fdt_add_subnode(test->tree, fdt_path_offset(test->tree, "/soc"),
			       "mmc@2000");
	if (node >= 0) {
		set_strings(test, node, "compatible", v5, 2);
		set_strings(test, node, "reg-names", v4_names, 1);
		fdt_setprop(test->tree, node, "reg", v5_reg, sizeof(v5_reg));
		variant = variant_of(test, node, &match);
		r = map(test, node, &sdhci, variant);
		check(test, !r && sdhci.base == sdhci.core_base &&
		      sdhci.base == (uint8_t *)(uintptr_t)0x5000,
		      "v5 host window also supplies vendor registers");
	}

	node = fdt_add_subnode(test->tree, fdt_path_offset(test->tree, "/soc"),
			       "mmc@3000");
	if (node >= 0) {
		set_strings(test, node, "compatible", v4, 2);
		set_strings(test, node, "reg-names", swapped, 2);
		fdt_setprop(test->tree, node, "reg", v4_swapped, sizeof(v4_swapped));
		variant = variant_of(test, node, &match);
		r = map(test, node, &sdhci, variant);
		check(test, !r && sdhci.base == (uint8_t *)(uintptr_t)0x1000 &&
		      sdhci.core_base == (uint8_t *)(uintptr_t)0x2000,
		      "v4 resources follow names rather than reg order");
	}

	node = fdt_add_subnode(test->tree, fdt_path_offset(test->tree, "/soc"),
			       "mmc@4000");
	if (node >= 0) {
		set_strings(test, node, "compatible", v4, 2);
		set_strings(test, node, "reg-names", v4_names, 1);
		fdt_setprop(test->tree, node, "reg", v4_reg, sizeof(v4_reg));
		variant = variant_of(test, node, &match);
		check(test, map(test, node, &sdhci, variant) == ENOENT,
		      "v4 without a named core window is rejected");
	}

	node = fdt_add_subnode(test->tree, fdt_path_offset(test->tree, "/soc"),
			       "mmc@5000");
	if (node >= 0) {
		set_strings(test, node, "compatible", v4, 2);
		set_strings(test, node, "reg-names", v4_names, 2);
		fdt_setprop(test->tree, node, "reg", short_reg, sizeof(short_reg));
		variant = variant_of(test, node, &match);
		check(test, map(test, node, &sdhci, variant) == ERANGE,
		      "a v4 host window shorter than the register set is rejected");
	}

	node = fdt_add_subnode(test->tree, fdt_path_offset(test->tree, "/soc"),
			       "mmc@6000");
	if (node >= 0) {
		set_strings(test, node, "compatible", v5, 2);
		set_strings(test, node, "reg-names", v4_names, 1);
		fdt_setprop(test->tree, node, "reg", v5_short, sizeof(v5_short));
		variant = variant_of(test, node, &match);
		check(test, map(test, node, &sdhci, variant) == ERANGE,
		      "a short v5 host window is rejected");
	}

	node = fdt_add_subnode(test->tree, fdt_path_offset(test->tree, "/soc"),
			       "mmc@7000");
	if (node >= 0) {
		set_strings(test, node, "compatible", v5, 2);
		set_strings(test, node, "reg-names", cqhci, 3);
		fdt_setprop(test->tree, node, "reg", v5_extra, sizeof(v5_extra));
		variant = variant_of(test, node, &match);
		r = map(test, node, &sdhci, variant);
		check(test, !r && sdhci.base == sdhci.core_base &&
		      sdhci.base == (uint8_t *)(uintptr_t)0x7000,
		      "v5 cqhci and ICE windows are not treated as core");
	}

	node = fdt_add_subnode(test->tree, fdt_path_offset(test->tree, "/soc"),
			       "mmc@8000");
	if (node >= 0) {
		set_strings(test, node, "compatible", v4, 2);
		set_strings(test, node, "reg-names", bogus, 2);
		fdt_setprop(test->tree, node, "reg", v4_reg, sizeof(v4_reg));
		variant = variant_of(test, node, &match);
		check(test, map(test, node, &sdhci, variant) == ENOENT,
		      "an unknown reg-name does not select the next window");
	}

	node = fdt_add_subnode(test->tree, fdt_path_offset(test->tree, "/soc"),
			       "mmc@9000");
	if (node >= 0) {
		set_strings(test, node, "compatible", v4, 2);
		fdt_setprop(test->tree, node, "reg", v4_reg, sizeof(v4_reg));
		variant = variant_of(test, node, &match);
		r = map(test, node, &sdhci, variant);
		check(test, !r && sdhci.base == (uint8_t *)(uintptr_t)0x1000 &&
		      sdhci.core_base == (uint8_t *)(uintptr_t)0x2000,
		      "v4 nodes without reg-names keep numeric windows");
	}

	node = fdt_add_subnode(test->tree, fdt_path_offset(test->tree, "/soc"),
			       "mmc@a000");
	if (node >= 0) {
		set_strings(test, node, "compatible", msm8916, 2);
		variant = variant_of(test, node, &match);
		sdhci.variant = variant;
		sdhci.caps = SDHCI_CAN_64BIT;
		check(test, variant && variant->broken_64bit_dma &&
		      !qcom_sdhci_use_adma64(&sdhci),
		      "the msm8916 variant forces 32-bit ADMA");
	}

	node = fdt_add_subnode(test->tree, fdt_path_offset(test->tree, "/soc"),
			       "mmc@b000");
	if (node >= 0) {
		set_strings(test, node, "compatible", sdm845, 2);
		variant = variant_of(test, node, &match);
		sdhci.variant = variant;
		sdhci.caps = SDHCI_CAN_64BIT;
		check(test, variant && variant->restore_dll_config &&
		      qcom_sdhci_use_adma64(&sdhci),
		      "a specific v5 variant keeps 64-bit ADMA and restore data");
	}

	node = fdt_add_subnode(test->tree, fdt_path_offset(test->tree, "/soc"),
			       "mmc@c000");
	if (node >= 0) {
		set_strings(test, node, "compatible", v5, 2);
		variant = variant_of(test, node, &match);
		sdhci.variant = variant;
		sdhci.caps = 0;
		check(test, !qcom_sdhci_use_adma64(&sdhci),
		      "a host without 64-bit DMA capability does not use it");
	}
}

static int sdhci_binding_selftest(void)
{
	sdhci_binding_test *test;
	int soc;

	if (!(test = zalloc(sizeof(*test))))
		return ENOMEM;
	test->tree = test->storage;
	if (fdt_create_empty_tree(test->tree, sizeof(test->storage)) ||
	    fdt_setprop_u32(test->tree, 0, "#address-cells", 2) ||
	    fdt_setprop_u32(test->tree, 0, "#size-cells", 2) ||
	    (soc = fdt_add_subnode(test->tree, 0, "soc")) < 0 ||
	    fdt_setprop_u32(test->tree, soc, "#address-cells", 2) ||
	    fdt_setprop_u32(test->tree, soc, "#size-cells", 2) ||
	    fdt_setprop(test->tree, soc, "ranges", NULL, 0)) {
		log_error("FAIL: create SDCC binding test tree");
		free(test);
		return EINVAL;
	}
	test_resources(test);
	log_info("=== SDCC binding self test: %u passed, %u failed ===",
		 test->passed, test->failed);
	soc = test->failed ? EIO : 0;
	free(test);
	return soc;
}

REGISTER_DRIVER_SELFTEST(qcom_sdhci_binding, "qcom-sdhci-binding",
			 "Qualcomm SDCC binding resources", sdhci_binding_selftest,
			 SELFTEST_DEFAULT);
