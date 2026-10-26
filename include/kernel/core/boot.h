#ifndef _KERNEL_BOOT_H
#define _KERNEL_BOOT_H
#include<stdbool.h>
#ifdef __cplusplus
extern "C"{
#endif
extern void kernel_check_fdt(void);
extern void kernel_main(void);
extern bool kernel_boot_completed(void);
extern void boot_serial_init(void);
extern void platform_cleanup(void);
extern void initdata_run_constructor(void);
extern void initdata_run_task_init(void);
extern void initdata_run_probe_init(void);
#ifdef __cplusplus
}
#endif
#endif
