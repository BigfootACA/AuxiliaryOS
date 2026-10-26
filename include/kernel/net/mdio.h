/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_MDIO_H
#define _KERNEL_MDIO_H
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<kernel/core/fdt.h>
#include<kernel/core/atomic.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/of.h>

#define PHY_MAX_ADDR 32
#define MDIO_NAME_LEN 32
#define MDIO_ID_LEN 64
#define MDIO_DEVAD_NONE (-1)

#define MDIO_MMD_PMAPMD 1
#define MDIO_DEVID1     2
#define MDIO_DEVID2     3
#define MDIO_DEVS1      5
#define MDIO_DEVS2      6

struct device;
struct phy_device;
typedef struct mii_bus mii_bus;

struct mii_bus{
	mutex lock;
	/* Serializes registration teardown without blocking MDIO transactions
	 * needed while PHY workers are being stopped. */
	mutex lifecycle_lock;
	atomic_t refs;
	struct device*parent;
	void*private;
	char name[MDIO_NAME_LEN];
	char id[MDIO_ID_LEN];
	uint32_t phy_mask;
	of_node of_node;
	int(*read)(mii_bus*bus,int addr,int reg);
	int(*write)(mii_bus*bus,int addr,int reg,uint16_t value);
	int(*read_c45)(mii_bus*bus,int addr,int devad,uint16_t reg);
	int(*write_c45)(mii_bus*bus,int addr,int devad,uint16_t reg,uint16_t value);
	int(*reset)(mii_bus*bus);
	struct phy_device*phy_map[PHY_MAX_ADDR];
	mii_bus*next;
	bool registered;
	bool registering;
	bool unregistering;
};

extern mii_bus*mdiobus_alloc(void);
extern mii_bus*mdiobus_get(mii_bus*bus);
extern void mdiobus_put(mii_bus*bus);
extern void mdiobus_free(mii_bus*bus);
extern int mdiobus_register(mii_bus*bus);
/* Failed PHY teardown leaves the bus/map ownership intact or resumable. */
extern int mdiobus_unregister(mii_bus*bus);
extern int mdiobus_read(mii_bus*bus,int addr,int reg);
extern int mdiobus_write(mii_bus*bus,int addr,int reg,uint16_t value);
extern int mdiobus_read_c45(mii_bus*bus,int addr,int devad,uint16_t reg);
extern int mdiobus_write_c45(
	mii_bus*bus,int addr,int devad,uint16_t reg,uint16_t value
);
extern int mdiobus_read_mmd_indirect(mii_bus*bus,int addr,int devad,uint16_t reg);
extern int mdiobus_write_mmd_indirect(
	mii_bus*bus,int addr,int devad,uint16_t reg,uint16_t value
);
extern int mdiobus_modify(
	mii_bus*bus,int addr,int reg,uint16_t clear,uint16_t set
);
extern mii_bus*mdiobus_find(const char*id);
extern struct phy_device*mdiobus_find_phy_by_node_on_bus(
	mii_bus*bus,const of_node*node
);
extern struct phy_device*mdiobus_find_phy_by_node(const of_node*node);
extern struct phy_device*mdiobus_get_single_phy(mii_bus*bus);

#endif
