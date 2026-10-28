// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "qcom-power-binding-test"

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/log.h>
#include<kernel/core/of.h>
#include<kernel/fs/filesystem.h>
#include<kernel/tests/selftest.h>

struct fixture {
	fdt tree;
	void *data;
	size_t size;
};

static int fixture_load(struct fixture *f, const char *name)
{
	char path[96];
	file *handle = NULL;
	size_t done;
	int r;
	snprintf(path, sizeof(path), "/qcom-power/%s.dtb", name);
	r = file_open(NULL, &handle, path, FILE_READ);
	if (r)
		return r;
	r = file_get_size(handle, &f->size);
	if (r)
		goto out;
	if (f->size < sizeof(struct fdt_header) || f->size > 1024U * 1024U) {
		r = EINVAL;
		goto out;
	}
	f->data = malloc(f->size);
	if (!f->data) {
		r = ENOMEM;
		goto out;
	}
	r = file_read(handle, f->data, f->size, &done);
	if (r)
		goto out;
	if (done != f->size || fdt_check_header(f->data) || fdt_totalsize(f->data) > f->size)
		r = EINVAL;
	f->tree = f->data;
out:
	file_unref(handle);
	if (r)
		free(f->data);
	return r;
}

static void fixture_free(struct fixture *f)
{
	free(f->data);
	memzero(f, sizeof(*f));
}

static bool property_equals(fdt tree, int node, const char *name, const char *value)
{
	int length;
	const char *property = fdt_getprop(tree, node, name, &length);
	return property && length == (int)strlen(value) + 1 && !strcmp(property, value);
}

static bool stringlist_has(fdt tree, int node, const char *name, const char *value)
{
	int length = fdt_stringlist_count(tree, node, name);
	for (int i = 0; i < length; i++)
		if (!strcmp(fdt_stringlist_get(tree, node, name, i, NULL), value))
			return true;
	return false;
}

static of_node node_at(fdt *tree, int node)
{
	return (of_node){.fdt = tree, .node = node};
}

static int validate_power_domain_consumer(fdt tree, int consumer, int provider, uint32_t domain)
{
	of_node node = node_at(&tree, consumer);
	of_phandle_args args;
	uint32_t cells;
	int r;
	r = of_parse_phandle_with_args(&node, "power-domains", "#power-domain-cells", 0, &args);
	if (r)
		return r;
	if (args.node.node != provider || args.args_count != 1 || args.args[0] != domain)
		return EINVAL;
	r = of_read_u32(&args.node, "#power-domain-cells", &cells);
	if (r)
		return r;
	return cells == 1 ? 0 : EINVAL;
}

struct extra_consumer {
	const char *path;
	uint32_t domain;
};

static int validate_extra_consumers(fdt tree, int provider,
				    const struct extra_consumer *items, size_t count)
{
	for (size_t i = 0; i < count; i++) {
		int consumer = fdt_path_offset(tree, items[i].path);
		int r;
		if (consumer < 0)
			return ENOENT;
		r = validate_power_domain_consumer(tree, consumer, provider, items[i].domain);
		if (r)
			return r;
	}
	return 0;
}

static int validate_legacy(fdt tree, const char *soc, const char *channel_property,
			   const char *channel, const char *parent_compatible,
			   const char *pd_compatible, uint32_t domain)
{
	int requests = fdt_node_offset_by_compatible(tree, -1, soc);
	int power, consumer, parent;
	const char *value;
	int r;
	if (requests < 0 || (!stringlist_has(tree, requests, "compatible", "qcom,smd-rpm") &&
			     !stringlist_has(tree, requests, "compatible", "qcom,glink-smd-rpm")))
		return ENODEV;
	if (!property_equals(tree, requests, channel_property, channel))
		return EINVAL;
	parent = fdt_parent_offset(tree, requests);
	if (parent < 0 || fdt_node_check_compatible(tree, parent, parent_compatible))
		return EINVAL;
	power = fdt_node_offset_by_compatible(tree, -1, pd_compatible);
	if (power < 0)
		return ENODEV;
	consumer = fdt_path_offset(tree, "/consumer");
	if (consumer < 0)
		return ENOENT;
	r = validate_power_domain_consumer(tree, consumer, power, domain);
	if (r)
		return r;
	value = fdt_getprop(tree, power, "#power-domain-cells", NULL);
	return value ? (int)fdt32_to_cpu(*(const fdt32_t *)value) == 1 ? 0 : EINVAL : EINVAL;
}

