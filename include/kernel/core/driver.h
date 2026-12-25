#ifndef _KERNEL_DRIVER_H
#define _KERNEL_DRIVER_H

#include<defines.h>
#include<stddef.h>
#include<stdint.h>
#include<stdarg.h>
#include<stdbool.h>
#include<list.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/sync.h>
#include<kernel/core/log.h>
#include<kernel/fs/sysfs.h>

#ifdef __cplusplus
extern "C"{
#endif
typedef struct driver driver;
typedef struct device device;
typedef struct device_mem device_mem;
typedef struct acpi_device acpi_device;
typedef struct acpi_device_id acpi_device_id;
struct driver_acpi_ops;
typedef union device_feature device_feature;
typedef union driver_feature driver_feature;
typedef enum driver_type driver_type;
typedef enum device_status device_status;
typedef int(*driver_probe)(device*dev);
typedef int(*driver_remove)(device*dev);
typedef bool(*driver_of_check)(fdt fdt,int node,const of_match*match);
typedef int(*driver_suspend)(device*dev);
typedef int(*driver_resume)(device*dev);
#define HAVE_driver_probe
#define HAVE_driver_remove
#define HAVE_driver_suspend

#if defined(UINT64_MAX)
enum driver_type{
	DRIVER_NONE,
	DRIVER_SYSTEM,            // root device
	DRIVER_GENERIC,           // generic device
	DRIVER_BUS,               // system bus
	DRIVER_CLOCK,             // clock
	DRIVER_TIMER,             // timer
	DRIVER_REG,               // regulator
	DRIVER_PINCTRL,           // pin controller
	DRIVER_INTC,              // interrupt controller
	DRIVER_SERIAL,            // uart / serial
	DRIVER_WATCHDOG,          // watchdog timer
	DRIVER_DISPLAY,           // frame buffer display
	DRIVER_SPI_BUS,           // spi master host controller
	DRIVER_I2C_BUS,           // i2c master host controller
	DRIVER_MDIO,              // management data bus
	DRIVER_NET_PHY,           // Ethernet transceiver
	DRIVER_NET,               // Ethernet MAC
	DRIVER_MAX = UINT64_MAX,
};
#define HAVE_driver_type

enum device_status{
	DEVICE_NONE,
	DEVICE_STOPPED,
	DEVICE_PROBING,
	DEVICE_STARTED,
	DEVICE_REMOVING,
	DEVICE_FAILED,
	DEVICE_DEFERRED,
	DEVICE_MAX = UINT64_MAX,
};
#define HAVE_device_status
#endif

union driver_feature{
	char pad[16];
	struct{
		#if defined(HAVE_uint64_t)
		uint64_t num1;
		#endif
	};
	struct{
		#if defined(HAVE_bool)
		bool mmio:1;
		bool early:1;
		bool console:1;
		bool logger:1;
		bool translatable:1;
		/* Probe only after the DT interrupt controller is running. */
		bool irq:1;
		/* The DRIVER_BUS object embeds bus_driver and supplies translate. */
		bool bus_translate:1;
		bool describe_only:1;
		/* The driver sequences its own runtime power-domain references. */
		bool manual_power:1;
		bool private_iommu:1;
		/* Resources are normal memory with write-combining, such as a
		 * firmware framebuffer. */
		bool write_combine:1;
		#endif
	};
};
#define HAVE_driver_feature

union device_feature{
	char pad[16];
	struct{
		#if defined(HAVE_uint64_t)
		uint64_t num1;
		#endif
	};
	struct{
		#if defined(HAVE_bool)
		bool console:1;
		bool logger:1;
		bool early:1;
		/* Resource real addresses are already CPU physical addresses. */
		bool physical_resources:1;
		/*
		 * A serial device with one private tty node of its own: the generic
		 * tty paths (population, console choice, console=, logging) skip it.
		 */
		bool private_tty:1;
		/* Its own tty node is root's only (0600): a UART that fell back from serdev. */
		bool tty_restricted:1;
		#endif
	};
};
#define HAVE_device_feature

#if defined(HAVE_uintptr_t)&&defined(HAVE_uintn_t)
struct device_mem{
	device_mem*next;
	uint64_t base;
	uint64_t real;
	uint64_t length;
	uint32_t flags;
	void*mapping;
};
#define HAVE_device_mem
#endif

struct acpi_device_id{
	const char*hid;
	of_match*match;
};

#if \
	defined(HAVE_driver_type)&&\
	defined(HAVE_size_t)&&\
	defined(HAVE_driver_feature)&&\
	defined(HAVE_driver_probe)
struct driver{
	char id[64];
	char name[256];
	driver_type type;
	size_t data_size;
	void*data_init;
	#if defined(HAVE_of_match)
	of_match*of;
	#else
	void*of;
	#endif
	driver_feature features;
	driver_probe probe;
	driver_remove remove;
	const struct driver_acpi_ops*acpi;
	/* Firmware IDs that bind this driver to an incoming ACPI namespace. */
	const acpi_device_id*acpi_ids;
	/* Optional state check before clock, power-domain and IOMMU preparation. */
	driver_probe probe_check;
	/* Optional parent-bus validation after an OF compatible matched. */
	driver_of_check of_check;
	/* Binding aliases may keep DMA streams on separate context-bank nodes. */
	int(*iommu_sources)(device*dev,of_node*nodes,unsigned capacity,unsigned*count);
	/* System suspend (s2idle), both or neither: device_register refuses one.
	 * Called on a STARTED device from task context, may sleep, must bound its
	 * own waits; see include/kernel/core/device-pm.h for the rules. */
	driver_suspend suspend;
	driver_resume resume;
};
#define HAVE_driver
#endif

#if \
	defined(HAVE_device_mem)&&\
	defined(HAVE_driver)&&\
	defined(HAVE_device_feature)&&\
	defined(HAVE_device_status)
struct device{
	char id[64];
	#if defined(HAVE_of_node)
	of_node of;
	#else
	char of[24];
	#endif
	device_mem*res;
	/* Firmware identity for a device discovered outside a device tree. */
	acpi_device*acpi;
	const driver*driver;
	device_feature features;
	device_status status;
	device*parent;
	device*id_hash_next;
	device*of_hash_next;
	#if defined(HAVE_list)
	list_ext*children;
	#else
	void*resv1;
	#endif
	#if defined(HAVE_spinlock)
	spinlock lock;
	spinlock tx_lock;
	#else
	char resv2[sizeof(void*)*4];
	#endif
	void*data;
	uint64_t dma_mask;
	uint64_t coherent_dma_mask;
	uint32_t dma_requester_id;
	/* Canonical firmware NUMA locality, -1 when unknown. */
	int numa_nid;
	sysfs_attribute numa_attribute;
	char*numa_path;
	bool numa_sysfs;
	unsigned dma_map_traces;
	bool dma_requester_valid;
	bool dma_iova_reserved_warned;
	bool dma_coherent_valid;
	bool dma_coherent_cached;
	bool unregistering;
	bool mfd_closing;
	/* Its MFD cells nest too deep for removal: said once, under the MFD lock. */
	bool mfd_depth_warned;
	bool remove_pending;
	bool remove_detach_only;
	bool remove_running;
	bool dma_stopped;
	bool dma_handoff_retained;
	/* Serves the disk the next OS was loaded from; set for the handoff only. */
	bool dma_handoff_boot;
	/* An early device started before its power-domain providers existed. */
	bool domains_deferred;
	bool clocks_deferred;
	/* Its driver found the hardware not fitted (probe returned ENODEV). */
	bool absent;
	/*
	 * Its parent's probe failed: no pass retries it until the parent
	 * starts. Read and written only under the parent's lock.
	 */
	bool parent_failed;
	/* A child of it is held that way, to be probed again once this starts. */
	bool children_held;
	bool probe_running;
	/* Dependency reservations are protected by the device-links lock. */
	bool link_owned,link_probing,link_removing,link_blocked,link_listed;
	/* Suspended by the device phase of system suspend, under the links lock. */
	bool link_suspended;
	device*link_next;
	bool bus_registered;
	bool bus_unbound;
	bool bus_unmatched;
	bool bus_dirty;
	unsigned bus_users;
	void*bus_object;
	uint64_t bus_instance;
	uint64_t probe_time_ms;
	unsigned probe_attempts;
	int probe_errno;
	const char*probe_step;
	#if defined(HAVE_of_node)
	of_node defer_node;
	#else
	char defer_node[24];
	#endif
	const char*defer_reason;
};
#define HAVE_device
#endif

extern device*drv_system;
#if defined(HAVE_list)
extern list_ext*drv_devices;
#endif
extern const driver*driver_find_by_id(const char*id);
#if defined(HAVE_of_match)
extern const driver*driver_find_by_compatible(const char*comp,int len,of_match**match);
#endif
#if defined(HAVE_fdt)&&defined(HAVE_of_match)
extern const driver*driver_find_by_node(fdt fdt,int off,of_match**match);
extern const driver*driver_find_by_of_node(of_node*node,of_match**match);
extern const driver*driver_find_by_acpi_id(const char*hid,of_match**match);
#endif
#if defined(HAVE_fdt)
extern fdt device_get_fdt(device*dev);
extern fdt device_get_fdt_locked(device*dev);
extern device*device_find_by_node(fdt fdt,int node);
extern device*device_find_by_node_locked(fdt fdt,int node);
extern device*device_find_by_of_node(of_node*node);
extern device*device_find_by_of_node_locked(of_node*node);
extern device*device_find_owner_by_node(fdt fdt,int node);
extern device*device_find_owner_by_of_node(of_node*node);
#endif
#if defined(HAVE_size_t)
extern size_t device_probe_all(void);
extern size_t device_probe_all_locked(void);
extern size_t device_probe_subtree(device*root);
extern size_t device_probe_held_children(device*parent);
/*
 * Probes once each direct child of parent that deferred, of drv when it is
 * not NULL. probing, when given, counts the children still probing, which
 * may defer after this pass, and those whose probe could not even start.
 */
extern size_t device_probe_deferred_children(device*parent,const driver*drv,size_t*probing);
extern size_t device_probe_type(driver_type type);
extern size_t device_probe_type_locked(driver_type type);
extern size_t device_probe_status_text(device*dev,char*value,size_t size);
#endif
/* Re-run devices that deferred on a non-device condition (a CPU reaching its
 * scheduler, an IRQ domain, a clocksource) once that condition changes. The
 * pass is queued outside probe locks and coalesces duplicate triggers. */
extern void device_schedule_deferred_probe(void);
extern void device_flush_deferred_probe(void);
extern int driver_call_probe(device*dev);
extern int driver_retry_clock_defaults(device*dev);
extern int driver_call_probe_locked(device*dev);
extern int driver_call_remove(device*dev);
extern device*device_find_by_type(driver_type type);
extern device*device_find_by_type_locked(driver_type type);
extern device*device_find_by_id(const char*id);
extern device*device_find_by_id_locked(const char*id);
extern device*device_find_by_driver_id(const char*id);
extern device*device_find_by_driver_id_locked(const char*id);
extern void device_mem_free_all(device*dev);
extern device*device_init_model(void);
#if defined(HAVE_uintptr_t)
extern device_mem*device_mem_get(device*dev,uintptr_t base);
extern device_mem*device_mem_get_locked(device*dev,uintptr_t base);
#if defined(HAVE_uintn_t)
extern device_mem*device_mem_add(device*dev,uintptr_t base,uintn_t length);
extern device_mem*device_mem_add_locked(device*dev,uintptr_t base,uintn_t length);
#endif
extern int device_mem_remove(device*dev,uintptr_t base);
extern int device_mem_remove_locked(device*dev,uintptr_t base);
#endif
#if defined(HAVE_of_node)
extern int device_fill_of_node(device*dev,of_node*info);
extern int device_fill_of_node_locked(device*dev,of_node*info);
extern int device_fill_of_node_physical(device *dev, of_node *info);
extern int device_fill_of_node_physical_locked(device *dev, of_node *info);
extern int device_fill_of_node_with_parent(device*dev,of_node*info,int parent_node);
extern int device_fill_of_node_with_parent_locked(device*dev,of_node*info,int parent_node);
extern void device_defer_supplier(device*dev,const of_node*node,const char*reason);
#endif
extern device*device_create_by_driver(const driver*drv);
extern void device_trace_probe(device*dev,const char*step);
extern bool device_trace_probe_enabled(device*dev);
#if defined(cdecl_attr_printf)
extern void device_trace_probe_printf(device*dev,const char*fmt,...) cdecl_attr_printf(2,3);
#endif
extern int device_register_locked(device*parent,device*dev);
extern int device_register(device*parent,device*dev);
/* Unpublish and stop a device. The allocation remains caller-owned because
 * device_find_*() currently returns non-refcounted pointers. */
extern int device_unregister(device*dev);
/* Pin every listed device while sleeping; unregister may unpublish and remove
 * its node, but waits for these references before reclaiming driver backing. */
extern device**device_bus_snapshot(size_t*count);
extern void device_bus_snapshot_put(device**devices,size_t count);
/*
 * Selftest entry to the device scan: runs it on one node exactly as
 * driver_scan_all() does for every node, and returns how many devices exist
 * for node's described children, up to max of them in created.
 */
#ifdef CONFIG_FULL_SELFTEST
extern int driver_scan_test_node(of_node*node,device**created,int max);
#endif
extern void device_retranslate(device*dev);
extern void device_retranslate_locked(device*dev);
extern void driver_scan_all(void);
extern void driver_scan_all_locked(void);
#if defined(HAVE_log_level)
#if defined(HAVE_va_list)
extern void dev_vprintf(const device*dev,log_level level,const char*fmt,va_list va);
#endif
extern void dev_print(const device*dev,log_level level,const char*str);
#define r_dev_print(r,dev,level,str) do{\
	dev_print(dev,level,str);\
	return r;\
}while(0)
#define e_dev_print(r,dev,level,str) do{\
	dev_print(dev,level,str);\
	RET(r);\
}while(0)
#if defined(cdecl_attr_printf)
extern void dev_printf(const device*dev,log_level level,const char*fmt,...) cdecl_attr_printf(3,4);
#define r_dev_printf(r,dev,level,fmt...) do{\
	dev_printf(dev,level,fmt);\
	return r;\
}while(0)
#define e_dev_printf(r,dev,level,fmt...) do{\
	dev_printf(dev,level,fmt);\
	RET(r);\
}while(0)
#define dev_verb(dev,fmt...)           dev_printf(dev,LOG_VERBOSE,fmt)
#define dev_verbose(dev,fmt...)        dev_printf(dev,LOG_VERBOSE,fmt)
#define __DYNDBG_DEV(_id,_dev,_fmt,...) do{\
	static dyndbg_site __DYNDBG_NAME(__dyndbg_dev_,_id) cdecl_attr(section(".dyndbg"),used,aligned(sizeof(void*)))={\
		.module=LOG_MODULE,.file=__FILE__,.function=__func__,.line=__LINE__,\
		.format=_fmt,.flags=0};\
	if(dyndbg_site_enabled(&__DYNDBG_NAME(__dyndbg_dev_,_id)))\
		dyndbg_dev_printf(&__DYNDBG_NAME(__dyndbg_dev_,_id),(_dev),_fmt,##__VA_ARGS__);\
}while(0)
#define __DYNDBG_DEV_CALL(_id,_dev,_fmt,...) __DYNDBG_DEV(_id,_dev,_fmt,##__VA_ARGS__)
#define dev_dbg(dev,fmt,...)              __DYNDBG_DEV_CALL(__COUNTER__,dev,fmt,##__VA_ARGS__)
#define dev_debug(dev,fmt,...)            __DYNDBG_DEV_CALL(__COUNTER__,dev,fmt,##__VA_ARGS__)
#define dev_info(dev,fmt...)           dev_printf(dev,LOG_INFO,fmt)
#define dev_notice(dev,fmt...)         dev_printf(dev,LOG_NOTICE,fmt)
#define dev_warn(dev,fmt...)           dev_printf(dev,LOG_WARNING,fmt)
#define dev_warning(dev,fmt...)        dev_printf(dev,LOG_WARNING,fmt)
#define dev_err(dev,fmt...)            dev_printf(dev,LOG_ERROR,fmt)
#define dev_error(dev,fmt...)          dev_printf(dev,LOG_ERROR,fmt)
#define dev_crit(dev,fmt...)           dev_printf(dev,LOG_CRITIAL,fmt)
#define dev_critical(dev,fmt...)       dev_printf(dev,LOG_CRITIAL,fmt)
#define dev_alert(dev,fmt...)          dev_printf(dev,LOG_ALERT,fmt)
#define dev_emerg(dev,fmt...)          dev_printf(dev,LOG_EMERG,fmt)
#define dev_emergency(dev,fmt...)      dev_printf(dev,LOG_EMERG,fmt)
#define r_dev_verb(r,dev,fmt...) do{\
	dev_verb(dev,fmt);\
	return r;\
}while(0)
#define r_dev_verbose(r,dev,fmt...) do{\
	dev_verbose(dev,fmt);\
	return r;\
}while(0)
#define r_dev_dbg(r,dev,fmt...) do{\
	dev_dbg(dev,fmt);\
	return r;\
}while(0)
#define r_dev_debug(r,dev,fmt...) do{\
	dev_debug(dev,fmt);\
	return r;\
}while(0)
#define r_dev_info(r,dev,fmt...) do{\
	dev_info(dev,fmt);\
	return r;\
}while(0)
#define r_dev_notice(r,dev,fmt...) do{\
	dev_notice(dev,fmt);\
	return r;\
}while(0)
#define r_dev_warn(r,dev,fmt...) do{\
	dev_warn(dev,fmt);\
	return r;\
}while(0)
#define r_dev_warning(r,dev,fmt...) do{\
	dev_warning(dev,fmt);\
	return r;\
}while(0)
#define r_dev_err(r,dev,fmt...) do{\
	dev_err(dev,fmt);\
	return r;\
}while(0)
#define r_dev_error(r,dev,fmt...) do{\
	dev_error(dev,fmt);\
	return r;\
}while(0)
#define r_dev_crit(r,dev,fmt...) do{\
	dev_crit(dev,fmt);\
	return r;\
}while(0)
#define r_dev_critical(r,dev,fmt...) do{\
	dev_critical(dev,fmt);\
	return r;\
}while(0)
#define r_dev_alert(r,dev,fmt...) do{\
	dev_alert(dev,fmt);\
	return r;\
}while(0)
#define r_dev_emerg(r,dev,fmt...) do{\
	dev_emerg(dev,fmt);\
	return r;\
}while(0)
#define r_dev_emergency(r,dev,fmt...) do{\
	dev_emergency(dev,fmt);\
	return r;\
}while(0)
#define e_dev_verb(r,dev,fmt...) do{\
	dev_verb(dev,fmt);\
	RET(r);\
}while(0)
#define e_dev_verbose(r,dev,fmt...) do{\
	dev_verbose(dev,fmt);\
	RET(r);\
}while(0)
#define e_dev_dbg(r,dev,fmt...) do{\
	dev_dbg(dev,fmt);\
	RET(r);\
}while(0)
#define e_dev_debug(r,dev,fmt...) do{\
	dev_debug(dev,fmt);\
	RET(r);\
}while(0)
#define e_dev_info(r,dev,fmt...) do{\
	dev_info(dev,fmt);\
	RET(r);\
}while(0)
#define e_dev_notice(r,dev,fmt...) do{\
	dev_notice(dev,fmt);\
	RET(r);\
}while(0)
#define e_dev_warn(r,dev,fmt...) do{\
	dev_warn(dev,fmt);\
	RET(r);\
}while(0)
#define e_dev_warning(r,dev,fmt...) do{\
	dev_warning(dev,fmt);\
	RET(r);\
}while(0)
#define e_dev_err(r,dev,fmt...) do{\
	dev_err(dev,fmt);\
	RET(r);\
}while(0)
#define e_dev_error(r,dev,fmt...) do{\
	dev_error(dev,fmt);\
	RET(r);\
}while(0)
#define e_dev_crit(r,dev,fmt...) do{\
	dev_crit(dev,fmt);\
	RET(r);\
}while(0)
#define e_dev_critical(r,dev,fmt...) do{\
	dev_critical(dev,fmt);\
	RET(r);\
}while(0)
#define e_dev_alert(r,dev,fmt...) do{\
	dev_alert(dev,fmt);\
	RET(r);\
}while(0)
#define e_dev_emerg(r,dev,fmt...) do{\
	dev_emerg(dev,fmt);\
	RET(r);\
}while(0)
#define e_dev_emergency(r,dev,fmt...) do{\
	dev_emergency(dev,fmt);\
	RET(r);\
}while(0)
#endif
#endif

