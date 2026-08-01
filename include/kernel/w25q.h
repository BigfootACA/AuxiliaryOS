/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * Winbond W25Q SPI NOR interface
 */

#ifndef _KERNEL_W25Q_H
#define _KERNEL_W25Q_H
#ifdef __cplusplus
extern "C"{
#endif

struct spi_device;
struct mtd_info;

extern struct mtd_info*w25q_get_mtd(struct spi_device*spi);
extern int w25q_register_driver(void);
extern int w25q_unregister_driver(void);
extern int w25q_selftest(void);

#ifdef __cplusplus
}
#endif
#endif
