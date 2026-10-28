/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_KERNEL_TEST_H
#define KERNEL_KERNEL_TEST_H

#include<stdbool.h>
#include<stdint.h>
#include<stddef.h>

/* With kernel_only_test the run ends before userspace: powers off and returns true. */
extern bool kernel_test_kernel_only(void);
/* A test run that panics before timers and reboot notifiers are ready. */
extern bool kernel_test_early_panic(void);
/*
 * The test an automated run asks init for on the command line: fills
 * argv[1] and argv[2] (argv has room for count entries, the last left NULL),
 * names it in *mode for the log, and says whether the machine powers off
 * once init is done.
 */
extern bool kernel_test_init_args(char*argv[],size_t count,const char**mode);
/* After a test run's init exited: lets what it forked drain, then powers off. */
extern void kernel_test_power_off(void);

#endif
