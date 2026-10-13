#ifndef KERNEL_DRIVERS_NET_ETHERNET_BROADCOM_GENET_BCMGENET_PRIVATE_H
#define KERNEL_DRIVERS_NET_ETHERNET_BROADCOM_GENET_BCMGENET_PRIVATE_H

#define TAG "bcmgenet"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<net/if_arp.h>
#include<linux/if_ether.h>
#include<kernel/core/fdt.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/irq.h>
#include<kernel/core/of.h>
#include<kernel/core/driver.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/soc/dma.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/net/netdevice.h>
#include<kernel/net/ethernet.h>
#include<kernel/soc/clock.h>
#include<platform.h>
#include "../bcmgenet.h"

#define GENET_MAX_FRAME (1500U+14U+4U+6U+4U+8U)
#define GENET_MDIO_POLLS 100000U

extern const bcmgenet_plat_data bcmgenet_v1_data;
extern const bcmgenet_plat_data bcmgenet_v2_data;
extern const bcmgenet_plat_data bcmgenet_v3_data;
extern const bcmgenet_plat_data bcmgenet_v4_data;
extern const bcmgenet_plat_data bcmgenet_v5_data;
extern const bcmgenet_plat_data bcm2711_data;
extern const bcmgenet_plat_data bcm7712_data;

extern uint32_t genet_read(bcmgenet_priv*p,uint32_t off);
extern void genet_write(bcmgenet_priv*p,uint32_t off,uint32_t val);
extern uint32_t umac_read(bcmgenet_priv*p,uint32_t off);
extern void umac_write(bcmgenet_priv*p,uint32_t off,uint32_t val);
extern uint32_t ext_read(bcmgenet_priv*p,uint32_t off);
extern void ext_write(bcmgenet_priv*p,uint32_t off,uint32_t val);
extern uint32_t ring_base(bcmgenet_priv*p,bool tx);
extern uint32_t ring_reg(bcmgenet_priv*p,bool tx,uint8_t off);
extern uint32_t dma_global(bcmgenet_priv*p,bool tx,uint8_t off);
extern uint8_t*descriptor(bcmgenet_priv*p,bool tx,unsigned index);
extern void descriptor_address(bcmgenet_priv*p,bool tx,unsigned index,dma_addr_t dma);
extern void descriptor_status(bcmgenet_priv*p,bool tx,unsigned index,uint32_t status);
extern int bcmgenet_mdio_register(bcmgenet_priv*p);
extern int bcmgenet_mdio_unregister(bcmgenet_priv*p);
extern int bcmgenet_alloc_buffers(bcmgenet_priv*p);
extern void bcmgenet_free_buffers(bcmgenet_priv*p);
extern void bcmgenet_intr_disable(bcmgenet_priv*p);
extern void bcmgenet_mac_address(bcmgenet_priv*p,const uint8_t mac[6]);
extern void bcmgenet_umac_init(bcmgenet_priv*p);
extern void bcmgenet_dma_disable(bcmgenet_priv*p);
extern void bcmgenet_dma_init(bcmgenet_priv*p);
extern void bcmgenet_tx_reclaim_locked(bcmgenet_priv*p);
extern void bcmgenet_rx_process(bcmgenet_priv*p);
extern void bcmgenet_wait_rx_idle(bcmgenet_priv*p);

extern bool bcmgenet_irq0(unsigned irq,void*arg);
extern bool bcmgenet_irq1(unsigned irq,void*arg);
extern int bcmgenet_probe(device*device);

#endif
