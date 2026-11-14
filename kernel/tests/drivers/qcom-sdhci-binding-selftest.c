/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "sdhci-binding-test"
#include "../../drivers/storage/mmc/sdhci-msm/sdhci-msm.h"
#include<kernel/core/of.h>
#include <kernel/tests/selftest.h>

typedef struct sdhci_binding_test {
	uint8_t storage[32768];
	fdt tree;
	device *devs;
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
	return fdt_add_subnode(test->tree, of_path_offset(test->tree, "/soc"),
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
	static const char *const downstream[] = { "hc_mem", "core_mem" };
	static const char *const downstream_v5[] = { "hc_mem", "cqhci" };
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

	node = fdt_add_subnode(test->tree, of_path_offset(test->tree, "/soc"),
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

	node = fdt_add_subnode(test->tree, of_path_offset(test->tree, "/soc"),
			       "mmc@3000");
	if (node >= 0) {
		set_strings(test, node, "compatible", v4, 2);
		set_strings(test, node, "reg-names", swapped, 2);
		fdt_setprop(test->tree, node, "reg", v4_swapped, sizeof(v4_swapped));
		variant = variant_of(test, node, &match);
		r = map(test, node, &sdhci, variant);
		check(test, !r && sdhci.base == (uint8_t *)(uintptr_t)0x2000 &&
		      sdhci.core_base == (uint8_t *)(uintptr_t)0x1000,
		      "v4 host and core follow reg order like Linux");
	}

	node = fdt_add_subnode(test->tree, of_path_offset(test->tree, "/soc"),
			       "mmc@4000");
	if (node >= 0) {
		set_strings(test, node, "compatible", v4, 2);
		set_strings(test, node, "reg-names", v4_names, 1);
		fdt_setprop(test->tree, node, "reg", v5_reg, sizeof(v5_reg));
		variant = variant_of(test, node, &match);
		check(test, map(test, node, &sdhci, variant) == ENOENT,
		      "v4 without a second reg window is rejected");
	}

	node = fdt_add_subnode(test->tree, of_path_offset(test->tree, "/soc"),
			       "mmc@5000");
	if (node >= 0) {
		set_strings(test, node, "compatible", v4, 2);
		set_strings(test, node, "reg-names", v4_names, 2);
		fdt_setprop(test->tree, node, "reg", short_reg, sizeof(short_reg));
		variant = variant_of(test, node, &match);
		check(test, map(test, node, &sdhci, variant) == ERANGE,
		      "a v4 host window shorter than the register set is rejected");
	}

	node = fdt_add_subnode(test->tree, of_path_offset(test->tree, "/soc"),
			       "mmc@6000");
	if (node >= 0) {
		set_strings(test, node, "compatible", v5, 2);
		set_strings(test, node, "reg-names", v4_names, 1);
		fdt_setprop(test->tree, node, "reg", v5_short, sizeof(v5_short));
		variant = variant_of(test, node, &match);
		check(test, map(test, node, &sdhci, variant) == ERANGE,
		      "a short v5 host window is rejected");
	}

	node = fdt_add_subnode(test->tree, of_path_offset(test->tree, "/soc"),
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

	node = fdt_add_subnode(test->tree, of_path_offset(test->tree, "/soc"),
			       "mmc@8000");
	if (node >= 0) {
		set_strings(test, node, "compatible", v4, 2);
		set_strings(test, node, "reg-names", bogus, 2);
		fdt_setprop(test->tree, node, "reg", v4_reg, sizeof(v4_reg));
		variant = variant_of(test, node, &match);
		r = map(test, node, &sdhci, variant);
		check(test, !r && sdhci.base == (uint8_t *)(uintptr_t)0x1000 &&
		      sdhci.core_base == (uint8_t *)(uintptr_t)0x2000,
		      "an unknown reg-name still resolves by reg order");
	}

	node = fdt_add_subnode(test->tree, of_path_offset(test->tree, "/soc"),
			       "mmc@d000");
	if (node >= 0) {
		set_strings(test, node, "compatible", v4, 2);
		set_strings(test, node, "reg-names", downstream, 2);
		fdt_setprop(test->tree, node, "reg", v4_reg, sizeof(v4_reg));
		variant = variant_of(test, node, &match);
		r = map(test, node, &sdhci, variant);
		check(test, !r && sdhci.base == (uint8_t *)(uintptr_t)0x1000 &&
		      sdhci.core_base == (uint8_t *)(uintptr_t)0x2000,
		      "downstream hc_mem/core_mem windows map like Linux");
	}

	node = fdt_add_subnode(test->tree, of_path_offset(test->tree, "/soc"),
			       "mmc@e000");
	if (node >= 0) {
		set_strings(test, node, "compatible", v5, 2);
		set_strings(test, node, "reg-names", downstream_v5, 2);
		fdt_setprop(test->tree, node, "reg", v5_extra, sizeof(v5_extra));
		variant = variant_of(test, node, &match);
		r = map(test, node, &sdhci, variant);
		check(test, !r && sdhci.base == sdhci.core_base &&
		      sdhci.base == (uint8_t *)(uintptr_t)0x7000 &&
		      sdhci.cqe_base == (uint8_t *)(uintptr_t)0x8000,
		      "downstream hc_mem host and named cqhci window resolve");
	}

	node = fdt_add_subnode(test->tree, of_path_offset(test->tree, "/soc"),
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

	node = fdt_add_subnode(test->tree, of_path_offset(test->tree, "/soc"),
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

	node = fdt_add_subnode(test->tree, of_path_offset(test->tree, "/soc"),
			       "mmc@d000");
	if (node >= 0) {
		static const char *const vendor[] = { "qcom,sdhci-msm" };

		set_strings(test, node, "compatible", vendor, 1);
		variant = variant_of(test, node, &match);
		check(test, variant && variant->offsets && !variant->mci_removed,
		      "the vendor compatible resolves to the v4 register layout");
	}

	node = fdt_add_subnode(test->tree, of_path_offset(test->tree, "/soc"),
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

	node = fdt_add_subnode(test->tree, of_path_offset(test->tree, "/soc"),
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

static void set_u64(fdt tree,int node,const char *name,uint64_t value)
{
	fdt32_t cells[]={cpu_to_fdt32((uint32_t)(value>>32)),cpu_to_fdt32((uint32_t)value)};
	fdt_setprop(tree,node,name,cells,sizeof(cells));
}

static void set_u32s(fdt tree,int node,const char *name,uint32_t first,uint32_t second)
{
	fdt32_t cells[]={cpu_to_fdt32(first),cpu_to_fdt32(second)};
	fdt_setprop(tree,node,name,cells,sizeof(cells));
}

static int fixture_reg_enable(regulator_dev *rdev)
{
	*(bool *)regulator_get_drvdata(rdev)=true;
	return 0;
}

static int fixture_reg_disable(regulator_dev *rdev)
{
	*(bool *)regulator_get_drvdata(rdev)=false;
	return 0;
}

static int fixture_reg_is_enabled(regulator_dev *rdev)
{
	return *(bool *)regulator_get_drvdata(rdev);
}

static int fixture_reg_list_voltage(regulator_dev *rdev,unsigned selector)
{
	(void)rdev;
	return selector?EINVAL:1800000;
}

static const regulator_ops fixture_reg_ops={
	.enable=fixture_reg_enable,.disable=fixture_reg_disable,
	.is_enabled=fixture_reg_is_enabled,.list_voltage=fixture_reg_list_voltage,
};

static regulator_dev *add_regulator(sdhci_binding_test *test,int offset,
				    const char *name,bool *enabled)
{
	regulator_desc *desc=zalloc(sizeof(*desc));
	regulator_config config={0};
	of_node node;
	regulator_dev *rdev;

	if(!desc||offset<0){
		free(desc);
		return NULL;
	}
	desc->name=name;
	desc->ops=&fixture_reg_ops;
	desc->fixed_uV=1800000;
	desc->n_voltages=1;
	node=(of_node){.fdt=&test->tree,.node=offset};
	config.dev=test->devs;
	config.of_node=&node;
	config.driver_data=enabled;
	rdev=regulator_register(desc,&config);
	if(!rdev){
		log_error("%s: regulator_register failed: %s",name,strerror(errno));
		free(desc);
	}
	return rdev;
}

static void test_dll_hsr(sdhci_binding_test *test)
{
	fdt32_t cells[]={
		cpu_to_fdt32(0x0007442c),cpu_to_fdt32(0),cpu_to_fdt32(0x10),
		cpu_to_fdt32(0x090106c0),cpu_to_fdt32(0x80040868),
	};
	qcom_sdhci sdhci={0};
	device *dev;
	int node;

	node=fdt_add_subnode(test->tree,0,"mmc-hsr");
	if(node<0){
		check(test,false,"create the DLL HSR fixture");
		return;
	}
	dev=device_create_by_driver(&sdhci_binding_test_driver);
	if(!dev){
		check(test,false,"allocate the DLL HSR consumer");
		return;
	}
	dev->of=(of_node){.fdt=&test->tree,.node=node};
	fdt_setprop(test->tree,node,"qcom,dll-hsr-list",cells,sizeof(cells));
	check(test,!qcom_sdhci_parse_dll_hsr(dev,&sdhci)&&
	      sdhci.dll_hsr[0]==0x0007442c&&sdhci.dll_hsr[4]==0x80040868,
	      "a five-cell DLL HSR list is normalized");
	fdt_setprop(test->tree,node,"qcom,dll-hsr-list",cells,4*sizeof(fdt32_t));
	check(test,qcom_sdhci_parse_dll_hsr(dev,&sdhci)==EINVAL,
	      "a short DLL HSR list is rejected");
	fdt_delprop(test->tree,node,"qcom,dll-hsr-list");
	check(test,!qcom_sdhci_parse_dll_hsr(dev,&sdhci),
	      "an absent DLL HSR list keeps the driver defaults");
	free(dev);
}

static void test_power(sdhci_binding_test *test)
{
	static const qcom_sdhci_offsets offsets={
		.pwrctl_status=0x00,.pwrctl_mask=0x04,.pwrctl_clear=0x10,
		.pwrctl_ctl=0x08,.vendor_spec=0x0c,
	};
	uint8_t regs[0x20],core[0x20];
	uint32_t *core32=(uint32_t *)core;
	qcom_sdhci sdhci={0};
	bool vmmc_on=false,vqmmc_on=false;
	regulator_dev *rdevs[2];
	int supply[2];
	regulator *vmmc=NULL,*vqmmc=NULL;
	device *dev;
	fdt32_t phandle;
	int node;
	int r;

	memzero(regs,sizeof(regs));
	memzero(core,sizeof(core));
	sdhci.base=regs;
	sdhci.core_base=core;
	sdhci.offsets=&offsets;
	sdhci.supports_1v8=true;
	sdhci.supports_3v=true;
	sdhci.dev=test->devs;
	spinlock_init(&sdhci.pwr_lock);
	core[0x00]=CORE_PWRCTL_BUS_ON;
	check(test,qcom_sdhci_handle_power_irq(&sdhci)&&
	      core32[4]==CORE_PWRCTL_BUS_ON&&
	      core32[2]==(CORE_PWRCTL_BUS_SUCCESS|CORE_PWRCTL_IO_SUCCESS)&&
	      sdhci.curr_pwr_state==REQ_BUS_ON&&
	      sdhci.curr_io_level==REQ_IO_HIGH&&
	      !(core32[3]&CORE_IO_PAD_PWR_SWITCH)&&
	      (core32[3]&CORE_IO_PAD_PWR_SWITCH_EN),
	      "a power IRQ clears status before acknowledging the bus state");
	core[0x00]=CORE_PWRCTL_IO_LOW;
	core32[3]=0;
	check(test,qcom_sdhci_handle_power_irq(&sdhci)&&
	      sdhci.curr_io_level==REQ_IO_LOW&&
	      (core32[3]&CORE_IO_PAD_PWR_SWITCH),
	      "an IO low IRQ switches the pad to 1.8 V");
	core[0x00]=0;
	check(test,!qcom_sdhci_handle_power_irq(&sdhci),
	      "an idle power IRQ reports no work without touching the ack");

	fdt_add_subnode(test->tree,0,"reg-vdd-io");
	fdt_add_subnode(test->tree,0,"reg-vdd");
	fdt_add_subnode(test->tree,0,"sdhci-power");
	/* Every property insertion moves later nodes, so look up each path. */
	supply[0]=of_path_offset(test->tree,"/reg-vdd");
	if(supply[0]>=0)fdt_setprop_u32(test->tree,supply[0],"phandle",3);
	supply[1]=of_path_offset(test->tree,"/reg-vdd-io");
	if(supply[1]>=0)fdt_setprop_u32(test->tree,supply[1],"phandle",4);
	node=of_path_offset(test->tree,"/sdhci-power");
	phandle=cpu_to_fdt32(3);
	if(node>=0)fdt_setprop(test->tree,node,"vdd-supply",&phandle,sizeof(phandle));
	node=of_path_offset(test->tree,"/sdhci-power");
	phandle=cpu_to_fdt32(4);
	if(node>=0)fdt_setprop(test->tree,node,"vdd-io-supply",&phandle,sizeof(phandle));
	supply[0]=of_path_offset(test->tree,"/reg-vdd");
	supply[1]=of_path_offset(test->tree,"/reg-vdd-io");
	node=of_path_offset(test->tree,"/sdhci-power");
	rdevs[0]=add_regulator(test,supply[0],"reg-vdd",&vmmc_on);
	rdevs[1]=add_regulator(test,supply[1],"reg-vdd-io",&vqmmc_on);
	if(node<0||!rdevs[0]||!rdevs[1]){
		check(test,false,"create the legacy regulator fixture");
		return;
	}
	dev=device_create_by_driver(&sdhci_binding_test_driver);
	if(!dev){
		check(test,false,"allocate the legacy regulator consumer");
		return;
	}
	dev->of=(of_node){.fdt=&test->tree,.node=node};
	r=qcom_sdhci_optional_regulator(dev,"vmmc",&vmmc)||
	  qcom_sdhci_optional_regulator(dev,"vqmmc",&vqmmc);
	check(test,!r&&vmmc&&vqmmc&&
	      !regulator_enable(vmmc)&&vmmc_on&&
	      !regulator_enable(vqmmc)&&vqmmc_on,
	      "vdd and vdd-io aliases supply vmmc and vqmmc");
	check(test,!regulator_disable(vqmmc)&&!vqmmc_on&&
	      !regulator_disable(vmmc)&&!vmmc_on,
	      "both rail aliases disable without leaking an enabled vote");
	if(vmmc)regulator_put(vmmc);
	if(vqmmc)regulator_put(vqmmc);
	free(dev);
	(void)regulator_unregister(rdevs[0]);
	(void)regulator_unregister(rdevs[1]);
}

static void test_icc_votes(sdhci_binding_test *test)
{
	uint32_t avg[2],peak[2];
	uint32_t one[]={cpu_to_fdt32(1)};
	device *dev;
	int opps,consumer,node;

	opps=fdt_add_subnode(test->tree,0,"opp-table");
	consumer=fdt_add_subnode(test->tree,0,"mmc-opp");
	if(opps<0||consumer<0){
		check(test,false,"create OPP interconnect fixture");
		return;
	}
	fdt_setprop_u32(test->tree,opps,"phandle",1);
	fdt_setprop_string(test->tree,opps,"compatible","operating-points-v2");
	node=fdt_add_subnode(test->tree,opps,"opp-100000000");
	if(node>=0){
		set_u64(test->tree,node,"opp-hz",100000000);
		set_u32s(test->tree,node,"opp-peak-kBps",160000,100000);
		set_u32s(test->tree,node,"opp-avg-kBps",50000,20000);
	}
	node=fdt_add_subnode(test->tree,opps,"opp-202000000");
	if(node>=0){
		set_u64(test->tree,node,"opp-hz",202000000);
		fdt32_t short_peak[]={cpu_to_fdt32(200000)};
		fdt_setprop(test->tree,node,"opp-peak-kBps",short_peak,sizeof(short_peak));
	}
	fdt_setprop(test->tree,consumer,"operating-points-v2",one,sizeof(one));
	dev=make_device(test,of_path_offset(test->tree,"/mmc-opp"));
	if(!dev){
		check(test,false,"create OPP vote consumer");
		return;
	}
	check(test,!qcom_sdhci_get_icc_votes(dev,100000000,avg,peak,2)&&
	      avg[0]==50000&&avg[1]==20000&&peak[0]==160000&&peak[1]==100000,
	      "two interconnect paths read peak and average OPP votes");
	check(test,qcom_sdhci_get_icc_votes(dev,100000000,avg,peak,1)==EINVAL,
	      "an OPP path count mismatch is rejected");
	check(test,qcom_sdhci_get_icc_votes(dev,150000000,avg,peak,2)==ERANGE,
	      "an unsupported OPP rate has no interconnect vote");
	check(test,qcom_sdhci_get_icc_votes(dev,202000000,avg,peak,2)==EINVAL,
	      "a short OPP bandwidth list is rejected");
	fdt_delprop(test->tree,of_path_offset(test->tree,"/mmc-opp"),
		    "operating-points-v2");
	check(test,qcom_sdhci_get_icc_votes(dev,100000000,avg,peak,2)==ENOENT,
	      "a consumer without an OPP table reports no table");
	device_mem_free_all(dev);
	free(dev);
}

static int sdhci_binding_selftest(void)
{
	sdhci_binding_test *test;
	int soc;

	if (!(test = zalloc(sizeof(*test))))
		return ENOMEM;
	if (!(test->devs = device_create_by_driver(&sdhci_binding_test_driver))) {
		free(test);
		return ENOMEM;
	}
	test->tree = test->storage;
	if (fdt_create_empty_tree(test->tree, sizeof(test->storage)) ||
	    fdt_setprop_u32(test->tree, 0, "#address-cells", 2) ||
	    fdt_setprop_u32(test->tree, 0, "#size-cells", 2) ||
	    (soc = fdt_add_subnode(test->tree, 0, "soc")) < 0 ||
	    fdt_setprop_u32(test->tree, soc, "#address-cells", 2) ||
	    fdt_setprop_u32(test->tree, soc, "#size-cells", 2) ||
	    fdt_setprop(test->tree, soc, "ranges", NULL, 0)) {
		log_error("FAIL: create SDCC binding test tree");
		free(test->devs);
		free(test);
		return EINVAL;
	}
	test_resources(test);
	test_icc_votes(test);
	test_dll_hsr(test);
	test_power(test);
	log_info("=== SDCC binding self test: %u passed, %u failed ===",
		 test->passed, test->failed);
	soc = test->failed ? EIO : 0;
	free(test->devs);
	free(test);
	return soc;
}

REGISTER_DRIVER_SELFTEST(qcom_sdhci_binding, "qcom-sdhci-binding",
			 "Qualcomm SDCC binding resources", sdhci_binding_selftest,
			 SELFTEST_DEFAULT);
