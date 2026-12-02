// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "boot-trace"
#include <defines.h>
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <limits.h>
#include <libfdt.h>
#include <kernel/core/boot-trace.h>
#include <kernel/core/cmdline.h>
#include <kernel/core/kernel.h>
#include <kernel/core/log.h>
#include <kernel/core/of.h>
#include <platform.h>
#include <reference/current_el.h>
#include <reference/sctlr.h>
#include <reference/id_aa64mmfr0.h>

enum boot_trace_kind {
	BOOT_TRACE_DISABLED,
	BOOT_TRACE_PL011,
	BOOT_TRACE_GENI,
};

struct boot_trace_state {
	uint64_t kind;
	uintptr_t physical;
	size_t size;
};

/* Only integer configuration survives the loader and both relocations. */
struct boot_trace_state boot_trace_config cdecl_attr(section(".setup.data")) = {0};

static const struct {
	const char *compatible;
	enum boot_trace_kind kind;
	size_t minimum_size;
} boot_trace_matches[] = {
	{"arm,pl011", BOOT_TRACE_PL011, 0x1c},
	{"arm,sbsa-uart", BOOT_TRACE_PL011, 0x1c},
	{"qcom,geni-debug-uart", BOOT_TRACE_GENI, 0x704},
	{"qcom,msm-geni-console", BOOT_TRACE_GENI, 0x704},
	{"qcom,geni-uart", BOOT_TRACE_GENI, 0x704},
	{"qcom,msm-geni-serial-hs", BOOT_TRACE_GENI, 0x704},
	{"qcom,sa8255p-geni-debug-uart", BOOT_TRACE_GENI, 0x704},
	{"qcom,sa8255p-geni-uart", BOOT_TRACE_GENI, 0x704},
};

static inline struct boot_trace_state *boot_trace_state(void)
{
	struct boot_trace_state *state;
	/* The GOT still contains physical addresses during the virtual jump. */
	asm volatile("adrp %0, boot_trace_config\n\t"
		     "add %0, %0, :lo12:boot_trace_config"
		     : "=r"(state));
	return state;
}

bool boot_trace_get_range(uintptr_t *base, size_t *size)
{
	struct boot_trace_state *state = boot_trace_state();
	uintptr_t start;

	if (!state->kind || !base || !size)
		return false;
	start = round_down(state->physical, PAGE_SIZE);
	*base = start;
	*size = round_up(state->physical - start + state->size, PAGE_SIZE);
	return true;
}

static bool boot_trace_write(const char *data, size_t length)
{
	struct boot_trace_state *state = boot_trace_state();
	uintptr_t base, pc;
	bool written;

	if (!state->kind)
		return false;
	asm volatile("adr %0, ." : "=r"(pc));
	base = state->physical;
	if (pc >= VIRT_KERNEL_START)
		base += VIRT_MEMORY_START;
	for (size_t i = 0; i < length; i++) {
		switch (state->kind) {
		case BOOT_TRACE_PL011:
			written = boot_trace_pl011_putc(base, data[i]);
			break;
		case BOOT_TRACE_GENI:
			written = boot_trace_geni_putc(base, data[i]);
			break;
		default:
			return false;
		}
		if (!written)
			return false;
	}
	return true;
}

void boot_trace_dump_log(void)
{
	char buffer[512];
	uint64_t cursor = 0;
	size_t length;
	int saved;

	if (!boot_trace_state()->kind || !kernel_running)
		return;
	saved = errno;
	for (unsigned int record = 0; record < 128; record++) {
		if (log_read(&cursor, buffer, sizeof(buffer), &length))
			break;
		if (!boot_trace_write(buffer, length))
			break;
	}
	errno = saved;
}

void boot_trace_init(void *tree)
{
	char path[512], option[16], *settings;
	const char *source;
	struct boot_trace_state *state = boot_trace_state();
	uint64_t base, size;
	int chosen, node;
	of_node selected = {.fdt = &tree};

	state->kind = BOOT_TRACE_DISABLED;
	state->physical = 0;
	state->size = 0;
	if (cmdline_lookup("boot_trace") < 0)
		return;
	if (cmdline_get_value(option, sizeof(option), "boot_trace") && string_is_false(option))
		return;
	if (!tree || fdt_check_header(tree))
		return;
	if (!cmdline_get_value(path, sizeof(path), "bootserial") || !path[0]) {
		chosen = fdt_path_offset(tree, "/chosen");
		source = chosen < 0 ? NULL : fdt_getprop(tree, chosen, "stdout-path", NULL);
		if (!source) {
			log_warn("no bootserial or stdout-path for trace");
			return;
		}
		strlcpy(path, source, sizeof(path));
	}
	settings = strchr(path, ':');
	if (settings)
		*settings = 0;
	source = path[0] == '/' ? path : fdt_get_alias(tree, path);
	node = source ? fdt_path_offset(tree, source) : -1;
	if (node < 0 || !fdt_is_enabled(tree, node)) {
		log_warn("trace UART %s is unavailable", path);
		return;
	}
	selected.node = node;
	if (of_address_to_resource(&selected, 0, &base, &size)) {
		log_warn("cannot translate trace UART %s", path);
		return;
	}
	for (unsigned int i = 0; i < ARRAY_SIZE(boot_trace_matches); i++) {
		if (fdt_node_check_compatible(tree, node, boot_trace_matches[i].compatible))
			continue;
		if (size < boot_trace_matches[i].minimum_size || size > SIZE_64KB ||
		    base >= VIRT_MEMORY_SIZE || size > VIRT_MEMORY_SIZE - base) {
			log_warn("invalid trace UART range");
			return;
		}
		state->physical = base;
		state->size = size;
		state->kind = boot_trace_matches[i].kind;
		log_debug("UART %s (%s) at 0x%" FMT_H64 " size 0x%" FMT_H64, path,
			 boot_trace_matches[i].compatible, base, size);
		log_debug("EL=%" FMT_HN " DAIF=%" FMT_HN " SCTLR=%" FMT_H64 " MMFR0=%" FMT_H64,
			 arm_read_current_el().value, arm_read_daif(), arm_read_sctlr().value,
			 arm_read_id_aa64mmfr0_el1().value);
		return;
	}
	log_warn("unsupported trace UART %s", path);
}