static int malformed_tree(void)
{
	static uint8_t storage[4096];
	fdt tree = storage;
	int provider, consumer, requests;
	int r;
	r = fdt_create_empty_tree(tree, sizeof(storage));
	if (r)
		return -r;
	provider = fdt_add_subnode(tree, 0, "provider");
	if (provider < 0 || fdt_setprop_string(tree, provider, "compatible", "qcom,test-rpmpd"))
		return EINVAL;
	if (fdt_setprop_u32(tree, provider, "phandle", 1))
		return EINVAL;
	consumer = fdt_add_subnode(tree, 0, "consumer");
	if (consumer < 0 || fdt_setprop_u32(tree, consumer, "power-domains", 1))
		return EINVAL;
	of_node node = node_at(&tree, consumer);
	of_phandle_args args;
	r = of_parse_phandle_with_args(&node, "power-domains", "#power-domain-cells", 0, &args);
	if (r != EINVAL)
		return r ? r : ENXIO;
	if (fdt_setprop_u32(tree, consumer, "power-domains", 0xdeadbeefU))
		return E2BIG;
	r = of_parse_phandle_with_args(&node, "power-domains", "#power-domain-cells", 0, &args);
	if (r != ENOENT)
		return r ? r : EINVAL;
	requests = fdt_add_subnode(tree, 0, "requests");
	if (requests < 0 || fdt_setprop_string(tree, requests, "compatible", "qcom,smd-rpm") ||
	    fdt_getprop(tree, requests, "qcom,smd-channels", NULL) ||
	    fdt_parent_offset(tree, requests) != 0)
		return EINVAL;
	return 0;
}

static int check_legacy_fixtures(unsigned *passed, unsigned *failed)
{
	static const struct {
		const char *name, *soc, *channel_property, *channel, *parent, *pd;
		uint32_t domain;
	} cases[] = {
		{"msm8916", "qcom,rpm-msm8916", "qcom,smd-channels", "rpm_requests",
		 "qcom,smd-edge", "qcom,msm8916-rpmpd", 0},
		{"msm8998", "qcom,rpm-msm8998", "qcom,glink-channels", "rpm_requests",
		 "qcom,glink-rpm", "qcom,msm8998-rpmpd", 0},
		{"sdm660", "qcom,rpm-sdm660", "qcom,glink-channels", "rpm_requests",
		 "qcom,glink-rpm", "qcom,sdm660-rpmpd", 1},
	};
#define check(c, w)                                                                                \
	do {                                                                                       \
		if (c)                                                                             \
			(*passed)++;                                                               \
		else {                                                                             \
			(*failed)++;                                                               \
			log_error("FAIL: %s", w);                                                  \
		}                                                                                  \
	} while (0)
	for (size_t i = 0; i < ARRAY_SIZE(cases); i++) {
		struct fixture f = {0};
		int r = fixture_load(&f, cases[i].name);
		check(!r, "load a legacy RPM fixture");
		if (r)
			continue;
		r = validate_legacy(f.tree, cases[i].soc, cases[i].channel_property,
				    cases[i].channel, cases[i].parent, cases[i].pd,
				    cases[i].domain);
		check(!r, "distinguish SMD and GLINK-RPM and parse the consumer");
		int rpmpd = fdt_node_offset_by_compatible(f.tree, -1, cases[i].pd);
		check(rpmpd >= 0 && fdt_getprop(f.tree, rpmpd, "#power-domain-cells", NULL),
		      "require the RPM power-domain cell count");
		if (!strcmp(cases[i].name, "msm8916")) {
			static const struct extra_consumer extras[] = {
				{"/consumer-ao", 1}, {"/consumer-vfc", 2},
				{"/consumer-mx", 3},
			};
			check(!validate_extra_consumers(f.tree, rpmpd, extras,
							ARRAY_SIZE(extras)),
			      "parse msm8916 active, floor and mx consumers");
		} else if (!strcmp(cases[i].name, "msm8998")) {
			static const struct extra_consumer extras[] = {
				{"/consumer-ao", 1}, {"/consumer-vfl", 2},
				{"/consumer-mx", 3}, {"/consumer-ssc", 6},
				{"/consumer-ssc-mx", 8},
			};
			check(!validate_extra_consumers(f.tree, rpmpd, extras,
							ARRAY_SIZE(extras)),
			      "parse msm8998 rwsc/rwsm and floor consumers");
		} else {
			static const struct extra_consumer extras[] = {
				{"/consumer-ao", 1}, {"/consumer-vfl", 2},
				{"/consumer-mx", 3}, {"/consumer-ssc", 6},
				{"/consumer-ssc-mx", 8},
			};
			check(!validate_extra_consumers(f.tree, rpmpd, extras,
							ARRAY_SIZE(extras)),
			      "parse sdm660 rwlc/rwlm and floor consumers");
		}
		if (!strcmp(cases[i].name, "msm8916")) {
			int requests = fdt_node_offset_by_compatible(f.tree, -1, cases[i].soc);
			int rails =
				fdt_path_offset(f.tree, "/rpm/smd-edge/rpm-requests/regulators");
			int l1 =
				fdt_path_offset(f.tree, "/rpm/smd-edge/rpm-requests/regulators/l1");
			check(rails >= 0 &&
				      !fdt_node_check_compatible(f.tree, rails,
								 "qcom,rpm-pm8916-regulators") &&
				      requests > 0 && l1 > 0 && fdt_is_enabled(f.tree, l1),
			      "accept the mainline SMD regulator binding spelling");
		}
		int broken = fdt_path_offset(f.tree, "/broken-rpm-requests");
		if (broken >= 0) {
			check(!property_equals(f.tree, broken, "qcom,smd-channels",
					       "rpm_requests") &&
				      fdt_parent_offset(f.tree, broken) == 0,
			      "reject an RPM request node without a transport parent or channel");
		}
		fixture_free(&f);
	}
	return *failed ? EIO : 0;
#undef check
}

