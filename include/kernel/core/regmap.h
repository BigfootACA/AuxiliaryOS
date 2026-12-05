/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _KERNEL_REGMAP_H
#define _KERNEL_REGMAP_H
#ifdef __cplusplus
extern "C"{
#endif

typedef struct device device;
typedef union of_node of_node;
typedef struct regmap regmap;
typedef struct regmap_bus regmap_bus;
typedef struct regmap_config regmap_config;

#if defined(HAVE_uint8_t)&&defined(HAVE_uint32_t)&&defined(HAVE_size_t)&&\
	defined(HAVE_bool)&&defined(HAVE_mutex)&&defined(HAVE_device)
struct regmap_bus{
	int(*read)(void*context,uint32_t reg,uint32_t*value);
	int(*write)(void*context,uint32_t reg,uint32_t value);
};

struct regmap_config{
	unsigned reg_bits;
	unsigned val_bits;
	unsigned reg_stride;
	uint32_t max_register;
	bool use_single_read;
	bool use_single_write;
	bool fast_io;
};

struct regmap{
	device*dev;
	const regmap_bus*bus;
	void*context;
	uint8_t*mmio;
	size_t mmio_size;
	regmap_config config;
	mutex lock;
	spinlock fast_lock;
	bool fast;
	regmap*next;
	bool registered;
};

extern regmap*regmap_init(
	device*dev,const regmap_bus*bus,void*context,const regmap_config*config
);
extern regmap*regmap_init_mmio(
	device*dev,void*base,size_t size,const regmap_config*config
);
extern int regmap_exit(regmap*map);
extern int regmap_read(regmap*map,uint32_t reg,uint32_t*value);
extern int regmap_write(regmap*map,uint32_t reg,uint32_t value);
extern int regmap_update_bits(
	regmap*map,uint32_t reg,uint32_t mask,uint32_t value
);
extern int regmap_write_bits(regmap *map, uint32_t reg, uint32_t mask, uint32_t value);
extern int regmap_set_bits(regmap*map,uint32_t reg,uint32_t bits);
extern int regmap_clear_bits(regmap*map,uint32_t reg,uint32_t bits);
extern int regmap_bulk_read(regmap*map,uint32_t reg,void*values,size_t count);
extern int regmap_bulk_write(
	regmap*map,uint32_t reg,const void*values,size_t count
);
extern regmap*regmap_lookup_by_device(device*dev);
extern regmap*syscon_node_to_regmap(of_node*node);
extern regmap*syscon_regmap_lookup_by_phandle(
	device*consumer,const char*property
);
#endif

#ifdef __cplusplus
}
#endif
#endif
