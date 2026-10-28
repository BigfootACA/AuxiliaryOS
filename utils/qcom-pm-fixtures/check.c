// SPDX-License-Identifier: LGPL-3.0-or-later

#include <errno.h>
#include <libfdt.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define MAX_EXPECTED 256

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

static const char *const class_names[PM_CLASS_COUNT] = {
	"cpufreq-hw", "cpufreq-dt", "scmi-perf", "tsens", "llcc", "watchdog",
	"sbsa-watchdog", "rng", "idle", "saw",
};

struct counts {
	unsigned int active[PM_CLASS_COUNT];
	unsigned int total[PM_CLASS_COUNT];
};

struct expected {
	char family[32];
	char category[24];
	char state[16];
	unsigned int count;
};

static bool has_compatible(const void *tree, int node, const char *needle)
{
	const char *list;
	int len, at = 0;

	list = fdt_getprop(tree, node, "compatible", &len);
	if (!list || len <= 0)
		return false;
	while (at < len) {
		const char *compatible = list + at;
		int size = strlen(compatible);

		if (size <= 0 || at + size >= len)
			return false;
		if (strstr(compatible, needle))
			return true;
		at += size + 1;
	}
	return false;
}

static int node_name_is(const void *tree, int node, const char *name)
{
	const char *actual = fdt_get_name(tree, node, NULL);

	return actual && !strcmp(actual, name);
}

static bool node_is_active(const void *tree, int node)
{
	const char *status;
	int at = node;

	while (at >= 0) {
		int length;

		status = fdt_getprop(tree, at, "status", &length);
		if (status && strcmp(status, "ok") && strcmp(status, "okay"))
			return false;
		at = fdt_parent_offset(tree, at);
	}
	return true;
}

static bool get_reg(const void *tree, int node, int index, uint64_t *base, uint64_t *size)
{
	const fdt32_t *reg;
	int parent, address_cells, size_cells, tuple, length;

	parent = fdt_parent_offset(tree, node);
	if (parent < 0)
		return false;
	address_cells = fdt_address_cells(tree, parent);
	size_cells = fdt_size_cells(tree, parent);
	if (address_cells < 0 || address_cells > 2 || size_cells < 0 || size_cells > 2)
		return false;
	tuple = (address_cells + size_cells) * (int)sizeof(uint32_t);
	reg = fdt_getprop(tree, node, "reg", &length);
	if (!reg || tuple <= 0 || length % tuple || index * tuple >= length)
		return false;
	reg += index * tuple / (int)sizeof(*reg);
	if (address_cells == 0)
		*base = 0;
	else if (address_cells == 1)
		*base = fdt32_to_cpu(reg[0]);
	else {
		*base = (uint64_t)fdt32_to_cpu(reg[0]) << 32;
		*base |= fdt32_to_cpu(reg[1]);
	}
	reg += address_cells;
	if (size_cells == 0)
		*size = 0;
	else if (size_cells == 1)
		*size = fdt32_to_cpu(reg[0]);
	else {
		*size = (uint64_t)fdt32_to_cpu(reg[0]) << 32;
		*size |= fdt32_to_cpu(reg[1]);
	}
	return true;
}

static int get_u32(const void *tree, int node, const char *name, int index, uint32_t *value)
{
	const fdt32_t *property;
	int length;

	property = fdt_getprop(tree, node, name, &length);
	if (!property || length < (index + 1) * (int)sizeof(*property))
		return -ENOENT;
	*value = fdt32_to_cpu(property[index]);
	return 0;
}

static enum pm_class classify_node(const void *tree, int node)
{
	int parent;

