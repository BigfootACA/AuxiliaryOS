// SPDX-License-Identifier: LGPL-3.0-or-later

#define TAG "qcom-pm-dt-test"
#include <defines.h>
#include <errno.h>
#include <kernel/core/driver.h>
#include <kernel/core/log.h>
#include <kernel/core/of.h>
#include <kernel/fs/filesystem.h>
#include <kernel/mm/memory.h>
#include <kernel/tests/selftest.h>
#include <libfdt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FIXTURE_DIR "/fixtures/qcom-pm"
#define MAX_EXPECTED 240

enum pm_class {
	PM_CPUFREQ_HW,
	PM_CPUFREQ_DT,
	PM_SCMI_PERF,
	PM_TSENS,
	PM_LLCC,
	PM_WATCHDOG,
	PM_SBSA_WATCHDOG,
	PM_RNG,
	PM_IDLE,
	PM_SAW,
	PM_CLASS_COUNT,
};

static const char *const pm_class_names[PM_CLASS_COUNT] = {
	"cpufreq-hw", "cpufreq-dt", "scmi-perf", "tsens", "llcc", "watchdog",
	"sbsa-watchdog", "rng", "idle", "saw",
};

struct pm_counts {
	unsigned int active[PM_CLASS_COUNT];
	unsigned int total[PM_CLASS_COUNT];
};

struct pm_expected {
	char family[32];
	char category[24];
	char state[16];
	unsigned int count;
};

static struct pm_expected expected_rows[MAX_EXPECTED];
static unsigned int passed, failed;

static bool check(bool good, const char *message)
{
	if (good)
		passed++;
	else {
		failed++;
		log_error("FAIL: %s", message);
	}
	return good;
}

static bool has_compatible(fdt tree, int node, const char *needle)
{
	const char *list = fdt_getprop(tree, node, "compatible", NULL);
	int length = fdt_stringlist_count(tree, node, "compatible");
	if (!list || length <= 0)
		return false;
	for (int i = 0; i < length; i++) {
		int size = 0;
		const char *value = fdt_stringlist_get(tree, node, "compatible", i, &size);
		if (value && size > 0 && strstr(value, needle))
			return true;
	}
	return false;
}

static bool node_active(fdt tree, int node)
{
	int at = node;
	while (at >= 0) {
		int length;
		const char *status = fdt_getprop(tree, at, "status", &length);
		if (status) {
			if (strcmp(status, "ok") && strcmp(status, "okay"))
				return false;
		}
		at = fdt_parent_offset(tree, at);
	}
	return true;
}

static bool node_named(fdt tree, int node, const char *name)
{
	const char *actual = fdt_get_name(tree, node, NULL);
	return actual && !strcmp(actual, name);
}

static enum pm_class classify(fdt tree, int node)
{
	if (node_named(tree, node, "protocol@13")) {
		int parent = fdt_parent_offset(tree, node);
		if (parent >= 0 && has_compatible(tree, parent, "arm,scmi"))
			return PM_SCMI_PERF;
	}
	if (has_compatible(tree, node, "tsens"))
		return PM_TSENS;
	if (has_compatible(tree, node, "llcc") && !has_compatible(tree, node, "bwmon"))
		return PM_LLCC;
	if (has_compatible(tree, node, "sbsa-gwdt"))
		return PM_SBSA_WATCHDOG;
	if (has_compatible(tree, node, "watchdog") || has_compatible(tree, node, "apss-wdt") ||
	    has_compatible(tree, node, "kpss-wdt") || has_compatible(tree, node, "qcom,wdt"))
		return PM_WATCHDOG;
	if (has_compatible(tree, node, "prng") || has_compatible(tree, node, "trng") ||
	    has_compatible(tree, node, "msm-rng"))
		return PM_RNG;
	if (has_compatible(tree, node, "idle-state"))
		return PM_IDLE;
	if (has_compatible(tree, node, "saw"))
		return PM_SAW;
	if (has_compatible(tree, node, "cpufreq"))
		return PM_CPUFREQ_HW;
	return PM_CLASS_COUNT;
}