static int check_rpmh_fixtures(unsigned *passed, unsigned *failed)
{
#define check(c, w)                                                                                \
	do {                                                                                       \
		if (c)                                                                             \
			(*passed)++;                                                               \
		else {                                                                             \
			(*failed)++;                                                               \
			log_error("FAIL: %s", w);                                                  \
		}                                                                                  \
	} while (0)
	struct fixture rsc = {0}, reg = {0};
	int r = fixture_load(&rsc, "rpmh-rsc");
	check(!r, "load the RPMh RSC fixture");
	if (!r) {
		int cmd = fdt_node_offset_by_compatible(rsc.tree, -1, "qcom,cmd-db");
		int controller = fdt_node_offset_by_compatible(rsc.tree, -1, "qcom,rpmh-rsc");
		int pd = fdt_node_offset_by_compatible(rsc.tree, -1, "qcom,sm8550-rpmhpd");
		int bcm = fdt_node_offset_by_compatible(rsc.tree, -1, "qcom,rpmh-bcm");
		int consumer = fdt_path_offset(rsc.tree, "/consumer");
		check(cmd >= 0 && fdt_getprop(rsc.tree, cmd, "reg", NULL) && controller >= 0 &&
			      fdt_stringlist_count(rsc.tree, controller, "reg-names") == 3 &&
			      fdt_getprop(rsc.tree, controller, "qcom,tcs-offset", NULL) &&
			      fdt_getprop(rsc.tree, controller, "qcom,tcs-config", NULL),
		      "parse cmd-db, DRV registers and TCS layout");
		check(pd >= 0 && bcm >= 0 && consumer >= 0 &&
			      !validate_power_domain_consumer(rsc.tree, consumer, pd, 0),
		      "resolve the RSC power-domain provider and BCM child");
		fixture_free(&rsc);
	}
	r = fixture_load(&reg, "rpmh-regulator");
	check(!r, "load the RPMh regulator fixture");
	if (!r) {
		int pmic =
			fdt_node_offset_by_compatible(reg.tree, -1, "qcom,pm8550-rpmh-regulators");
		int ldo1 = fdt_path_offset(reg.tree, "/pmic/ldo1");
		int ldo2 = fdt_path_offset(reg.tree, "/pmic/ldo2");
		int bob = fdt_path_offset(reg.tree, "/pmic/bob1");
		int parent_supply = fdt_path_offset(reg.tree, "/pmic");
		of_node node = node_at(&reg.tree, parent_supply);
		of_phandle_args args;
		check(pmic >= 0 && property_equals(reg.tree, pmic, "qcom,pmic-id", "a") &&
			      ldo1 >= 0 && bob >= 0 &&
			      fdt_getprop(reg.tree, ldo1, "qcom,set", NULL) &&
			      fdt_getprop(reg.tree, bob, "qcom,always-wait-for-ack", NULL),
		      "parse PMIC identity, rail voters and always-wait policy");
		check(ldo2 >= 0 && !fdt_is_enabled(reg.tree, ldo2) &&
			      !fdt_getprop(reg.tree, ldo2, "qcom,set", NULL),
		      "leave a disabled rail out of registration");
		check(!of_parse_phandle_with_fixed_args(&node, "vdd-l1-supply", 0, 0, &args) &&
			      args.node.node == pmic &&
			      !of_parse_phandle_with_fixed_args(&node, "vdd-bob1-supply", 0, 0,
								&args) &&
			      args.node.node == pmic,
		      "resolve a rail supply from the PMIC parent node");
		int vrm = fdt_path_offset(reg.tree, "/regulator-vrm1");
		int smps2 = fdt_path_offset(reg.tree, "/regulator-vrm1/smps2");
		check(vrm >= 0 && smps2 >= 0 &&
			      !fdt_node_check_compatible(reg.tree, vrm,
							 "qcom,rpmh-vrm-regulator") &&
			      fdt_getprop(reg.tree, vrm, "qcom,resource-name", NULL) &&
			      fdt_getprop(reg.tree, vrm, "qcom,always-wait-for-ack", NULL) &&
			      fdt_getprop(reg.tree, vrm, "qcom,send-defaults", NULL) &&
			      fdt_stringlist_count(reg.tree, vrm, "compatible") == 1 &&
			      fdt_getprop(reg.tree, smps2, "qcom,set", NULL),
		      "parse the downstream VRM resource, defaults and voters");
		check(fdt_path_offset(reg.tree, "/regulator-arc1") >= 0 &&
			      fdt_path_offset(reg.tree, "/regulator-xob1") >= 0 &&
			      fdt_path_offset(reg.tree, "/regulator-pbs1") >= 0,
		      "parse the downstream ARC, XOB and PBS entry bindings");
		fixture_free(&reg);
	}
	return *failed ? EIO : 0;
#undef check
}

