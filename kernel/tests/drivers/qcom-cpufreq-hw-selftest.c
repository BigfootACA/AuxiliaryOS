// SPDX-License-Identifier: GPL-2.0-only

#include"../../drivers/soc/cpu/cpufreq/cpufreq-domain.h"
#include"../../drivers/soc/cpu/qcom-cpufreq-hw/qcom-cpufreq-hw.h"
#include<kernel/tests/selftest.h>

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

static void lut_write(qcom_cpufreq_domain *domain, const qcom_cpufreq_soc_data *soc,
		      unsigned index, uint32_t frequency, uint32_t microvolt)
{
	mmio_write32(domain->base + soc->reg_freq_lut + index * soc->lut_row_size, frequency);
	mmio_write32(domain->base + soc->reg_volt_lut + index * soc->lut_row_size, microvolt);
}

static void test_read_lut(void)
{
	static uint8_t window[0x1000];
	static qcom_cpufreq_hw owner = { .soc = &qcom_cpufreq_v1, .xo_rate = 19200000 };
	static qcom_cpufreq_domain domain = { .owner = &owner, .base = window };
	const qcom_cpufreq_soc_data *soc = owner.soc;

	memzero(window, sizeof(window));
	lut_write(&domain, soc, 0, BIT(30) | 32U, 800);
	lut_write(&domain, soc, 1, BIT(30) | 64U, 900);
	lut_write(&domain, soc, 2, 0, 1000);
	lut_write(&domain, soc, 3, BIT(30) | 128U | 1U << 16, 1050);
	lut_write(&domain, soc, 4, BIT(30) | 128U | 1U << 16, 1100);
	check(qcom_cpufreq_read_lut(&domain) == 0, "read a v1 LUT");
	check(domain.lut_count == 4, "stop at the repeated terminal LUT row");
	check(domain.selectable_count == 3, "skip the turbo duplicate from the OPP count");
	check(domain.lut[0].frequency_hz == 614400000ULL, "decode an XO-sourced LUT rate");
	check(domain.lut[0].microvolt == 800000, "decode the LUT voltage");
	check(domain.lut[1].frequency_hz == 1228800000ULL, "decode a second XO rate");
	check(domain.lut[2].frequency_hz == owner.alternate_rate, "use the alternate clock for source zero");
	check(domain.lut[2].microvolt == 1000000, "keep the alternate row voltage");
	check(domain.lut[3].boost && domain.lut[3].microvolt == 1100000,
	      "promote the terminal row to a boost OPP");
	check(!domain.lut[4].selectable, "leave the duplicate LUT row unselectable");

	memzero(window, sizeof(window));
	lut_write(&domain, soc, 0, 0, 800);
	lut_write(&domain, soc, 1, 0, 800);
	domain.lut_count = domain.selectable_count = 0;
	check(qcom_cpufreq_read_lut(&domain) == 0 && domain.lut_count == 1,
	      "treat an empty LUT pair as the end");
	domain.lut_count = domain.selectable_count = 0;
	memzero(window, sizeof(window));
	for (unsigned i = 0; i < 40; i++)
		lut_write(&domain, soc, i, BIT(30) | (i + 1U), 800);
	check(qcom_cpufreq_read_lut(&domain) == 0 && domain.lut_count == 40,
	      "read all forty LUT rows");
}

static int add_node(fdt tree, int parent, const char *name)
{
	return fdt_add_subnode(tree, parent, name);
}

