// SPDX-License-Identifier: GPL-2.0-only
#define TAG "ipa-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/soc/clock.h>
#include<kernel/tests/selftest.h>
#include"../../drivers/net/ipa/ipa-private.h"

static unsigned passed,failed;

static bool check(bool success,const char*description){
	if(success)passed++;
	else failed++,log_error("FAIL: %s",description);
	return success;
}

static uint64_t ipa_test_rate(clk_hw *hw, uint64_t parent_rate)
{
	(void)hw;
	(void)parent_rate;
	return 120000000;
}

static const clk_ops ipa_test_clock_ops = {.recalc_rate = ipa_test_rate};

static void ipa_test_consumer_clock(void)
{
	static uint8_t storage[2048];
	fdt tree = storage;
	device supplier = {0}, consumer = {0};
	clk_hw provider_hw = {.name = "ipa-test-provider", .ops = &ipa_test_clock_ops};
	clk_hw wrong_hw = {.name = "core_clk", .ops = &ipa_test_clock_ops};
	clk_hw *slot = &provider_hw, *selected = NULL;
	clk_provider provider = {
	    .dev = &supplier, .clocks = &slot, .num_clocks = 1, .clock_cells = 1};
	fdt32_t spec[2] = {cpu_to_fdt32(1), cpu_to_fdt32(0)};
	int node,no_clocks_node;

	if (!check(!fdt_create_empty_tree(tree, sizeof(storage)), "create IPA clock test tree"))
		return;
	node = fdt_add_subnode(tree, 0, "clock-provider");
	if (!check(node >= 0 && !fdt_setprop_u32(tree, node, "phandle", 1) &&
		       !fdt_setprop_u32(tree, node, "#clock-cells", 1),
		   "create IPA clock provider"))
		return;
	node = fdt_add_subnode(tree, 0, "ipa");
	if (!check(node >= 0 && !fdt_setprop(tree, node, "clocks", spec, sizeof(spec)) &&
		       !fdt_setprop_string(tree, node, "clock-names", "core_clk"),
		   "create IPA clock consumer"))
		return;
	no_clocks_node = fdt_add_subnode(tree, 0, "ipa-no-clocks");
	if (!check(no_clocks_node >= 0, "create IPA consumer without clocks"))
		return;
	supplier.status = DEVICE_STARTED;
	memcpy(supplier.id, "ipa-test-provider", sizeof("ipa-test-provider"));
	supplier.of = (of_node){.fdt = &tree, .node = fdt_path_offset(tree, "/clock-provider")};
	consumer.of = (of_node){.fdt = &tree, .node = fdt_path_offset(tree, "/ipa")};
	provider.of_fdt = tree;
	provider.of_node = supplier.of.node;
	provider.of_node_valid = true;
	if (!check(!clk_hw_register(&provider_hw), "register referenced IPA clock"))
		return;
	if (!check(!clk_hw_register(&wrong_hw), "register unrelated global clock"))
		goto unregister_hw;
	if (!check(!clk_provider_register(&provider), "register IPA clock provider"))
		goto unregister_wrong;
	check(!ipa_test_enable_power(&consumer, 0x18, true, &selected) && selected == &provider_hw,
	      "resolve downstream IPA clock from the consumer phandle, not a global name");
	consumer.of.node = no_clocks_node;
	check(!ipa_test_enable_power(&consumer, 0x18, true, &selected) && selected == &wrong_hw,
	      "resolve downstream IPA clock by name when the node has no clocks");
	check(!clk_provider_unregister(&provider), "unregister IPA clock provider");
unregister_wrong:
	check(!clk_hw_unregister(&wrong_hw), "unregister unrelated global clock");
unregister_hw:
	check(!clk_hw_unregister(&provider_hw), "unregister referenced IPA clock");
}

