/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <errno.h>
#include <string.h>
#include <kernel/core/cmdline.h>
#include <kernel/core/log.h>
#include <kernel/core/irq.h>
#include <kernel/security/security.h>
#include <kernel/security/read-file.h>
#include <kernel/task/task.h>
#include <kernel/tests/selftest.h>
#include <kernel/time/clocksource.h>
#include <kernel/mm/memory.h>
#include <mmu.h>
#include "../ipc/ipcbus/ipcbus-private.h"

static bool test_enabled;
static _Atomic(const struct task *) denied_task;
static unsigned calls;
static unsigned before_calls, after_calls;

REGISTER_CMDLINE(security_test) {
	.key = "security_test=", .type = cmd_cb_bool,
	.target.boolean = &test_enabled, .val_len = sizeof(test_enabled),
};

static bool enabled(void) { return test_enabled; }

static bool selected(const struct task *task)
{
	return task && task->name && !strcmp(task->name,"lsm-deny");
}

static int deny_capable(const struct task *task, unsigned cap)
{
	(void)cap;
	if (task != denied_task) {
		return selected(task) ? EACCES : 0;
	}
	calls++;
	return EACCES;
}

static int deny_kill(const struct task *sender, const struct task *target, int signal)
{
	(void)target; (void)signal;
	return selected(sender) ? EACCES : 0;
}

static int deny_nice(struct task *task, int nice)
{
	(void)nice;
	return selected(task) ? EACCES : 0;
}

static int deny_cred(struct security_cred *next, const struct security_cred *old)
{
	(void)next; (void)old;
	return selected(task_current()) ? EACCES : 0;
}

static int deny_create(struct file *parent,const char *name,unsigned mode)
{
	(void)parent;(void)name;(void)mode;
	return selected(task_current())?EACCES:0;
}

static int deny_bind(struct socket *socket,const struct socket_address *address)
{
	(void)socket;(void)address;
	return selected(task_current())?EACCES:0;
}

static int deny_method(const struct perm_cred *sender,struct ipcbus_entry *entry)
{
	(void)sender;
	if(!strcmp(entry->key,"/ktest/security")&&!strcmp(entry->name,"Denied"))return EACCES;
	return selected(task_current())?EACCES:0;
}

static int deny_read_file(struct file *file,unsigned id,bool contents)
{
	(void)file;(void)contents;
	struct task *task=task_current();
	return id==READING_KEXEC_IMAGE&&task&&task->name&&
		!strcmp(task->name,"lsm-read-deny")?EACCES:0;
}

static int deny_device(struct file *file,const struct devfs_entry *entry)
{
	(void)file;(void)entry;
	struct task *task=task_current();
	return task&&task->name&&!strcmp(task->name,"lsm-device-deny")?EACCES:0;
}

static int fixture_method(ipcbus_kcall *call,void *data)
{
	(void)call;(void)data;
	return 0;
}

static void security_test_methods(void)
{
	if(!test_enabled)return;
	ipcbus_kmethod *method;
	int error=ipcbus_kmethod_create("/ktest/security","Allowed",fixture_method,NULL,&method);
	if(!error)error=ipcbus_kmethod_create("/ktest/security","Denied",fixture_method,NULL,&method);
	PANIC_IF(error,"cannot create security method fixtures");
}
REGISTER_TASK_INIT(security_test_methods);

static const struct security_operations test_ops = {
	.id = 0xffff0001, .enabled = enabled, .capable = deny_capable,
	.task_kill = deny_kill, .task_setnice = deny_nice, .cred_prepare = deny_cred,
	.inode_create=deny_create,
	.socket_bind=deny_bind,
	.ipcbus_method_call=deny_method,
	.kernel_read_file=deny_read_file,.device_open=deny_device,
};
static const struct security_blob_sizes test_blobs = {
	.size[SECURITY_BLOB_TASK] = 17,
	.size[SECURITY_BLOB_CRED] = 17,
};
REGISTER_SECURITY_MODULE(ktest, 1000, &test_ops, &test_blobs);

static int before_capable(const struct task *task, unsigned cap)
{
	(void)cap;
	if (task == denied_task) before_calls++;
	return 0;
}

static int after_capable(const struct task *task, unsigned cap)
{
	(void)cap;
	if (task == denied_task) after_calls++;
	return 0;
}

static const struct security_operations before_ops = {
	.id = 0xffff0002, .enabled = enabled, .capable = before_capable,
};
static const struct security_operations after_ops = {
	.id = 0xffff0003, .enabled = enabled, .capable = after_capable,
};
REGISTER_SECURITY_MODULE(ktest_before, 999, &before_ops, &test_blobs);
REGISTER_SECURITY_MODULE(ktest_after, 1001, &after_ops, &test_blobs);

static int security_empty_bench(void)
{
	clocksource *source = clocksource_get_current();
	if (!source || !source->frequency) return EIO;
	const unsigned iterations = 1U << 22;
	unsigned result = 0;
	uintn_t flags = irq_save();
	uint64_t start = source->read(source);
	for (unsigned i = 0; i < iterations; i++)
		__asm__ volatile("" ::: "memory");
	uint64_t baseline = (source->read(source) - start) & source->mask;
	start = source->read(source);
	for (unsigned i = 0; i < iterations; i++) {
		__asm__ volatile("" ::: "memory");
		result |= security_locked_down(0);
	}
	uint64_t elapsed = (source->read(source) - start) & source->mask;
	irq_restore(flags);
	uint64_t scale = source->frequency * iterations;
	log_info("security empty: iterations=%u baseline=%llu ps hook=%llu ps delta=%llu ps",
		iterations, (unsigned long long)(baseline * 1000000000000ULL / scale),
		(unsigned long long)(elapsed * 1000000000000ULL / scale),
		(unsigned long long)((elapsed > baseline ? elapsed - baseline : 0) *
			1000000000000ULL / scale));
	return result ? EIO : 0;
}

static int security_core_test(void)
{
	uint8_t level;
	uintn_t address = (uintn_t)&security_hook_table;
	table_desc *mapping = mmu_lookup_map(address, &level);
	if (!mapping || mmu_leaf_writable(mapping)) return EIO;
	address = mm_phys_to_virt(mm_virt_to_phys(address));
	mapping = mmu_lookup_map(address, &level);
	if (!mapping || mmu_leaf_writable(mapping)) return EIO;
	if (!test_enabled) return security_empty_bench();
	void *blob = NULL;
	if (security_blob_alloc(SECURITY_BLOB_TASK, &blob)) return ENOMEM;
	unsigned char *part = security_blob_get(blob, SECURITY_BLOB_TASK, &test_ops);
	unsigned char *before = security_blob_get(blob, SECURITY_BLOB_TASK, &before_ops);
	unsigned char *after = security_blob_get(blob, SECURITY_BLOB_TASK, &after_ops);
	bool valid = part && before && after && ((uintptr_t)part & 15) == 0 &&
		part - before == 32 && after - part == 32;
	if (valid) for (unsigned i = 0; i < 17; i++) if (part[i]) valid = false;
	security_blob_free(blob);
	if (!valid) return EIO;
	denied_task = task_current();
	calls = 0;
	int result = security_capable(denied_task, 0);
	denied_task = NULL;
	if (result != EACCES || calls != 1 || before_calls != 1 || after_calls) return EIO;
	log_info("security core: blob and denial propagation passed");
	return 0;
}
REGISTER_DRIVER_SELFTEST(security_core, "security-core", "Security hook core",
	security_core_test, SELFTEST_DEFAULT);
