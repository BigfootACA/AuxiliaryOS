/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Remote processor lifecycle core.
 */

#ifndef _KERNEL_REMOTEPROC_H
#define _KERNEL_REMOTEPROC_H

#include<defines.h>
#include<assert.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<list.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/device-handoff.h>
#include<kernel/firmware/firmware.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>

typedef struct device device;
typedef struct firmware firmware;
typedef struct remoteproc remoteproc;
typedef struct remoteproc_ops remoteproc_ops;
typedef struct remoteproc_subdev remoteproc_subdev;
typedef struct remoteproc_dump_segment remoteproc_dump_segment;
typedef struct remoteproc_dump_snapshot remoteproc_dump_snapshot;
typedef int(*remoteproc_dump_reader)(
	remoteproc*rproc,uint64_t address,size_t offset,void*out,size_t size,void*private
);
struct ipcbus_property;
typedef struct remoteproc_sysfs remoteproc_sysfs;

typedef enum remoteproc_state{
	REMOTEPROC_OFFLINE,
	REMOTEPROC_LOADING,
	REMOTEPROC_FAILED,
	REMOTEPROC_RUNNING,
	REMOTEPROC_CRASHED,
	REMOTEPROC_STOPPING,
}remoteproc_state;

typedef enum remoteproc_crash_type{
	REMOTEPROC_MMU_FAULT,
	REMOTEPROC_WATCHDOG,
	REMOTEPROC_FATAL_ERROR,
}remoteproc_crash_type;

typedef enum remoteproc_coredump{
	REMOTEPROC_COREDUMP_DISABLED,
	REMOTEPROC_COREDUMP_ENABLED,
	REMOTEPROC_COREDUMP_INLINE,
}remoteproc_coredump;

#ifdef CONFIG_FULL_SELFTEST
typedef enum remoteproc_sysfs_store{
	REMOTEPROC_SYSFS_FIRMWARE,
	REMOTEPROC_SYSFS_RECOVERY,
	REMOTEPROC_SYSFS_COREDUMP,
}remoteproc_sysfs_store;
#endif

struct remoteproc_ops{
	/* Optional partition lookup after the default firmware directories. */
	int(*request_firmware)(remoteproc*rproc,const firmware**fw,const char*name);
	/* Optional hardware preparation before subdevices and the main start. */
	int(*prepare)(remoteproc*rproc);
	int(*load)(remoteproc*rproc,const firmware*fw);
	int(*start)(remoteproc*rproc);
	int(*stop)(remoteproc*rproc);
	void(*unprepare)(remoteproc*rproc);
	bool(*holds_resources)(remoteproc*rproc);
	bool(*holds_only_kept_resources)(remoteproc*rproc);
	/* Whether what a previous system started may still run; true when that cannot be told. */
	bool(*previous_running)(remoteproc*rproc);
	int(*dump_read)(remoteproc*rproc,uint64_t address,void*out,size_t size);
	int(*coredump)(remoteproc*rproc);
};

struct remoteproc_subdev{
	list node;
	int(*prepare)(remoteproc_subdev*subdevice);
	int(*start)(remoteproc_subdev*subdevice);
	int(*stop)(remoteproc_subdev*subdevice,bool crashed);
	void(*unprepare)(remoteproc_subdev*subdevice);
	bool added;
	bool prepared;
	bool started;
};