static void ipa_test_ranges(void)
{
	static uint8_t storage[2048];
	fdt tree = storage;
	device dev = {0};
	uint64_t start = 0, size = 0;
	fdt32_t pool[2] = {cpu_to_fdt32(0x20000000), cpu_to_fdt32(0x20000000)};
	fdt32_t wide[4] = {cpu_to_fdt32(1), 0, 0, cpu_to_fdt32(0x1000)};
	fdt32_t multiple[8] = {
	    0, 0, 0, cpu_to_fdt32(0x1000), 0, cpu_to_fdt32(0x2000), 0, cpu_to_fdt32(0x1000)};
	int node;

	if (!check(!fdt_create_empty_tree(tree, sizeof(storage)) &&
		       !fdt_setprop_u32(tree, 0, "#address-cells", 1) &&
		       !fdt_setprop_u32(tree, 0, "#size-cells", 1),
		   "create IPA range test tree"))
		return;
	node = fdt_add_subnode(tree, 0, "context");
	if (!check(node >= 0 &&
		       !fdt_setprop(tree, node, "qcom,iommu-dma-addr-pool", pool, sizeof(pool)),
		   "create downstream IPA address pool"))
		return;
	dev.of = (of_node){.fdt = &tree, .node = node};
	check(!ipa_test_smmu_range(&dev, true, &start, &size) && start == 0x20000000 &&
		  size == 0x20000000,
	      "read downstream IPA IOVA pool as start and size");
	check(!fdt_setprop(tree, node, "qcom,iova-mapping", pool, sizeof(pool)) &&
		  ipa_test_smmu_range(&dev, true, &start, &size) == EINVAL,
	      "reject ambiguous IOVA pool properties");
	check(!fdt_delprop(tree, node, "qcom,iova-mapping"), "remove ambiguous property");
	pool[1] = 0;
	check(!fdt_setprop(tree, node, "qcom,iommu-dma-addr-pool", pool, sizeof(pool)) &&
		  ipa_test_smmu_range(&dev, true, &start, &size) == EINVAL,
	      "reject an empty IOVA pool");
	check(!fdt_delprop(tree, node, "qcom,iommu-dma-addr-pool") &&
		  ipa_test_smmu_range(&dev, true, &start, &size) == EINVAL &&
		  !ipa_test_smmu_range(&dev, false, &start, &size),
	      "enforce required IOVA pool");
	pool[1] = cpu_to_fdt32(0x20000000);
	check(!fdt_setprop(tree, node, "qcom,iova-mapping", pool, sizeof(pool)) &&
		  !ipa_test_smmu_range(&dev, true, &start, &size) && start == 0x20000000 &&
		  size == 0x20000000,
	      "retain legacy IPA IOVA mapping");
	pool[0] = cpu_to_fdt32(0xfffff000);
	pool[1] = cpu_to_fdt32(0x1000);
	check(!fdt_setprop(tree, node, "qcom,iova-mapping", pool, sizeof(pool)) &&
		  ipa_test_smmu_range(&dev, true, &start, &size) == EINVAL,
	      "retain legacy 32-bit IOVA overflow rejection");
	check(!fdt_delprop(tree, node, "qcom,iova-mapping") &&
		  !fdt_setprop_u32(tree, 0, "#address-cells", 2) &&
		  !fdt_setprop_u32(tree, 0, "#size-cells", 2),
	      "set 64-bit IPA range cells");
	node = fdt_path_offset(tree, "/context");
	dev.of.node = node;
	check(!fdt_setprop(tree, node, "qcom,iommu-dma-addr-pool", wide, sizeof(wide)) &&
		  !ipa_test_smmu_range(&dev, true, &start, &size) && start == 0x100000000ULL &&
		  size == 0x1000,
	      "read 64-bit IPA address and size cells");
	wide[0] = cpu_to_fdt32(UINT32_MAX);
	wide[1] = cpu_to_fdt32(UINT32_MAX);
	check(!fdt_setprop(tree, node, "qcom,iommu-dma-addr-pool", wide, sizeof(wide)) &&
		  ipa_test_smmu_range(&dev, true, &start, &size) == EINVAL,
	      "reject overflowing IOVA pool");
	check(!fdt_setprop(tree, node, "qcom,iommu-dma-addr-pool", wide, sizeof(wide) - 1) &&
		  ipa_test_smmu_range(&dev, true, &start, &size) == EINVAL,
	      "reject truncated IOVA pool");
	check(!fdt_setprop(tree, node, "qcom,iommu-dma-addr-pool", multiple, sizeof(multiple)) &&
		  ipa_test_smmu_range(&dev, true, &start, &size) == EINVAL,
	      "reject multiple IOVA pools");
}

static int ipa_preparation_selftest(void){
	const char*name=NULL;
	uint64_t rate=0;
	uint32_t hardware_version=0;
	static uint32_t registers[0x7000/sizeof(uint32_t)];
	memzero(registers,sizeof(registers));
	passed=failed=0;
	ipa_test_consumer_clock();
	ipa_test_ranges();
	check(!ipa_test_clock_profile(0x18,&name,&rate)&&
		!strcmp(name,"core_clk")&&rate==120000000,
		"select the IPA 5.5 core clock and 120 MHz preparation rate");
	check(!ipa_test_clock_profile(0x0d,&name,&rate)&&
		!strcmp(name,"ipa")&&rate==75000000,
		"retain the IPA 3.5.1 clock preparation contract");
	check(ipa_test_clock_profile(0x19,&name,&rate)==ENOTSUP&&
		ipa_test_clock_profile(0x18,NULL,&rate)==EINVAL,
		"reject unknown versions and missing clock profile outputs");
	registers[0x40/sizeof(uint32_t)]=0x50050000U;
	registers[0x44/sizeof(uint32_t)]=0x18U;
	registers[0x48/sizeof(uint32_t)]=0x20U;
	check(!ipa_test_configure(0x18,registers,sizeof(registers),&hardware_version)&&
		hardware_version==0x50050000U,
		"configure the supported IPA 5.5 register preparation contract");
	check(registers[0x48/sizeof(uint32_t)]==0x1a0U&&
		registers[0x70/sizeof(uint32_t)]==0U&&
		registers[0x74/sizeof(uint32_t)]==0x8cU&&
		registers[0x4a8/sizeof(uint32_t)]==0x100U,
		"apply IPA 5.5 completion, QSB and idle settings");
	registers[0x40/sizeof(uint32_t)]=0x50060000U;
	check(ipa_test_configure(0x18,registers,sizeof(registers),&hardware_version)==ENOTSUP,
		"reject a non-5.5 compatible register revision without claiming support");
	log_info("IPA preparation self test: %u passed, %u failed",passed,failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(ipa_preparation,"ipa-preparation",
	"IPA 5.5 clock, register and resource preparation",
	ipa_preparation_selftest,SELFTEST_DEFAULT);