static int check_reg(fdt tree, int node, const char *path)
{
	int parent = fdt_parent_offset(tree, node);
	int ac = parent >= 0 ? fdt_get_address_cells(tree, parent) : -1;
	int sc = parent >= 0 ? fdt_get_size_cells(tree, parent) : -1;
	int length = 0, index = 0;
	const void *reg;
	uint64_t base, size;
	if (ac < 0 || ac > 2 || sc < 0 || sc > 2)
		return EINVAL;
	int tuple = (ac + sc) * (int)sizeof(uint32_t);
	reg = fdt_getprop(tree, node, "reg", &length);
	if (!reg || length <= 0 || tuple <= 0 || length % tuple || !length) {
		log_error("invalid reg length at %s", path);
		return EINVAL;
	}
	while (index * tuple < length) {
		if (!fdt_get_reg(tree, node, index, &base, &size) || !size) {
			log_error("invalid reg tuple %d at %s", index, path);
			return EINVAL;
		}
		index++;
	}
	return 0;
}

static int check_phandles(fdt tree, int node, const char *name, const char *path)
{
	const fdt32_t *list;
	int length = 0, i, count;
	list = fdt_getprop(tree, node, name, &length);
	if (!list)
		return 0;
	if (length <= 0 || length % (int)sizeof(*list))
		return EINVAL;
	count = length / (int)sizeof(*list);
	for (i = 0; i < count; i++) {
		uint32_t phandle = fdt32_to_cpu(list[i]);
		int target = phandle ? fdt_node_offset_by_phandle(tree, phandle) : -1;
		if (target < 0 || !has_compatible(tree, target, "idle-state")) {
			log_error("invalid %s phandle at %s", name, path);
			return EINVAL;
		}
	}
	return 0;
}

static int validate_idle(fdt tree)
{
	int cpus = fdt_path_offset(tree, "/cpus"), cpu, states, state;
	if (cpus < 0)
		return EINVAL;
	fdt_for_each_subnode(cpu, tree, cpus) {
		char path[256];
		int r;
		if (!node_active(tree, cpu) || !has_compatible(tree, cpu, "arm,cortex"))
			continue;
		if (fdt_get_path(tree, cpu, path, sizeof(path)) < 0)
			strcpy(path, "/cpus/cpu");
		r = check_phandles(tree, cpu, "cpu-idle-states", path);
		if (r)
			return r;
	}
	states = fdt_path_offset(tree, "/cpus/idle-states");
	if (states < 0)
		states = fdt_path_offset(tree, "/cpus/domain-idle-states");
	if (states < 0)
		return 0;
	fdt_for_each_subnode(state, tree, states) {
		if (!has_compatible(tree, state, "idle-state"))
			continue;
		if (!fdt_getprop(tree, state, "entry-latency-us", NULL) ||
		    !fdt_getprop(tree, state, "exit-latency-us", NULL) ||
		    !fdt_getprop(tree, state, "min-residency-us", NULL)) {
			log_error("incomplete idle state at %s", fdt_get_name(tree, state, NULL));
			return EINVAL;
		}
	}
	return 0;
}

static int tsens_names(fdt tree, int node, const char *path)
{
	const char *names = fdt_getprop(tree, node, "reg-names", NULL);
	int length = 0, count = fdt_stringlist_count(tree, node, "reg-names");
	if (!names)
		return 0;
	if (count < 2) {
		log_error("too few tsens reg-names at %s", path);
		return EINVAL;
	}
	(void)length;
	return 0;
}