struct remoteproc{
	remoteproc*registry_next;
	unsigned users;
	unsigned power;
	unsigned index;
	device*dev;
	const remoteproc_ops*ops;
	const char*name;
	const char*firmware_name;
	/*
	 * A directory, possibly a filesystem URL, to search when a firmware is
	 * not in the default firmware paths, and the main image's name there:
	 * the driver's built-in name, which a firmware-name property does not
	 * change. Both are set by the driver after init.
	 */
	const char*firmware_fallback;
	const char*firmware_fallback_name;
	char*firmware_override;
	void*private;
	mutex operation_lock;
	spinlock state_lock;
	/* The automatic boot runs in a detached task; unregister waits for this. */
	completion autoboot_done;
	/* Wakes an autoboot waiter when unregister cancels firmware discovery. */
	completion firmware_cancel;
	bool autoboot_pending;
	remoteproc_state state;
	remoteproc_crash_type last_crash;
	unsigned crash_count;
	unsigned firmware_defer_count;
	unsigned stop_fail_count;
	bool resources_retained;
	int last_error;
	bool auto_boot;
	bool recovery_disabled;
	remoteproc_coredump coredump;
	bool prepared;
	bool started;
	bool stop_crashed;
	bool registered;
	bool removing;
	list*subdevices;
	/* The next OS loads its own images, as platform firmware leaves none running. */
	device_handoff_offline handoff;
	bool handoff_resume;
	/* /sys/class/remoteproc/<name>/, allocated and owned by the core. */
	remoteproc_sysfs*sysfs;
	/* The ipcbus object, of which the sysfs attributes are one view. */
	struct ipcbus_property*bus_name;
	struct ipcbus_property*bus_state;
	spinlock dump_lock;
	remoteproc_dump_segment*dump_segments;
	remoteproc_dump_snapshot*dump_snapshot;
	size_t dump_limit;
	uint64_t dump_entry;
	unsigned dump_elf_class;
	uint16_t dump_machine;
	bool dump_sections;
	int dump_error;
};

extern int remoteproc_init(
	remoteproc*rproc,device*dev,const char*name,const remoteproc_ops*ops,
	const char*firmware_name,void*private,bool auto_boot
);
extern int remoteproc_register(remoteproc*rproc);
extern void remoteproc_autoboot_release(void);
extern remoteproc*remoteproc_get_by_device(device*dev);
extern void remoteproc_put(remoteproc*rproc);
/*
 * request_firmware() of name through the default paths, then, for a missing
 * image, fallback_name (name when NULL) by base name in firmware_fallback,
 * and for foo.mbn also foo.mdt, the split form Android partitions ship.
 */
extern int remoteproc_request_firmware(remoteproc*rproc,const firmware**fw,const char*name,const char*fallback_name);
extern int remoteproc_unregister(remoteproc*rproc);
extern int remoteproc_boot(remoteproc*rproc);
extern int remoteproc_shutdown(remoteproc*rproc);
extern int remoteproc_recover(remoteproc*rproc);
extern remoteproc_state remoteproc_get_state(remoteproc*rproc);
/*
 * Whether the remote may still run what a previous system started. Its state
 * does not tell: it is registered offline whatever it does. True also without
 * a driver's answer and while the remote is being started or stopped.
 */
extern bool remoteproc_previous_running(remoteproc*rproc);
extern void remoteproc_report_crash(
	remoteproc*rproc,remoteproc_crash_type type
);
#ifdef CONFIG_FULL_SELFTEST
extern void remoteproc_test_set_sysfs_store_hook(
	void(*hook)(remoteproc*rproc,remoteproc_sysfs_store store,void*arg),
	void*arg
);
extern void remoteproc_test_set_autoboot_hook(
	void(*hook)(remoteproc*rproc,void*arg),void*arg
);
extern void remoteproc_test_set_firmware_wait_hook(
	bool(*hook)(remoteproc*rproc,bool storage,void*arg),void*arg
);
#endif
extern int remoteproc_add_subdev(
	remoteproc*rproc,remoteproc_subdev*subdevice
);
extern int remoteproc_remove_subdev(
	remoteproc*rproc,remoteproc_subdev*subdevice
);
extern int remoteproc_coredump_set_elf_info(
	remoteproc*rproc,unsigned elf_class,uint16_t machine,uint64_t entry,bool sections
);
extern int remoteproc_coredump_add_custom_segment(
	remoteproc*rproc,uint64_t address,size_t size,const char*name,
	remoteproc_dump_reader read,void*private
);
extern int remoteproc_coredump_add_segment(remoteproc*rproc,uint64_t address,size_t size);
extern int remoteproc_coredump_capture(remoteproc*rproc);
extern void remoteproc_coredump_clear_segments(remoteproc*rproc);
extern void remoteproc_coredump_cleanup(remoteproc*rproc);
extern remoteproc_dump_snapshot*remoteproc_dump_get(remoteproc*rproc);
extern void remoteproc_dump_put(remoteproc_dump_snapshot*snapshot);
extern size_t remoteproc_dump_size(const remoteproc_dump_snapshot*snapshot);
extern int remoteproc_dump_read(
	const remoteproc_dump_snapshot*snapshot,uint64_t offset,void*out,size_t size,size_t*done
);

#endif