static int check_regulator_fixtures(unsigned *passed, unsigned *failed)
{
#define check(c, w)                                                                                \
	do {                                                                                       \
		if (c)                                                                             \
			(*passed)++;                                                               \
		else {                                                                             \
			(*failed)++;                                                               \
			log_error("FAIL: %s", w);                                                  \
		}                                                                                  \
	} while (0)
	struct fixture smd = {0}, spmi = {0};
	int r = fixture_load(&smd, "smd-regulator");
	check(!r, "load the SMD regulator fixture");
	if (!r) {
		int mainline =
			fdt_node_offset_by_compatible(smd.tree, -1, "qcom,rpm-pm8916-regulators");
		int resource = fdt_node_offset_by_compatible(smd.tree, -1,
							     "qcom,rpm-smd-regulator-resource");
		int voter = resource >= 0 ? fdt_first_subnode(smd.tree, resource) : -1;
		int l1 = fdt_path_offset(smd.tree, "/mainline/l1");
		int s1 = fdt_path_offset(smd.tree, "/mainline/s1");
		check(mainline >= 0 && s1 >= 0 &&
			      fdt_getprop(smd.tree, s1, "regulator-boot-on", NULL) && l1 >= 0 &&
			      !fdt_is_enabled(smd.tree, l1),
		      "parse mainline rails and skip a disabled child");
		check(resource >= 0 &&
			      property_equals(smd.tree, resource, "qcom,resource-name", "rwcx") &&
			      fdt_getprop(smd.tree, resource, "qcom,resource-id", NULL) &&
			      fdt_getprop(smd.tree, resource, "qcom,regulator-type", NULL) &&
			      !fdt_getprop(smd.tree, resource, "qcom,set", NULL) && voter >= 0 &&
			      fdt_getprop(smd.tree, voter, "qcom,set", NULL) &&
			      fdt_getprop(smd.tree, voter, "qcom,init-voltage", NULL),
		      "separate a downstream resource from its logical voters");
		fixture_free(&smd);
	}
	r = fixture_load(&spmi, "spmi-regulator");
	check(!r, "load the SPMI regulator fixture");
	if (!r) {
		int pmic0 = fdt_path_offset(spmi.tree, "/spmi/pmic@0");
		int pmic1 = fdt_path_offset(spmi.tree, "/spmi/pmic@1");
		int regulator =
			fdt_node_offset_by_compatible(spmi.tree, -1, "qcom,pm660-regulators");
		int l1 = fdt_path_offset(spmi.tree, "/spmi/pmic@0/regulators/l1");
		int consumer = fdt_path_offset(spmi.tree, "/consumer");
		of_node node = node_at(&spmi.tree, consumer);
		of_phandle_args args;
		uint32_t sid;
		check(pmic0 >= 0 && pmic1 >= 0 && regulator >= 0 &&
			      !of_read_u32(&(of_node){.fdt = &spmi.tree, .node = pmic0}, "reg",
					   &sid) &&
			      sid == 0 &&
			      !of_read_u32(&(of_node){.fdt = &spmi.tree, .node = pmic1}, "reg",
					   &sid) &&
			      sid == 1,
		      "keep two PMIC SIDs and their regulator nodes separate");
		check(l1 >= 0 && !fdt_is_enabled(spmi.tree, l1) &&
			      !of_parse_phandle_with_fixed_args(&node, "vdd-cx-supply", 0, 0,
								&args) &&
			      args.node.node ==
				      fdt_path_offset(spmi.tree, "/spmi/pmic@0/regulators/s1"),
		      "resolve a direct SPMI regulator supply and skip disabled rails");
		fixture_free(&spmi);
	}
	return *failed ? EIO : 0;
#undef check
}