static int scan(fdt tree, const char *family, struct pm_counts *counts)
{
	int root = fdt_path_offset(tree, "/"), cpus = fdt_path_offset(tree, "/cpus");
	int node, depth = 0, cpu;
	bool legacy = false;
	if (fdt_check_header(tree) || fdt_totalsize(tree) > 4U * 1024U * 1024U || root < 0 ||
	    cpus < 0) {
		log_error("%s is not a valid FDT", family);
		return EINVAL;
	}
	fdt_for_each_subnode(cpu, tree, cpus) {
		uint32_t domain;
		if (!node_active(tree, cpu) || !fdt_getprop(tree, cpu, "reg", NULL))
			continue;
		if (fdt_getprop(tree, cpu, "operating-points-v2", NULL) &&
		    fdt_getprop_u32(tree, cpu, "qcom,freq-domain", 0, &domain) < 0)
			legacy = true;
	}
	if (legacy) {
		counts->active[PM_CPUFREQ_DT]++;
		counts->total[PM_CPUFREQ_DT]++;
	}
	for (node = fdt_next_node(tree, -1, &depth); node >= 0;
	     node = fdt_next_node(tree, node, &depth)) {
		enum pm_class cls = classify(tree, node);
		char path[256];
		int r = 0, parent, ac, sc, length = 0;
		if (cls >= PM_CLASS_COUNT)
			continue;
		counts->total[cls]++;
		if (!node_active(tree, node))
			continue;
		if (fdt_get_path(tree, node, path, sizeof(path)) < 0)
			snprintf(path, sizeof(path), "/%s", fdt_get_name(tree, node, NULL));
		switch (cls) {
		case PM_CPUFREQ_HW:
		case PM_WATCHDOG:
		case PM_RNG:
		case PM_SBSA_WATCHDOG:
			r = check_reg(tree, node, path);
			break;
		case PM_TSENS:
			r = check_reg(tree, node, path);
			if (!r)
				r = tsens_names(tree, node, path);
			break;
		case PM_LLCC:
			if (fdt_getprop(tree, node, "reg", NULL))
				r = check_reg(tree, node, path);
			else if (fdt_getprop(tree, node, "memory-region", NULL)) {
				const fdt32_t *phandle =
				    fdt_getprop(tree, node, "memory-region", &length);
				if (!phandle || length < 4 ||
				    fdt_node_offset_by_phandle(tree, fdt32_to_cpu(*phandle)) < 0)
					r = EINVAL;
			} else
				r = EINVAL;
			break;
		case PM_SCMI_PERF:
			parent = fdt_parent_offset(tree, node);
			ac = parent >= 0 ? fdt_get_address_cells(tree, parent) : -1;
			sc = parent >= 0 ? fdt_get_size_cells(tree, parent) : -1;
			if (ac < 0 || sc < 0 || !fdt_getprop(tree, node, "reg", NULL))
				r = EINVAL;
			break;
		case PM_IDLE:
			r = fdt_getprop(tree, node, "entry-latency-us", NULL) &&
				    fdt_getprop(tree, node, "exit-latency-us", NULL) &&
				    fdt_getprop(tree, node, "min-residency-us", NULL)
				? 0
				: EINVAL;
			break;
		default:
			break;
		}
		if (r) {
			log_error("%s: invalid %s node %s", family, pm_class_names[cls], path);
			return r;
		}
		counts->active[cls]++;
	}
	return validate_idle(tree);
}

static const driver *node_driver(fdt tree, int node)
{
	of_match *match = NULL;
	return driver_find_by_node(tree, node, &match);
}

static bool class_needs_driver(enum pm_class cls)
{
	return cls == PM_TSENS || cls == PM_LLCC || cls == PM_WATCHDOG || cls == PM_SBSA_WATCHDOG ||
	       cls == PM_RNG || cls == PM_SAW;
}

static int check_family(const char *family, const struct pm_expected *rows, unsigned int count)
{
	struct pm_counts counts = {0};
	char path[160];
	file *handle = NULL;
	void *data = NULL;
	size_t size = 0;
	fdt tree;
	unsigned int found = 0;
	int r;
	snprintf(path, sizeof(path), FIXTURE_DIR "/%s.dtb", family);
	r = file_open(NULL, &handle, path, FILE_READ);
	if (r) {
		log_error("missing fixture %s: %s", path, strerror(r));
		return r;
	}
	r = file_read_all(handle, &data, &size);
	file_unref(handle);
	if (r)
		return r;
	if (size < sizeof(struct fdt_header) || fdt_check_header(data) ||
	    fdt_totalsize(data) > size) {
		mm_mem_free(data);
		return EINVAL;
	}
	tree = data;
	r = scan(tree, family, &counts);
	if (r) {
		mm_mem_free(data);
		return r;
	}
	for (unsigned int i = 0; i < count; i++) {
		const struct pm_expected *row = &rows[i];
		enum pm_class cls = PM_CLASS_COUNT;
		unsigned int actual;
		bool good = true;
		for (unsigned int c = 0; c < PM_CLASS_COUNT; c++)
			if (!strcmp(row->category, pm_class_names[c])) {
				cls = c;
				break;
			}
		if (cls == PM_CLASS_COUNT) {
			check(false, "unknown fixture category");
			found++;
			continue;
		}
		if (!strcmp(row->state, "absent")) {
			actual = counts.active[cls];
			good = counts.total[cls] == row->count && actual == 0;
		} else if (!strcmp(row->state, "firmware")) {
			actual = counts.total[cls];
			good = actual == row->count && counts.active[cls] == 0;
		} else {
			actual = counts.active[cls];
			good = actual == row->count && actual > 0;
		}
		if (!strcmp(row->state, "present") && class_needs_driver(cls)) {
			int node, depth = 0;
			for (node = fdt_next_node(tree, -1, &depth); node >= 0;
			     node = fdt_next_node(tree, node, &depth)) {
				if (classify(tree, node) == (int)cls && node_active(tree, node) &&
				    !node_driver(tree, node)) {
					log_error("%s: %s has no matching driver", family,
						  row->category);
					good = false;
				}
			}
		}
		if (!good) {
			log_error("FAIL: %s %s expected %s %u, active %u total %u", family,
				  row->category, row->state, row->count, counts.active[cls],
				  counts.total[cls]);
			failed++;
		} else {
			log_info("%s %s: %s %u", family, row->category, row->state, row->count);
			passed++;
		}
		found++;
	}
	check(found == PM_CLASS_COUNT, "each family reports its complete PM inventory");
	mm_mem_free(data);
	return found == PM_CLASS_COUNT ? 0 : EINVAL;
}

