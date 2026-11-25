#ifndef _KERNEL_BOOT_H
#define _KERNEL_BOOT_H
#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/fdt.h>
#ifdef __cplusplus
extern "C"{
#endif
struct device;
extern void kernel_check_fdt(void);
extern void kernel_fdt_import_cmdline(fdt tree);
extern void kernel_main(void);
extern bool kernel_boot_completed(void);
extern bool kernel_charger_mode(void);
/* Milliseconds from boot to the "completed" state, 0 before it is reached. */
extern uint64_t kernel_boot_completed_ms(void);
/* Sleep until boot completes or timeout expires: 0 when it completed, ETIMEDOUT otherwise. */
extern int kernel_boot_wait_completed(uint64_t timeout_ms);
#ifdef CONFIG_FULL_SELFTEST
extern bool kernel_core_ready_test_set(bool ready);
#endif
extern void boot_serial_init(void);
extern void boot_serial_init_late(void);
extern void boot_serial_report_probe_failure(struct device*dev,int error);
extern bool boot_serial_console_selected(struct device*dev);
extern int boot_serial_find_console(fdt tree,const char*selection,const char*earlycon,int*node);
/* Whether the command line asks for an early UART console (bootserial=, earlycon). */
extern bool boot_serial_early_requested(void);
extern void boot_serial_attach_ramoops(void);
extern bool boot_serial_ramoops_trace_enabled(void);
extern bool boot_serial_ramoops_trace_selected(struct device*dev);
extern void arch_boot_serial_handoff(void);
/* An absent boot serial path that names ramoops falls back to its DT record. */
extern bool boot_serial_ramoops_path(const char*path);
extern int boot_serial_find_ramoops(fdt tree,int root,int*offset);
extern void platform_cleanup(void);
extern void initdata_run_constructor(void);
extern void initdata_run_task_init(void);
extern void initdata_run_probe_init(void);
#ifdef __cplusplus
}
#endif
#endif
