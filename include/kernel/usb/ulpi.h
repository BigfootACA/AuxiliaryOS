/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_USB_ULPI_H
#define KERNEL_USB_ULPI_H

#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/fdt.h>

typedef struct device device;
typedef struct ulpi ulpi;

typedef struct ulpi_ops{
	int(*read)(void*context,uint8_t address);
	int(*write)(void*context,uint8_t address,uint8_t value);
}ulpi_ops;

/* Register a referenced viewport for one controller.  The optional "ulpi"
 * child identifies the PHY node, but identification remains the PHY driver's
 * job; a child without vendor/product properties is still a valid match. */
extern ulpi*ulpi_register_interface(device*controller,const ulpi_ops*ops,void*context);
/* Fails with EBUSY while a consumer still holds a reference. */
extern int ulpi_unregister_interface(ulpi*interface);
extern ulpi*ulpi_get(device*consumer);
extern ulpi*ulpi_get_by_controller(device*controller);
extern void ulpi_put(ulpi*interface);
extern int ulpi_read(ulpi*interface,uint8_t address);
extern int ulpi_write(ulpi*interface,uint8_t address,uint8_t value);
extern unsigned ulpi_refcount(const ulpi*interface);
extern fdt ulpi_of_fdt(const ulpi*interface);
extern int ulpi_of_node(const ulpi*interface);

#endif