static int check_inventory(void)
{
	file *handle = NULL;
	void *data = NULL;
	size_t size = 0;
	char *save = NULL, *line;
	unsigned int count = 0;
	int r;
	r = file_open(NULL, &handle, FIXTURE_DIR "/expected.tsv", FILE_READ);
	if (r == ENOENT)
		return ENODEV;
	if (r)
		return r;
	r = file_read_all(handle, &data, &size);
	file_unref(handle);
	if (r)
		return r;
	for (line = strtok_r(data, "\n", &save); line && count < MAX_EXPECTED;
	     line = strtok_r(NULL, "\n", &save)) {
		if (line[0] == '#' || !line[0])
			continue;
		struct pm_expected *row = &expected_rows[count];
		char *filtered[4] = {0}, *save_field = NULL, *field;
		unsigned int fields = 0;
		for (field = strtok_r(line, " \t\r", &save_field); field && fields < 4;
		     field = strtok_r(NULL, " \t\r", &save_field))
			filtered[fields++] = field;
		if (fields != 4) {
			log_error("bad expected row: %s", line);
			mm_mem_free(data);
			return EINVAL;
		}
		snprintf(row->family, sizeof(row->family), "%s", filtered[0]);
		snprintf(row->category, sizeof(row->category), "%s", filtered[1]);
		snprintf(row->state, sizeof(row->state), "%s", filtered[2]);
		char *end = NULL;
		unsigned int long value = strtoul(filtered[3], &end, 10);
		if (!end || *end) {
			log_error("bad expected count");
			mm_mem_free(data);
			return EINVAL;
		}
		row->count = (unsigned int)value;
		count++;
	}
	if (!count) {
		mm_mem_free(data);
		return EINVAL;
	}
	for (unsigned int i = 0; i < count; i++) {
		unsigned int same = 0, start = i;
		while (start > 0 &&
		       !strcmp(expected_rows[start - 1].family, expected_rows[i].family))
			start--;
		while (i + same < count &&
		       !strcmp(expected_rows[i + same].family, expected_rows[i].family))
			same++;
		if (start != i)
			continue;
		r = check_family(expected_rows[i].family, &expected_rows[start], same);
		if (r)
			break;
	}
	mm_mem_free(data);
	return r;
}

static int add_node(fdt tree, int parent, const char *name)
{
	int node = fdt_add_subnode(tree, parent, name);
	return node < 0 ? node : node;
}

