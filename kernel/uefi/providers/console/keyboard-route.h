/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_UEFI_CONSOLE_KEYBOARD_ROUTE_H
#define KERNEL_UEFI_CONSOLE_KEYBOARD_ROUTE_H

#include<efi/protocols/simple_text_input_ex.h>
#include<kernel/firmware/efi-domain.h>

/* Called in task context; dispatches a physical keyboard key into the Runtime's standard input. */
extern void efi_console_route_key(efi_domain*domain,const efi_key_data*key);

#endif
