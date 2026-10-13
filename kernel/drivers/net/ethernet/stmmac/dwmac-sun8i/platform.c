/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Allwinner sun8i/sun50i EMAC platform match and registration data. */

#define TAG "dwmac-sun8i"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<platform.h>
#include"../stmmac.h"
#include"sun8i.h"

static const stmmac_platform_data sun8i_h3_platform={
	.ops=&stmmac_sun8i_ops,
	.setup=sun8i_setup,
	.teardown=sun8i_teardown,
	.cleanup=sun8i_cleanup,
	.private=(void*)&sun8i_h3,
};
static const stmmac_platform_data sun8i_v3s_platform={
	.ops=&stmmac_sun8i_ops,
	.setup=sun8i_setup,
	.teardown=sun8i_teardown,
	.cleanup=sun8i_cleanup,
	.private=(void*)&sun8i_v3s,
};
static const stmmac_platform_data sun8i_a83t_platform={
	.ops=&stmmac_sun8i_ops,
	.setup=sun8i_setup,
	.teardown=sun8i_teardown,
	.cleanup=sun8i_cleanup,
	.private=(void*)&sun8i_a83t,
};
static const stmmac_platform_data sun8i_r40_platform={
	.ops=&stmmac_sun8i_ops,
	.setup=sun8i_setup,
	.teardown=sun8i_teardown,
	.cleanup=sun8i_cleanup,
	.private=(void*)&sun8i_r40,
};
static const stmmac_platform_data sun50i_a64_platform={
	.ops=&stmmac_sun8i_ops,
	.setup=sun8i_setup,
	.teardown=sun8i_teardown,
	.cleanup=sun8i_cleanup,
	.private=(void*)&sun50i_a64,
};
static const stmmac_platform_data sun50i_h6_platform={
	.ops=&stmmac_sun8i_ops,
	.setup=sun8i_setup,
	.teardown=sun8i_teardown,
	.cleanup=sun8i_cleanup,
	.private=(void*)&sun50i_h6,
};
static const stmmac_platform_data sun50i_h616_emac1_platform={
	.ops=&stmmac_sun8i_ops,
	.setup=sun8i_setup,
	.teardown=sun8i_teardown,
	.cleanup=sun8i_cleanup,
	.private=(void*)&sun50i_h616_emac1,
};

static of_match sun8i_dwmac_of_match[]={
	{"allwinner,sun8i-h3-emac",&sun8i_h3_platform},
	{"allwinner,sun8i-v3s-emac",&sun8i_v3s_platform},
	{"allwinner,sun8i-a83t-emac",&sun8i_a83t_platform},
	{"allwinner,sun8i-r40-gmac",&sun8i_r40_platform},
	{"allwinner,sun50i-a64-emac",&sun50i_a64_platform},
	{"allwinner,sun50i-h6-emac",&sun50i_h6_platform},
	{"allwinner,sun50i-h616-emac1",&sun50i_h616_emac1_platform},
	{NULL,NULL},
};

static int sun8i_dwmac_probe(device*dev){
	const stmmac_platform_data*plat=dev&&dev->of.match?
		dev->of.match->data:NULL;
	return stmmac_probe(dev,plat);
}

static driver sun8i_dwmac_driver={
	.id="dwmac-sun8i",
	.name="Allwinner sun8i DesignWare Ethernet MAC",
	.type=DRIVER_NET,
	.data_size=sizeof(stmmac_priv),
	.probe=sun8i_dwmac_probe,
	.remove=stmmac_remove,
	.of=sun8i_dwmac_of_match,
	.features={
		.mmio=true,
		.translatable=true,
		.irq=true,
	},
};

REGISTER_DRIVER(sun8i_dwmac_driver);
