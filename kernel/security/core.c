/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>
#include <kernel/core/kernel.h>
#include <kernel/mm/memory.h>
#include <kernel/mm/cache.h>
#include <kernel/security/security.h>
#ifdef CONFIG_FULL_SELFTEST
#include <kernel/task/task.h>
const struct task *security_test_blob_fail_task;
enum security_blob_kind security_test_blob_fail_kind;
#endif

#define SECURITY_RO __attribute__((section(".data.security_ro")))
struct security_hook_heads security_hook_table SECURITY_RO;
const struct security_hook_heads *const security_hooks = &security_hook_table;
static const struct security_module *modules[SECURITY_MAX_MODULES] SECURITY_RO;
static size_t offsets[SECURITY_MAX_MODULES][SECURITY_BLOB_COUNT] SECURITY_RO;
static size_t blob_sizes[SECURITY_BLOB_COUNT] SECURITY_RO;
static size_t module_count SECURITY_RO;
static bool initialized;

struct security_branch {
	void *site;
	void *target;
	const unsigned *count;
};

static void security_patch_branches(void)
{
	FOREACH_INITDATA(INITDATA_SECURITY_BRANCH, item) {
		const struct security_branch *branch = item.data->value;
		if (!*branch->count) continue;
		intptr_t delta = (char *)branch->target - (char *)branch->site;
#if defined(__x86_64__)
		int32_t displacement = delta - 5;
		PANIC_IF((intptr_t)displacement != delta - 5, "security jump out of range");
		memcpy((char *)branch->site + 1, &displacement, sizeof(displacement));
		*(uint8_t *)branch->site = 0xe9;
#elif defined(__aarch64__)
		PANIC_IF((delta & 3) || delta < -(1L << 27) || delta >= (1L << 27),
			"security jump out of range");
		*(uint32_t *)branch->site = 0x14000000 | ((delta >> 2) & 0x3ffffff);
#elif defined(__arm__)
		delta -= 8;
		PANIC_IF((delta & 3) || delta < -(1L << 25) || delta >= (1L << 25),
			"security jump out of range");
		*(uint32_t *)branch->site = 0xea000000 | ((delta >> 2) & 0xffffff);
#elif defined(__riscv)
		PANIC_IF((delta & 1) || delta < -(1L << 20) || delta >= (1L << 20),
			"security jump out of range");
		uint32_t immediate = (uint32_t)delta;
		*(uint32_t *)branch->site = 0x6f | ((immediate & 0x100000) << 11) |
			((immediate & 0x7fe) << 20) | ((immediate & 0x800) << 9) |
			(immediate & 0xff000);
#endif
		cache_inv_ins(branch->site, 5);
	}
}

void security_init(void)
{
	if (initialized) return;
#ifdef __x86_64__
	/* Bootstrap already protects text and rodata; no other CPU is running. */
	uintptr_t cr0;
	__asm__ volatile("mov %%cr0, %0" : "=r"(cr0));
	uintptr_t writable_cr0 = cr0 & ~((uintptr_t)1 << 16);
	__asm__ volatile("mov %0, %%cr0" : : "r"(writable_cr0) : "memory");
#endif
	FOREACH_INITDATA(INITDATA_SECURITY_MODULE, item) {
		const struct security_module *module = item.data->value;
		PANIC_IF(!module || !module->ops || !module->name || !module->ops->id,
			"invalid security module");
		if (module->ops->enabled && !module->ops->enabled()) continue;
		PANIC_IF(module_count == SECURITY_MAX_MODULES, "too many security modules");
		for (size_t i = 0; i < module_count; i++)
			PANIC_IF(modules[i]->ops->id == module->ops->id ||
				!strcmp(modules[i]->name, module->name), "duplicate security module");
		size_t pos = module_count++;
		while (pos && (modules[pos - 1]->order > module->order ||
			(modules[pos - 1]->order == module->order &&
			 strcmp(modules[pos - 1]->name, module->name) > 0))) {
			modules[pos] = modules[pos - 1];
			pos--;
		}
		modules[pos] = module;
	}
	for (size_t i = 0; i < module_count; i++) {
		const struct security_module *module = modules[i];
		for (unsigned k = 0; k < SECURITY_BLOB_COUNT; k++) {
			size_t size = module->blobs ? module->blobs->size[k] : 0;
			size_t total = blob_sizes[k];
			PANIC_IF(total > SIZE_MAX - 15, "security blob overflow");
			total = (total + 15) & ~(size_t)15;
			PANIC_IF(size > SIZE_MAX - total, "security blob overflow");
			offsets[i][k] = total;
			if (size) blob_sizes[k] = total + size;
		}
#define SECURITY_HOOK(ret, name, params, args) \
		if (module->ops->name) \
			security_hook_table.name.hooks[security_hook_table.name.count++] = module->ops->name;
#include <kernel/security/hook-defs.h>
#undef SECURITY_HOOK
	}
	security_patch_branches();
#ifdef __x86_64__
	__asm__ volatile("mov %0, %%cr0" : : "r"(cr0) : "memory");
#endif
	initialized = true;
}

size_t security_module_count(void) { return module_count; }

void security_freeze(void)
{
	extern char _security_ro_start[], _security_ro_end[];
	uintn_t start = (uintn_t)_security_ro_start;
	size_t size = _security_ro_end - _security_ro_start;
	uintn_t physical = mm_virt_to_phys(start);
	PANIC_IF(physical == UINTN_MAX, "unmapped security tables");
	memory_map_flags flags = { .num = MEM_FLAG_RO };
	PANIC_IF(mm_map_virt_to_phy(start, physical, size, MEM_KERNEL, flags),
		"cannot protect security tables");
	uintn_t linear = mm_phys_to_virt(physical);
	if (linear != start)
		PANIC_IF(mm_map_virt_to_phy(linear, physical, size, MEM_KERNEL, flags),
			"cannot protect security table alias");
}

const struct security_module *security_module_at(size_t index)
{
	return index < module_count ? modules[index] : NULL;
}

size_t security_blob_size(enum security_blob_kind kind)
{
	return (unsigned)kind < SECURITY_BLOB_COUNT ? blob_sizes[kind] : 0;
}

int security_blob_alloc(enum security_blob_kind kind, void **blob)
{
	if (!blob || (unsigned)kind >= SECURITY_BLOB_COUNT) return EINVAL;
	size_t size = blob_sizes[kind];
#ifdef CONFIG_FULL_SELFTEST
	if (size && security_test_blob_fail_task &&
		kind == security_test_blob_fail_kind && task_current() == security_test_blob_fail_task) {
		*blob = NULL;
		return ENOMEM;
	}
#endif
	*blob = size ? mm_mem_alloc(size) : NULL;
	if (size && !*blob) return ENOMEM;
	if (size) memset(*blob, 0, size);
	return 0;
}

void security_blob_free(void *blob)
{
	if (blob) mm_mem_free(blob);
}

void *security_blob_get(void *blob, enum security_blob_kind kind,
	const struct security_operations *ops)
{
	if (!blob || (unsigned)kind >= SECURITY_BLOB_COUNT) return NULL;
	for (size_t i = 0; i < module_count; i++)
		if (modules[i]->ops == ops && modules[i]->blobs && modules[i]->blobs->size[kind])
			return (char *)blob + offsets[i][kind];
	return NULL;
}