static void test_shared_opps(void)
{
	static uint64_t storage[2048];
	static cpu first = {0}, second = {0};
	static qcom_cpufreq_hw owner = { .soc = &qcom_cpufreq_v1 };
	static qcom_cpufreq_domain domain = { .owner = &owner };
	fdt tree = storage;
	int r;

	memzero(storage, sizeof(storage));
	check(!fdt_create_empty_tree(tree, sizeof(storage)), "create a cpufreq fixture tree");
	check(add_node(tree, 0, "cpus") >= 0 && add_node(tree, 0, "opp-table") >= 0 &&
		  add_node(tree, 0, "other-table") >= 0, "add CPU and OPP nodes");
	check(!fdt_setprop_string(tree, fdt_path_offset(tree, "/opp-table"), "compatible",
				 "operating-points-v2") &&
		  !fdt_setprop_u32(tree, fdt_path_offset(tree, "/opp-table"), "phandle", 10) &&
		  !fdt_setprop_string(tree, fdt_path_offset(tree, "/other-table"), "compatible",
				      "operating-points-v2") &&
		  !fdt_setprop_u32(tree, fdt_path_offset(tree, "/other-table"), "phandle", 11),
	      "describe two OPP tables");
	check(!fdt_setprop_u32(tree, fdt_path_offset(tree, "/cpus"), "#address-cells", 1) &&
		  !fdt_setprop_u32(tree, fdt_path_offset(tree, "/cpus"), "#size-cells", 0) &&
		  !fdt_setprop_string(tree, fdt_path_offset(tree, "/cpus"), "compatible",
				      "simple-bus"),
	      "describe the CPU container");
	check(fdt_add_subnode(tree, fdt_path_offset(tree, "/cpus"), "cpu@0") >= 0 &&
		  fdt_add_subnode(tree, fdt_path_offset(tree, "/cpus"), "cpu@1") >= 0,
	      "add two CPUs");
	first.of = (of_node){ .fdt = &tree, .node = fdt_path_offset(tree, "/cpus/cpu@0") };
	second.of = (of_node){ .fdt = &tree, .node = fdt_path_offset(tree, "/cpus/cpu@1") };
	domain.cpus = (cpu *[]){ &first, &second };
	domain.cpu_count = 2;
	check(!fdt_setprop_u32(tree, fdt_path_offset(tree, "/cpus/cpu@0"),
			       "operating-points-v2", 10) &&
		  !fdt_setprop_u32(tree, fdt_path_offset(tree, "/cpus/cpu@1"),
			       "operating-points-v2", 10),
	      "share one OPP table");
	first.of.node = fdt_path_offset(tree, "/cpus/cpu@0");
	second.of.node = fdt_path_offset(tree, "/cpus/cpu@1");
	check(qcom_cpufreq_validate_shared_opps(&domain) == 0, "accept a shared OPP table");
	check(!fdt_setprop_u32(tree, fdt_path_offset(tree, "/cpus/cpu@1"),
			       "operating-points-v2", 11),
	      "move the second CPU to a different table");
	first.of.node = fdt_path_offset(tree, "/cpus/cpu@0");
	second.of.node = fdt_path_offset(tree, "/cpus/cpu@1");
	check(qcom_cpufreq_validate_shared_opps(&domain) == EINVAL,
	      "reject CPUs in one domain with different OPP tables");
	r = fdt_delprop(tree, fdt_path_offset(tree, "/cpus/cpu@1"), "operating-points-v2");
	first.of.node = fdt_path_offset(tree, "/cpus/cpu@0");
	second.of.node = fdt_path_offset(tree, "/cpus/cpu@1");
	check(!r && qcom_cpufreq_validate_shared_opps(&domain) == EINVAL,
	      "reject a partially described shared domain");
}

