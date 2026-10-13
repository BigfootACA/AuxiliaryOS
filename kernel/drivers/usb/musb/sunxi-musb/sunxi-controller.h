/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef _KERNEL_DRIVERS_USB_MUSB_SUNXI_CONTROLLER_H
#define _KERNEL_DRIVERS_USB_MUSB_SUNXI_CONTROLLER_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/mm/memory.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/irq.h>
#include<kernel/soc/phy.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/time/timer.h>
#include<kernel/usb/usb.h>
#include<platform.h>
#include"../musb.h"

#define SUNXI_MUSB_FIFO_SIZE_CODE_512 6U
#define SUNXI_MUSB_FIFO_ADDRESS_UNIT  8U
#define SUNXI_MUSB_FIFO_RAM_BYTES     8192U
#define SUNXI_MUSB_SRAM_ROUTE_REG     0x04U
#define SUNXI_MUSB_SRAM_ROUTE_USB     BIT(0)
#define SUNXI_MUSB_FATAL_INTERRUPTS   (MUSB_INTR_DISCONNECT|\
	MUSB_INTR_VBUSERROR|MUSB_INTR_BABBLE)

extern const char*const sunxi_musb_phy_names[1];
extern void sunxi_musb_ack_hardware(sunxi_musb*musb);
extern int sunxi_musb_irq_register(sunxi_musb*musb);
extern int sunxi_musb_irq_release(sunxi_musb*musb);
extern int sunxi_musb_sram_claim(sunxi_musb*musb);
extern int sunxi_musb_sram_release(sunxi_musb*musb);
extern int sunxi_musb_apply_role(sunxi_musb*musb,usb_role role);

#endif
