/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_NET_PHY_H
#define _KERNEL_NET_PHY_H
#include<defines.h>
#include<assert.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/fdt.h>
#include<kernel/core/atomic.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/irq.h>
#include<kernel/core/of.h>
#include<kernel/core/initdata.h>
#include<kernel/net/mdio.h>

#define SPEED_UNKNOWN 0
#define SPEED_10 10
#define SPEED_100 100
#define SPEED_1000 1000
#define SPEED_2500 2500
#define SPEED_5000 5000
#define SPEED_10000 10000

#define DUPLEX_HALF 0
#define DUPLEX_FULL 1
#define DUPLEX_UNKNOWN (-1)

#define PHY_FEATURE_10       BIT(0)
#define PHY_FEATURE_100      BIT(1)
#define PHY_FEATURE_1000     BIT(2)
#define PHY_FEATURE_2500     BIT(3)
#define PHY_FEATURE_5000     BIT(4)
#define PHY_FEATURE_10000    BIT(5)
#define PHY_FEATURE_PAUSE    BIT(6)
#define PHY_FEATURE_ASYM     BIT(7)
#define PHY_FEATURE_GBIT \
	(PHY_FEATURE_10|PHY_FEATURE_100|PHY_FEATURE_1000|PHY_FEATURE_PAUSE|PHY_FEATURE_ASYM)

typedef enum phy_interface{
	PHY_INTERFACE_MODE_NA,
	PHY_INTERFACE_MODE_INTERNAL,
	PHY_INTERFACE_MODE_MII,
	PHY_INTERFACE_MODE_GMII,
	PHY_INTERFACE_MODE_SGMII,
	PHY_INTERFACE_MODE_TBI,
	PHY_INTERFACE_MODE_REVMII,
	PHY_INTERFACE_MODE_RMII,
	PHY_INTERFACE_MODE_REVRMII,
	PHY_INTERFACE_MODE_RGMII,
	PHY_INTERFACE_MODE_RGMII_ID,
	PHY_INTERFACE_MODE_RGMII_RXID,
	PHY_INTERFACE_MODE_RGMII_TXID,
	PHY_INTERFACE_MODE_RTBI,
	PHY_INTERFACE_MODE_SMII,
	PHY_INTERFACE_MODE_XGMII,
	PHY_INTERFACE_MODE_XLGMII,
	PHY_INTERFACE_MODE_MOCA,
	PHY_INTERFACE_MODE_PSGMII,
	PHY_INTERFACE_MODE_QSGMII,
	PHY_INTERFACE_MODE_TRGMII,
	PHY_INTERFACE_MODE_100BASEX,
	PHY_INTERFACE_MODE_1000BASEX,
	PHY_INTERFACE_MODE_2500BASEX,
	PHY_INTERFACE_MODE_5GBASER,
	PHY_INTERFACE_MODE_RXAUI,
	PHY_INTERFACE_MODE_XAUI,
	PHY_INTERFACE_MODE_10GBASER,
	PHY_INTERFACE_MODE_25GBASER,
	PHY_INTERFACE_MODE_USXGMII,
	PHY_INTERFACE_MODE_10GKR,
	PHY_INTERFACE_MODE_QUSGMII,
	PHY_INTERFACE_MODE_1000BASEKX,
	PHY_INTERFACE_MODE_10G_QXGMII,
	PHY_INTERFACE_MODE_50GBASER,
	PHY_INTERFACE_MODE_LAUI,
	PHY_INTERFACE_MODE_100GBASEP,
	PHY_INTERFACE_MODE_MIILITE,
	PHY_INTERFACE_MODE_MAX,
}phy_interface_t;

struct net_device;
struct device;
typedef struct task task;
typedef struct phy_device phy_device;
typedef struct phy_driver phy_driver;

struct phy_driver{
	const char*name;
	uint32_t phy_id;
	uint32_t phy_id_mask;
	uint64_t features;
	bool(*match)(phy_device*phydev);
	/* Probe returns zero or negative errno, like MDIO operations. */
	int(*probe)(phy_device*phydev);
	void(*remove)(phy_device*phydev);
	int(*soft_reset)(phy_device*phydev);
	int(*config_init)(phy_device*phydev);
	int(*config_aneg)(phy_device*phydev);
	int(*read_status)(phy_device*phydev);
	int(*config_intr)(phy_device*phydev,bool enable);
	int(*handle_interrupt)(phy_device*phydev);
	int(*suspend)(phy_device*phydev);
	int(*resume)(phy_device*phydev);
	phy_driver*next;
	unsigned users;
	bool registered;
	bool fallback;
};

