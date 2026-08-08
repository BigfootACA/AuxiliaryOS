/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _SYS_REBOOT_H
#define _SYS_REBOOT_H

#define RB_AUTOBOOT      0x01234567
#define RB_HALT_SYSTEM   0xcdef0123
#define RB_ENABLE_CAD    0x89abcdef
#define RB_DISABLE_CAD   0x00000000
#define RB_POWER_OFF     0x4321fedc
#define RB_SW_SUSPEND    0xd000fce2
#define RB_KEXEC         0x45584543

#ifdef USER
extern int reboot(int command);
extern int reboot_with_arg(int command,const char*argument);
#endif

#endif