static int synthetic_tests(void)
{
	static uint8_t blob[16384];
	static const char compat[] = "qcom,kpss-wdt";
	struct pm_counts counts = {0};
	int root, cpus, cpu, states, state, soc, wdt, llcc, r;
	if (fdt_create_empty_tree(blob, sizeof(blob))) {
		log_error("synthetic: cannot create empty tree");
		return EINVAL;
	}
	root = fdt_path_offset(blob, "/");
	cpus = add_node(blob, root, "cpus");
	if (cpus < 0 || fdt_setprop_u32(blob, cpus, "#address-cells", 1) ||
	    fdt_setprop_u32(blob, cpus, "#size-cells", 0)) {
		log_error("synthetic: cannot describe cpus");
		return EINVAL;
	}
	states = add_node(blob, cpus, "idle-states");
	state = states < 0 ? -1 : add_node(blob, states, "state0");
	if (states < 0 || state < 0) {
		log_error("synthetic: cannot add idle nodes");
		return EINVAL;
	}
	if (fdt_setprop_string(blob, state, "compatible", "arm,idle-state") ||
	    fdt_setprop_u32(blob, state, "entry-latency-us", 10) ||
	    fdt_setprop_u32(blob, state, "exit-latency-us", 10) ||
	    fdt_setprop_u32(blob, state, "min-residency-us", 100) ||
	    fdt_setprop_u32(blob, state, "phandle", 1)) {
		log_error("synthetic: cannot fill idle tree");
		return EINVAL;
	}
	cpu = add_node(blob, cpus, "cpu@0");
	if (cpu < 0 || fdt_setprop_string(blob, cpu, "compatible", "arm,cortex-a53") ||
	    fdt_setprop_u32(blob, cpu, "reg", 0) ||
	    fdt_setprop_u32(blob, cpu, "cpu-idle-states", 0xdead)) {
		log_error("synthetic: cannot describe CPU");
		return EINVAL;
	}
	check(validate_idle(blob) == EINVAL, "reject an unresolved CPU idle phandle");
	if (fdt_setprop_u32(blob, cpu, "cpu-idle-states", 1)) {
		log_error("synthetic: cannot resolve idle phandle");
		return EINVAL;
	}
	check(validate_idle(blob) == 0, "accept a resolved CPU idle phandle");
	soc = add_node(blob, root, "soc");
	if (soc < 0 || fdt_setprop_u32(blob, soc, "#address-cells", 1) ||
	    fdt_setprop_u32(blob, soc, "#size-cells", 1)) {
		log_error("synthetic: cannot add soc");
		return EINVAL;
	}
	wdt = add_node(blob, soc, "watchdog@0");
	if (wdt < 0 || fdt_setprop_string(blob, wdt, "compatible", compat) ||
	    fdt_setprop_u32(blob, wdt, "reg", 0)) {
		log_error("synthetic: cannot add watchdog");
		return EINVAL;
	}
	check(check_reg(blob, wdt, "/soc/watchdog@0") == EINVAL, "reject a short reg property");
	r = check_reg(blob, wdt, "/soc/watchdog@0");
	if (r != EINVAL)
		return EINVAL;
	uint32_t valid_reg[2] = {0, 0x1000};
	if (fdt_setprop(blob, wdt, "reg", valid_reg, sizeof(valid_reg)))
		return EINVAL;
	check(check_reg(blob, wdt, "/soc/watchdog@0") == 0, "accept a complete reg tuple");
	llcc = add_node(blob, soc, "llcc@0");
	if (llcc < 0 || fdt_setprop_string(blob, llcc, "compatible", "qcom,test-llcc") ||
	    fdt_setprop_string(blob, llcc, "status", "disabled") ||
	    fdt_setprop_u32(blob, llcc, "reg", 0)) {
		log_error("synthetic: cannot add disabled LLCC");
		return EINVAL;
	}
	r = scan(blob, "synthetic", &counts);
	check(!r && counts.total[PM_LLCC] == 1 && counts.active[PM_LLCC] == 0,
	      "keep disabled PM nodes out of the active inventory");
	uint32_t zero[2] = {0, 0};
	if (fdt_setprop(blob, wdt, "reg", zero, sizeof(zero)))
		return EINVAL;
	check(check_reg(blob, wdt, "/soc/watchdog@0") == EINVAL, "reject a zero-sized reg");
	return 0;
}

static int qcom_pm_dt_test(void)
{
	int r;
	passed = failed = 0;
	memzero(expected_rows, sizeof(expected_rows));
	r = synthetic_tests();
	if (r)
		return r;
	r = check_inventory();
	if (r)
		return r;
	log_info("qcom PM DT fixtures: %u passed, %u failed", passed, failed);
	return failed ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(qcom_pm_dt, "qcom-pm-dt", "Qualcomm PM device tree inventory",
			 qcom_pm_dt_test, SELFTEST_ALLOW_ENODEV);
