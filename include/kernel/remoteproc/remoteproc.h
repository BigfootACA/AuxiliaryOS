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
};

extern int remoteproc_init(
	remoteproc*rproc,device*dev,const char*name,const remoteproc_ops*ops,
	const char*firmware_name,void*private,bool auto_boot
);
extern int remoteproc_register(remoteproc*rproc);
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

#endif