/*
 * A tree whose root's children describe a framebuffer firmware left lit but
 * the device tree does not list under /chosen, as a bootloader binding of its
 * own can; NULL when there is none. Called before memory management is up.
 */
typedef fdt*(*firmware_display_source)(void);
typedef fdt*(*boot_serial_source)(const char*selection);

#if defined(INITDATA)&&defined(HAVE_initdata_type)
#define REGISTER_DRIVER(_driver) INITDATA(driver_##_driver,INITDATA_DRIVER,&_driver)

/*
 * Buses that bind their own devices (I2C clients, SPI devices) retry the
 * deferred ones from here: device_probe_all() calls every hook after each
 * pass, as Linux retries deferred probes after a bind, so a client waiting
 * on storage or a supplier probes once it appears. A hook returns how many
 * devices it bound.
 */
typedef size_t(*device_deferred_retry)(void);
#define REGISTER_DEFERRED_RETRY(_name,_callback) INITDATA(deferred_retry_##_name,INITDATA_DEFERRED_RETRY,_callback)
#define REGISTER_FIRMWARE_DISPLAY_SOURCE(_name,_callback) INITDATA(firmware_display_##_name,INITDATA_FIRMWARE_DISPLAY,_callback)
#define REGISTER_BOOT_SERIAL_SOURCE(_name,_callback) INITDATA(boot_serial_##_name,INITDATA_BOOT_SERIAL_SOURCE,_callback)
#endif
#ifdef __cplusplus
}
#endif
#endif