	if (node_name_is(tree, node, "protocol@13")) {
		parent = fdt_parent_offset(tree, node);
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

static int check_reg(const void *tree, int node, const char *path)
{
	int parent, address_cells, size_cells, tuple, length, index = 0;
	const void *reg;
	uint64_t base, size;

	parent = fdt_parent_offset(tree, node);
	if (parent < 0)
		return -EINVAL;
	address_cells = fdt_address_cells(tree, parent);
	size_cells = fdt_size_cells(tree, parent);
	if (address_cells < 0 || address_cells > 2 || size_cells < 0 || size_cells > 2)
		return -EINVAL;
	tuple = (address_cells + size_cells) * (int)sizeof(uint32_t);
	reg = fdt_getprop(tree, node, "reg", &length);
	if (!reg || length <= 0 || tuple <= 0 || length % tuple) {
		fprintf(stderr, "invalid reg at %s\n", path);
		return -EINVAL;
	}
	while (index * tuple < length) {
		if (!get_reg(tree, node, index, &base, &size) || !size) {
			fprintf(stderr, "invalid reg tuple %d at %s\n", index, path);
			return -EINVAL;
		}
		index++;
	}
	return 0;
}

static int check_phandle_list(const void *tree, int node, const char *name, const char *path,
			      const char *expected_compatible)
{
	const fdt32_t *list;
	int length, count, index;

	list = fdt_getprop(tree, node, name, &length);
	if (!list)
		return 0;
	if (length <= 0 || length % (int)sizeof(*list)) {
		fprintf(stderr, "invalid %s at %s\n", name, path);
		return -EINVAL;
	}
	count = length / (int)sizeof(*list);
	for (index = 0; index < count; index++) {
		uint32_t phandle = fdt32_to_cpu(list[index]);
		int target;

		target = phandle ? fdt_node_offset_by_phandle(tree, phandle) : -1;
		if (target < 0) {
			fprintf(stderr, "unresolved %s phandle %#x at %s\n", name, phandle, path);
			return -EINVAL;
		}
		if (expected_compatible && !has_compatible(tree, target, expected_compatible)) {
			fprintf(stderr, "%s phandle %#x is not an idle state at %s\n", name,
				phandle, path);
			return -EINVAL;
		}
	}
	return 0;
}

static int validate_idle_states(const void *tree)
{
	int cpus, cpu, states, state, depth = 0, r, found = 0;

	cpus = fdt_path_offset(tree, "/cpus");
	if (cpus < 0)
		return -EINVAL;
	fdt_for_each_subnode(cpu, tree, cpus) {
		char path[256];
		const char *name = fdt_get_name(tree, cpu, NULL);

		if (!node_is_active(tree, cpu))
			continue;
		if (!has_compatible(tree, cpu, "arm,cortex") &&
		    !has_compatible(tree, cpu, "arm,armv8"))
			continue;
		if (fdt_get_path(tree, cpu, path, sizeof(path)) < 0)
			snprintf(path, sizeof(path), "/cpus/%s", name ?: "?");
		r = check_phandle_list(tree, cpu, "cpu-idle-states", path, "idle-state");
		if (r < 0)
			return r;
	}
	states = fdt_path_offset(tree, "/cpus/idle-states");
	if (states < 0)
		states = fdt_path_offset(tree, "/cpus/domain-idle-states");
	if (states >= 0) {
		fdt_for_each_subnode(state, tree, states) {
			(void)depth;
			if (has_compatible(tree, state, "idle-state"))
				found++;
		}
	}
	return found ? 0 : 0;
}

static int validate_tsens_names(const void *tree, int node, const char *path)
{
	const char *names;
	int length, count = 0, at = 0;

	names = fdt_getprop(tree, node, "reg-names", &length);
	if (!names)
		return 0;
	while (at < length) {
		int size = strlen(names + at);

		if (size <= 0 || at + size >= length) {
			fprintf(stderr, "invalid reg-names at %s\n", path);
			return -EINVAL;
		}
		count++;
		at += size + 1;
	}
	if (count < 2) {
		fprintf(stderr, "too few tsens reg-names at %s\n", path);
		return -EINVAL;
	}
	return 0;
}

static int scan_tree(const void *tree, const char *family, struct counts *counts)
{
	int root, node, cpus, cpu, depth = 0;
	bool legacy_cpufreq = false, saw_any = false;

	if (fdt_check_header(tree) || fdt_totalsize(tree) > 4 * 1024 * 1024) {
		fprintf(stderr, "invalid FDT header for %s\n", family);
		return -EINVAL;
	}
	root = fdt_path_offset(tree, "/");
	cpus = fdt_path_offset(tree, "/cpus");
	if (root < 0 || cpus < 0) {
		fprintf(stderr, "%s has no root or cpus node\n", family);
		return -EINVAL;
	}
	fdt_for_each_subnode(cpu, tree, cpus) {
		uint32_t domain;

		if (!node_is_active(tree, cpu) || !fdt_getprop(tree, cpu, "reg", NULL))
			continue;
		if (fdt_getprop(tree, cpu, "operating-points-v2", NULL) &&
		    get_u32(tree, cpu, "qcom,freq-domain", 0, &domain) < 0)
			legacy_cpufreq = true;
	}
	if (legacy_cpufreq) {
		counts->active[PM_CPUFREQ_DT]++;
		counts->total[PM_CPUFREQ_DT]++;
	}
	for (node = fdt_next_node(tree, -1, &depth); node >= 0;
	     node = fdt_next_node(tree, node, &depth)) {
		enum pm_class cls = classify_node(tree, node);
		char path[256];
		bool active;
		int r;

		if (cls >= PM_CLASS_COUNT)
			continue;
		if (cls == PM_SAW)
			saw_any = true;
		counts->total[cls]++;
		active = node_is_active(tree, node);
		if (!active)
			continue;
		if (fdt_get_path(tree, node, path, sizeof(path)) < 0)
			snprintf(path, sizeof(path), "/%s", fdt_get_name(tree, node, NULL));
		switch (cls) {
		case PM_CPUFREQ_HW:
		case PM_WATCHDOG:
		case PM_RNG:
			r = check_reg(tree, node, path);
			break;
		case PM_TSENS:
			r = check_reg(tree, node, path);
			if (!r)
				r = validate_tsens_names(tree, node, path);
			break;
		case PM_LLCC:
			if (fdt_getprop(tree, node, "reg", NULL))
				r = check_reg(tree, node, path);
			else if (fdt_getprop(tree, node, "memory-region", NULL))
				r = check_phandle_list(tree, node, "memory-region", path, NULL);
			else
				r = -EINVAL;
			break;
		case PM_SBSA_WATCHDOG:
			r = check_reg(tree, node, path);
			break;
		case PM_SCMI_PERF: {
			int length;

			r = fdt_getprop(tree, node, "reg", &length) && length >= 4 ? 0 : -EINVAL;
		}
			if (r)
				fprintf(stderr, "invalid SCMI perf protocol at %s\n", path);
			break;
		case PM_IDLE:
			r = fdt_getprop(tree, node, "entry-latency-us", NULL) &&
				    fdt_getprop(tree, node, "exit-latency-us", NULL) &&
				    fdt_getprop(tree, node, "min-residency-us", NULL)
				? 0
				: -EINVAL;
			if (r)
				fprintf(stderr, "incomplete idle state at %s\n", path);
			break;
		default:
			r = 0;
			break;
		}
		if (r < 0)
			return r;
		counts->active[cls]++;
	}
	if (saw_any && !counts->active[PM_SAW])
		(void)validate_idle_states(tree);
	return validate_idle_states(tree);
}

static int read_file(const char *path, void **data, size_t *size)
{
	FILE *file;
	long length;

	file = fopen(path, "rb");
	if (!file)
		return -errno;
	if (fseek(file, 0, SEEK_END)) {
		fclose(file);
		return -EIO;
	}
	length = ftell(file);
	if (length < 0 || fseek(file, 0, SEEK_SET)) {
		fclose(file);
		return -EIO;
	}
	*data = malloc((size_t)length);
	if (!*data) {
		fclose(file);
		return -ENOMEM;
	}
	if (fread(*data, 1, (size_t)length, file) != (size_t)length) {
		free(*data);
		fclose(file);
		return -EIO;
	}
	fclose(file);
	*size = (size_t)length;
	return 0;
}

static int load_expected(const char *path, struct expected **rows, size_t *count)
{
	char line[256];
	FILE *file;
	size_t used = 0, capacity = 32;

	*rows = calloc(capacity, sizeof(**rows));
	if (!*rows)
		return -ENOMEM;
	file = fopen(path, "r");
	if (!file) {
		free(*rows);
		return -errno;
	}
	while (fgets(line, sizeof(line), file)) {
		struct expected *row;

		if (line[0] == '#' || line[0] == '\n')
			continue;
		if (used == capacity) {
			struct expected *next;

			capacity *= 2;
			next = realloc(*rows, capacity * sizeof(**rows));
			if (!next) {
				free(*rows);
				fclose(file);
				return -ENOMEM;
			}
			*rows = next;
		}
		row = &(*rows)[used];
		if (sscanf(line, "%31s %23s %15s %u", row->family, row->category, row->state,
			   &row->count) != 4) {
			fprintf(stderr, "bad expected row: %s", line);
			free(*rows);
			fclose(file);
			return -EINVAL;
		}
		for (unsigned int i = 0; i < ARRAY_SIZE(class_names); i++)
			if (!strcmp(row->category, class_names[i]))
				goto known;
		fprintf(stderr, "unknown expected category %s\n", row->category);
		free(*rows);
		fclose(file);
		return -EINVAL;
known:
		if (strcmp(row->state, "present") && strcmp(row->state, "absent") &&
		    strcmp(row->state, "firmware") && strcmp(row->state, "unsupported")) {
			fprintf(stderr, "unknown expected state %s\n", row->state);
			free(*rows);
			fclose(file);
			return -EINVAL;
		}
		used++;
	}
	fclose(file);
	*count = used;
	return 0;
}

static int expected_index(const char *category)
{
	for (unsigned int i = 0; i < ARRAY_SIZE(class_names); i++)
		if (!strcmp(category, class_names[i]))
			return (int)i;
	return -1;
}

static int cmd_inventory(const char *family, const char *path, bool header)
{
	struct counts counts = {0};
	void *tree;
	size_t size;
	int r;

	r = read_file(path, &tree, &size);
	if (r) {
		fprintf(stderr, "cannot read %s: %s\n", path, strerror(-r));
		return 1;
	}
	r = scan_tree(tree, family, &counts);
	if (r) {
		free(tree);
		return 1;
	}
	if (header)
		puts("# family category state count");
	for (unsigned int i = 0; i < PM_CLASS_COUNT; i++) {
		const char *state = "absent";
		unsigned int count = counts.total[i];

		if (counts.active[i]) {
			state = "present";
			count = counts.active[i];
		} else if (counts.total[i])
			state = "firmware";
		printf("%s %s %s %u\n", family, class_names[i], state, count);
	}
	free(tree);
	return 0;
}

static int cmd_check(const char *expected_path, const char *family, const char *path)
{
	struct expected *rows = NULL;
	struct counts counts = {0};
	size_t row_count = 0, found = 0;
	void *tree;
	size_t size;
	int r, failures = 0;

	r = load_expected(expected_path, &rows, &row_count);
	if (r < 0) {
		fprintf(stderr, "cannot load %s: %s\n", expected_path, strerror(-r));
		return 1;
	}
	r = read_file(path, &tree, &size);
	if (r < 0) {
		fprintf(stderr, "cannot read %s: %s\n", path, strerror(-r));
		free(rows);
		return 1;
	}
	r = scan_tree(tree, family, &counts);
	if (r < 0) {
		free(tree);
		free(rows);
		return 1;
	}
	for (size_t i = 0; i < row_count; i++) {
		struct expected *row = &rows[i];
		unsigned int actual;
		int category;
		bool good;

		if (strcmp(row->family, family))
			continue;
		category = expected_index(row->category);
		if (!strcmp(row->state, "firmware"))
			actual = counts.total[category];
		else
			actual = counts.active[category];
		if (!strcmp(row->state, "absent"))
			good = counts.total[category] == row->count && counts.active[category] == 0;
		else if (!strcmp(row->state, "firmware"))
			good = actual == row->count && actual > 0 && counts.active[category] == 0;
		else
			good = actual == row->count && actual > 0;
		printf("%s %s: %s (%u)\n", family, row->category, good ? "matched" : "MISMATCH",
		       actual);
		if (!good)
			failures++;
		found++;
	}
	if (found != PM_CLASS_COUNT) {
		fprintf(stderr, "%s has %zu expected rows, want %zu\n", family, found,
			(size_t)PM_CLASS_COUNT);
		failures++;
	}
	free(tree);
	free(rows);
	return failures ? 1 : 0;
}

static void usage(const char *program)
{
	fprintf(stderr,
		"usage: %s --inventory FAMILY DTB\n"
		"       %s --check EXPECTED FAMILY DTB\n",
		program, program);
}

int main(int argc, char **argv)
{
	if (argc == 4 && !strcmp(argv[1], "--inventory"))
		return cmd_inventory(argv[2], argv[3], true);
	if (argc == 5 && !strcmp(argv[1], "--check"))
		return cmd_check(argv[2], argv[3], argv[4]);
	usage(argv[0]);
	return 2;
}