static void test_build_opps(void)
{
	static uint64_t storage[4096];
	static cpu processor = {0};
	static qcom_cpufreq_hw owner = { .soc = &qcom_cpufreq_v1 };
	static qcom_cpufreq_domain domain = { .owner = &owner };
	cpufreq_opp *opps = NULL;
	size_t count = 0, icc_count = 0;
	fdt tree = storage;
	int opp, r;

	memzero(storage, sizeof(storage));
	check(!fdt_create_empty_tree(tree, sizeof(storage)), "create an OPP fixture tree");
	check(add_node(tree, 0, "cpus") >= 0 && add_node(tree, 0, "opp-table") >= 0,
	      "add an OPP table node");
	check(!fdt_setprop_string(tree, fdt_path_offset(tree, "/opp-table"), "compatible",
				 "operating-points-v2") &&
		  !fdt_setprop_u32(tree, fdt_path_offset(tree, "/opp-table"), "phandle", 20),
	      "describe the OPP table");
	opp = fdt_add_subnode(tree, fdt_path_offset(tree, "/opp-table"), "opp-600000000");
	check(opp >= 0 && !fdt_setprop_u64(tree, opp, "opp-hz", 600000000ULL) &&
		  !fdt_setprop_u32(tree, opp, "opp-microvolt", 900000),
	      "describe a 600 MHz OPP");
	opp = fdt_add_subnode(tree, fdt_path_offset(tree, "/opp-table"), "opp-1200000000");
	check(opp >= 0 && !fdt_setprop_u64(tree, opp, "opp-hz", 1200000000ULL) &&
		  !fdt_setprop_u32(tree, opp, "opp-microvolt", 1050000),
	      "describe a 1.2 GHz OPP");
	check(fdt_add_subnode(tree, fdt_path_offset(tree, "/cpus"), "cpu@0") >= 0,
	      "add the CPU node");
	processor.of = (of_node){ .fdt = &tree, .node = fdt_path_offset(tree, "/cpus/cpu@0") };
	check(!fdt_setprop_u32(tree, processor.of.node, "operating-points-v2", 20),
	      "attach the OPP table to the CPU");
	domain.cpus = (cpu *[]){ &processor };
	domain.cpu_count = 1;
	domain.lut_count = 3;
	domain.selectable_count = 3;
	domain.lut[0] = (qcom_cpufreq_lut_entry){
		.frequency_hz = 300000000, .microvolt = 800000, .selectable = true,
	};
	domain.lut[1] = (qcom_cpufreq_lut_entry){
		.frequency_hz = 600000000, .microvolt = 900000, .selectable = true,
	};
	domain.lut[2] = (qcom_cpufreq_lut_entry){
		.frequency_hz = 1200000000, .microvolt = 1100000,
		.selectable = true, .boost = true,
	};
	check(qcom_cpufreq_build_opps(&domain, &opps, &count, &icc_count) == 0,
	      "build OPPs from a real table");
	check(count == 2 && icc_count == 0, "keep only LUT rates present in the OPP table");
	check(opps[0].frequency_hz == 600000000 && opps[0].driver_index == 1,
	      "match an OPP by frequency and keep its LUT index");
	check(opps[1].boost && opps[1].frequency_hz == 1200000000,
	      "carry the boost flag into the OPP");
	cpufreq_opp_table_free(opps, count);
	opps = NULL;
	check(!fdt_delprop(tree, processor.of.node, "operating-points-v2") &&
		  qcom_cpufreq_build_opps(&domain, &opps, &count, &icc_count) == 0,
	      "build every selectable LUT rate without a DT OPP table");
	check(count == 3, "use the LUT when the CPU has no OPP table");
	cpufreq_opp_table_free(opps, count);
	opps = NULL;
	check(add_node(tree, 0, "bad-table") >= 0 &&
		  !fdt_setprop_u32(tree, fdt_path_offset(tree, "/bad-table"), "phandle", 21),
	      "add a non-OPP table");
	processor.of.node = fdt_path_offset(tree, "/cpus/cpu@0");
	r = fdt_setprop_u32(tree, processor.of.node, "operating-points-v2", 21);
	check(!r, "point the CPU at a non-OPP table");
	r = qcom_cpufreq_build_opps(&domain, &opps, &count, &icc_count);
	check(r != 0 && !opps && !count && !icc_count,
	      "reject an invalid OPP table without publishing OPPs");
	cpufreq_opp_table_free(opps, count);
}

static void test_resources_and_votes(void)
{
	static uint8_t window[0x400];
	static qcom_cpufreq_hw owner = { .soc = &qcom_cpufreq_epss };
	static qcom_cpufreq_domain domain = { .owner = &owner, .base = window };
	static cpufreq_domain frequency = {0};

	domain.cpu_count = 4;
	domain.length = sizeof(window);
	check(qcom_cpufreq_resource_required(&domain) == 0,
	      "accept a full EPSS register window");
	domain.length = 0x320;
	check(qcom_cpufreq_resource_required(&domain) == ERANGE,
	      "reject a window shorter than the performance state votes");
	domain.length = sizeof(window);
	domain.enabled = true;
	domain.cpu_count = 3;
	domain.per_core_dcvs = true;
	domain.lut[2].selectable = true;
	frequency.driver_data = &domain;
	check(qcom_cpufreq_domain_ops.set_driver_index(&frequency, 2) == 0,
	      "write a per-core performance index");
	check(mmio_read32(window + qcom_cpufreq_epss.reg_perf_state) == 2 &&
		  mmio_read32(window + qcom_cpufreq_epss.reg_perf_state + 4) == 2 &&
		  mmio_read32(window + qcom_cpufreq_epss.reg_perf_state + 8) == 2,
	      "vote once for each CPU in a per-core DCVS domain");
	domain.per_core_dcvs = false;
	check(qcom_cpufreq_domain_ops.set_driver_index(&frequency, 1) == EINVAL,
	      "reject an unselectable LUT index");
	domain.enabled = false;
	check(qcom_cpufreq_domain_ops.set_driver_index(&frequency, 2) == EINVAL,
	      "reject a vote in a disabled domain");
}

static int qcom_cpufreq_test(void)
{
	passed = failed = 0;
	test_read_lut();
	test_shared_opps();
	test_build_opps();
	test_resources_and_votes();
	log_info("Qualcomm CPUFreq HW: %u passed, %u failed", passed, failed);
	return failed ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(qcom_cpufreq_hw, "qcom-cpufreq-hw", "Qualcomm CPUFreq HW/EPSS",
			 qcom_cpufreq_test, SELFTEST_ALLOW_ENODEV);
