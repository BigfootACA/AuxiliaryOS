/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _KERNEL_PHY_H
#define _KERNEL_PHY_H
#ifdef __cplusplus
extern "C"{
#endif

typedef struct phy phy;
typedef struct phy_ops phy_ops;
typedef struct phy_provider phy_provider;

typedef enum phy_mode{
	PHY_MODE_INVALID,
	PHY_MODE_HDMI,
	PHY_MODE_MIPI_DPHY,
	PHY_MODE_DP,
}phy_mode;

#if defined(HAVE_device)&&defined(HAVE_uint32_t)&&defined(HAVE_uint64_t)&&defined(HAVE_bool)
struct phy_ops{
	int(*init)(phy*lane);
	void(*exit)(phy*lane);
	int(*power_on)(phy*lane);
	void(*power_off)(phy*lane);
	int(*set_mode)(phy*lane,phy_mode mode,unsigned submode);
	int(*configure)(phy*lane,const void*options);
};

struct phy{
	device*dev;
	const phy_ops*ops;
	void*private;
	uint32_t id;
	unsigned init_count,power_count;
	phy_mode mode;
	bool registered;
};

typedef phy*(*phy_xlate_fn)(
	phy_provider*provider,const uint32_t*args,unsigned count
);

struct phy_provider{
	device*dev;
	phy**phys;
	unsigned count,cells;
	phy_xlate_fn xlate;
	phy_provider*next;
	bool registered;
};

extern int phy_provider_register(phy_provider*provider);
extern int phy_provider_unregister(phy_provider*provider);
extern phy*phy_get(device*consumer,const char*name);
extern phy*phy_get_optional(device*consumer,const char*name);
extern void phy_put(phy*lane);
extern int phy_init(phy*lane);
extern void phy_exit(phy*lane);
extern int phy_power_on(phy*lane);
extern void phy_power_off(phy*lane);
extern int phy_set_mode(phy*lane,phy_mode mode,unsigned submode);
extern int phy_configure(phy*lane,const void*options);
#endif

#ifdef __cplusplus
}
#endif
#endif