struct phy_device{
	mutex lock;
	spinlock state_lock;
	wait_queue state_wait;
	atomic_t refs;
	struct device*dev;
	mii_bus*bus;
	phy_driver*drv;
	struct net_device*attached_dev;
	void(*adjust_link)(struct net_device*dev,phy_device*phydev);
	void*adjust_link_data;
	void*private;
	of_node of_node;
	uint32_t phy_id;
	uint32_t c45_devices;
	uint64_t supported;
	uint64_t advertising;
	int addr;
	int speed;
	int duplex;
	phy_interface_t interface;
	unsigned irq;
	irq_type irq_type;
	bool link;
	bool pause;
	bool asym_pause;
	bool autoneg;
	bool autoneg_complete;
	bool is_c45;
	bool fixed;
	bool started;
	bool stopping;
	bool disconnecting;
	bool suspended;
	bool irq_registered;
	bool interrupts_enabled;
	bool irq_pending;
	task*state_task;
};

extern int phy_driver_register(phy_driver*driver);

typedef struct phy_driver_registration{
	phy_driver*driver;
	void(*prepare)(phy_driver*driver);
}phy_driver_registration;

#define REGISTER_PHY_DRIVER(_name,_prepare) \
	static const phy_driver_registration _phy_reg_##_name={ \
		.driver=&_name, \
		.prepare=(_prepare), \
	}; \
	INITDATA(phy_driver_##_name,INITDATA_PHY_DRIVER,&_phy_reg_##_name)
extern int phy_driver_unregister(phy_driver*driver);
extern phy_device*phy_device_create(mii_bus*bus,int addr,uint32_t phy_id);
extern phy_device*phy_device_get(phy_device*phydev);
extern void phy_device_put(phy_device*phydev);
/* Teardown failures leave the caller's ownership reference intact. */
extern int phy_device_free(phy_device*phydev);
extern int phy_read(phy_device*phydev,int reg);
extern int phy_write(phy_device*phydev,int reg,uint16_t value);
extern int phy_modify(phy_device*phydev,int reg,uint16_t clear,uint16_t set);
extern int phy_read_mmd(phy_device*phydev,int devad,uint16_t reg);
extern int phy_write_mmd(phy_device*phydev,int devad,uint16_t reg,uint16_t value);
extern int phy_modify_mmd(
	phy_device*phydev,int devad,uint16_t reg,uint16_t clear,uint16_t set
);
extern int genphy_soft_reset(phy_device*phydev);
extern int genphy_config_aneg(phy_device*phydev);
extern int genphy_read_status(phy_device*phydev);
extern int genphy_c45_soft_reset(phy_device*phydev);
extern int genphy_c45_config_aneg(phy_device*phydev);
extern int genphy_c45_read_status(phy_device*phydev);
extern int genphy_c45_read_devices(phy_device*phydev,uint32_t*devices);
extern int genphy_suspend(phy_device*phydev);
extern int genphy_resume(phy_device*phydev);
extern int phy_connect_direct(
	struct net_device*dev,phy_device*phydev,
	void(*adjust_link)(struct net_device*,phy_device*),phy_interface_t interface
);
extern int phy_disconnect(phy_device*phydev);
extern phy_device*of_phy_connect(
	struct device*mac,struct net_device*dev,mii_bus*bus,
	void(*adjust_link)(struct net_device*,phy_device*)
);
extern phy_device *of_phy_connect_node(
	const of_node *firmware, struct net_device *dev, mii_bus *bus,
	void (*adjust_link)(struct net_device *, phy_device *)
);
extern int phy_start(phy_device*phydev);
extern int phy_stop(phy_device*phydev);
extern int phy_suspend(phy_device*phydev);
extern int phy_resume(phy_device*phydev);
extern void phy_trigger_machine(phy_device*phydev);
extern phy_interface_t phy_interface_by_name(const char*name);
extern const char*phy_interface_name(phy_interface_t interface);
extern phy_device*fixed_phy_create(
	struct net_device*dev,int speed,bool full_duplex,bool pause,bool asym_pause,
	void(*adjust_link)(struct net_device*,phy_device*)
);

#endif
