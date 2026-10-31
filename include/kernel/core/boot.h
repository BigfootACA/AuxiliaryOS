#ifndef _KERNEL_BOOT_H
#define _KERNEL_BOOT_H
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
extern void boot_serial_init(void);
extern void boot_serial_report_probe_failure(struct device*dev,int error);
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