static int check_rpmhpd_fixture(unsigned *passed, unsigned *failed)
{
#define check(c, w)                                                                                \
	do {                                                                                       \
		if (c)                                                                             \
			(*passed)++;                                                               \
		else {                                                                             \
			(*failed)++;                                                               \
			log_error("FAIL: %s", w);                                                  \
		}                                                                                  \
	} while (0)
	struct fixture pd = {0};
	int r = fixture_load(&pd, "rpmhpd");
	check(!r, "load the RPMh power-domain fixture");
	if (!r) {
		int sm8750 = fdt_node_offset_by_compatible(pd.tree, -1,
							   "qcom,sm8750-rpmhpd");
		int sm8650 = fdt_node_offset_by_compatible(pd.tree, -1,
							   "qcom,sm8650-rpmhpd");
		int sc8280xp = fdt_node_offset_by_compatible(pd.tree, -1,
							     "qcom,sc8280xp-rpmhpd");
		int nord = fdt_node_offset_by_compatible(pd.tree, -1,
							 "qcom,nord-rpmhpd");
		int gpu = fdt_path_offset(pd.tree, "/consumer-gpu");
		int mm = fdt_path_offset(pd.tree, "/consumer-mm");
		int nsp = fdt_path_offset(pd.tree, "/consumer-nsp");
		int gfx1 = fdt_path_offset(pd.tree, "/consumer-gfx1");
		int nsp3 = fdt_path_offset(pd.tree, "/consumer-nsp3");

		check(sm8750 >= 0 && sm8650 >= 0 && sc8280xp >= 0 && nord >= 0,
		      "parse the RPMh power-domain platform compatibles");
		check(!validate_power_domain_consumer(pd.tree, gpu, sm8750, 3) &&
		      !validate_power_domain_consumer(pd.tree, mm, sm8750, 6) &&
		      !validate_power_domain_consumer(pd.tree, nsp, sm8750, 19),
		      "resolve SM8750 domain indexes");
		check(!validate_power_domain_consumer(pd.tree, gfx1, nord, 24) &&
		      !validate_power_domain_consumer(pd.tree, nsp3, nord, 23),
		      "resolve the Nord GFX1 and NSP3 indexes");
		fixture_free(&pd);
	}
	return *failed ? EIO : 0;
#undef check
}

static int qcom_power_binding_selftest(void)
{
	unsigned passed = 0, failed = 0;
	int r;
#define check(c, w)                                                                                \
	do {                                                                                       \
		if (c)                                                                             \
			passed++;                                                                  \
		else {                                                                             \
			failed++;                                                                  \
			log_error("FAIL: %s", w);                                                  \
		}                                                                                  \
	} while (0)
	r = check_legacy_fixtures(&passed, &failed);
	if (!r)
		r = check_rpmh_fixtures(&passed, &failed);
	if (!r)
		r = check_regulator_fixtures(&passed, &failed);
	if (!r)
		r = check_rpmhpd_fixture(&passed, &failed);
	int malformed = malformed_tree();
	check(!malformed, "reject a missing cell count, bad phandle and orphan RPM node");
	if (malformed)
		log_error("malformed binding fixture returned %d", malformed);
	log_info("Qualcomm power binding self test: %u passed, %u failed", passed, failed);
	r = failed ? EIO : r;
#undef check
	return r;
}

REGISTER_DRIVER_SELFTEST(qcom_power_binding, "qcom-power-binding",
			 "Qualcomm RPM, RPMh and regulator DT corpus", qcom_power_binding_selftest,
			 SELFTEST_DEFAULT);
