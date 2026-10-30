/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_TTY_NS16550_H
#define KERNEL_TTY_NS16550_H
#include<stdint.h>
typedef struct device device;
extern int ns16550_register_pio(uint16_t base,unsigned irq);
extern device*ns16550_registered_pio(void);
extern int ns16550_register_mmio(uint64_t base,unsigned irq);
#endif
