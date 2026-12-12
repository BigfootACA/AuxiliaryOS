/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_BASE_BUS_PRIVATE_H
#define KERNEL_DRIVERS_BASE_BUS_PRIVATE_H
#include<kernel/core/driver.h>
#include<kernel/ipc/kobject-bus.h>
#include<kernel/task/sync.h>

enum{DEVICE_BUS_FAIL_SNAPSHOT=1,DEVICE_BUS_FAIL_DEVICE,DEVICE_BUS_FAIL_DRIVER,DEVICE_BUS_FAIL_COMMIT};
#ifdef CONFIG_FULL_SELFTEST
enum{DRIVER_SCAN_FAIL_SNAPSHOT=1,DRIVER_SCAN_FAIL_ADD};
extern void driver_scan_test_fail(unsigned stage);
extern void driver_scan_test_resume(void);
extern device*driver_scan_test_find(fdt tree,int offset);
extern void device_probe_test_hold_snapshot(completion*entered,completion*release);
#endif
extern void device_bus_test_fail_publish(unsigned stage,const char*id);
extern void device_bus_test_resume(void);
extern int device_bus_test_publish_error(void);
extern bool device_bus_test_fault_seen(void);
extern void device_bus_test_pause_publisher(bool pause);
extern void device_bus_test_hold_reader(const char*id,completion*entered,completion*release,completion*expired);
extern void device_bus_test_hold_property(const char*id,const char*name,completion*entered,completion*release,completion*expired);
extern void device_bus_test_hold_remove(completion*entered,completion*done,completion*release);
extern void device_bus_test_hold_update(const char*id,completion*entered,completion*release,completion*done);

extern void device_bus_registry_changed(void);
extern bool device_bus_get(device*dev);
extern void device_bus_put(device*dev);
extern void device_bus_event(device*dev,const char*action);
extern void device_bus_remove(device*dev);
extern void device_bus_flush(void);
extern const char*device_bus_status(device*dev);
extern int device_bus_resources(ipcbus_writer*w,device*dev);
typedef void(*device_supplier_fn)(device*consumer,device*supplier,of_node*node,const char*property,void*data);
typedef device*(*device_supplier_resolve)(of_node*node,void*data);
typedef void(*device_reference_fn)(const of_phandle_args*args,const char*property,void*data);
extern void device_for_each_reference(of_node*node,device_reference_fn fn,void*data);
extern int device_for_each_reference_bounded(of_node*node,device_reference_fn fn,void*data,size_t*budget);
extern void device_sync_state_changed(device*dev);
extern void device_for_each_supplier(device*dev,device_supplier_resolve resolve,void*resolve_data,device_supplier_fn fn,void*data);
extern void device_bus_suppliers(device*dev,device**devices,size_t count,device_supplier_fn fn,void*data);
extern bool device_bus_has_supplier(device*consumer,device*supplier);
extern void device_links_add(device*dev);
extern void device_links_del(device*dev);
/* Probe end also balances EPROBE_DEFER; reserved remove needs remove_begin. */
extern int device_links_probe_begin(device*dev,of_node*blocked);
extern void device_links_probe_end(device*dev);
extern int device_links_remove_begin(device*dev);
extern void device_links_remove_end(device*dev);
extern int driver_call_remove_reserved(device*dev);
#endif
