/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Rockchip CRU description and registration helpers.
 *
 * The descriptor layout and macros intentionally follow Linux mainline so
 * that the SoC clock tables can be kept mechanically comparable to Linux.
 */

#ifndef _KERNEL_DRIVERS_CLOCK_ROCKCHIP_H
#define _KERNEL_DRIVERS_CLOCK_ROCKCHIP_H

#include<defines.h>
#include<assert.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/soc/clock.h>

#define __initdata
#define __initconst

/* Common clock flags not represented by the small generic clock API. */
#define CLK_IGNORE_UNUSED          BIT(8)
#define CLK_GET_RATE_NOCACHE       BIT(9)
#define CLK_SET_RATE_NO_REPARENT   BIT(10)
#define CLK_OPS_PARENT_ENABLE      BIT(11)
#define CLK_IS_CRITICAL            BIT(12)

/* Component-local flags. */
#define CLK_MUX_HIWORD_MASK        BIT(2)
#define CLK_MUX_READ_ONLY          BIT(3)
#define CLK_DIVIDER_HIWORD_MASK    BIT(3)
#define CLK_DIVIDER_READ_ONLY      BIT(5)
#define CLK_GATE_HIWORD_MASK       BIT(4)

#define ROCKCHIP_PLL_SYNC_RATE     BIT(0)
#define ROCKCHIP_PLL_FIXED_MODE    BIT(1)

#define PNAME(_name) static const char *const _name[]
#define HIWORD_UPDATE(_value,_mask,_shift) \
	((((uint32_t)(_value)&(uint32_t)(_mask))<<(_shift))|\
	((uint32_t)(_mask)<<((_shift)+16)))

enum rockchip_grf_type{
	grf_type_sys=0,
};

enum rockchip_clk_branch_type{
	branch_composite,
	branch_mux,
	branch_grf_mux,
	branch_divider,
	branch_fraction_divider,
	branch_gate,
	branch_linked_gate,
	branch_mmc,
	branch_factor,
	branch_half_divider,
};

struct rockchip_clk_branch{
	unsigned id;
	enum rockchip_clk_branch_type branch_type;
	const char*name;
	const char*const*parent_names;
	u8 num_parents;
	unsigned long flags;
	int muxdiv_offset;
	u8 mux_shift;
	u8 mux_width;
	u8 mux_flags;
	u32*mux_table;
	int div_offset;
	u8 div_shift;
	u8 div_width;
	u8 div_flags;
	int gate_offset;
	u8 gate_shift;
	u8 gate_flags;
	unsigned linked_clk_id;
	enum rockchip_grf_type grf_type;
	struct rockchip_clk_branch*child;
};

#define COMPOSITE(_id,cname,pnames,f,mo,ms,mw,mf,ds,dw,df,go,gs,gf) { \
	.id=(_id),\
	.branch_type=branch_composite,\
	.name=(cname),\
	.parent_names=(pnames),\
	.num_parents=ARRAY_SIZE(pnames),\
	.flags=(f),\
	.muxdiv_offset=(mo),\
	.mux_shift=(ms),\
	.mux_width=(mw),\
	.mux_flags=(mf),\
	.div_offset=-1,\
	.div_shift=(ds),\
	.div_width=(dw),\
	.div_flags=(df),\
	.gate_offset=(go),\
	.gate_shift=(gs),\
	.gate_flags=(gf) \
}

#define COMPOSITE_NOMUX(_id,cname,pname,f,mo,ds,dw,df,go,gs,gf) { \
	.id=(_id),\
	.branch_type=branch_composite,\
	.name=(cname),\
	.parent_names=(const char*[]){(pname)},\
	.num_parents=1,\
	.flags=(f),\
	.muxdiv_offset=(mo),\
	.div_offset=-1,\
	.div_shift=(ds),\
	.div_width=(dw),\
	.div_flags=(df),\
	.gate_offset=(go),\
	.gate_shift=(gs),\
	.gate_flags=(gf) \
}

#define COMPOSITE_NODIV(_id,cname,pnames,f,mo,ms,mw,mf,go,gs,gf) { \
	.id=(_id),\
	.branch_type=branch_composite,\
	.name=(cname),\
	.parent_names=(pnames),\
	.num_parents=ARRAY_SIZE(pnames),\
	.flags=(f),\
	.muxdiv_offset=(mo),\
	.mux_shift=(ms),\
	.mux_width=(mw),\
	.mux_flags=(mf),\
	.div_offset=-1,\
	.gate_offset=(go),\
	.gate_shift=(gs),\
	.gate_flags=(gf) \
}

#define COMPOSITE_FRACMUX(_id,cname,pname,f,mo,df,go,gs,gf,ch) { \
	.id=(_id),\
	.branch_type=branch_fraction_divider,\
	.name=(cname),\
	.parent_names=(const char*[]){(pname)},\
	.num_parents=1,\
	.flags=(f),\
	.muxdiv_offset=(mo),\
	.div_offset=-1,\
	.div_shift=16,\
	.div_width=16,\
	.div_flags=(df),\
	.gate_offset=(go),\
	.gate_shift=(gs),\
	.gate_flags=(gf),\
	.child=(ch) \
}

#define COMPOSITE_HALFDIV(_id,cname,pnames,f,mo,ms,mw,mf,ds,dw,df,go,gs,gf) { \
	.id=(_id),\
	.branch_type=branch_half_divider,\
	.name=(cname),\
	.parent_names=(pnames),\
	.num_parents=ARRAY_SIZE(pnames),\
	.flags=(f),\
	.muxdiv_offset=(mo),\
	.mux_shift=(ms),\
	.mux_width=(mw),\
	.mux_flags=(mf),\
	.div_offset=-1,\
	.div_shift=(ds),\
	.div_width=(dw),\
	.div_flags=(df),\
	.gate_offset=(go),\
	.gate_shift=(gs),\
	.gate_flags=(gf) \
}

#define MUX(_id,cname,pnames,f,o,s,w,mf) { \
	.id=(_id),\
	.branch_type=branch_mux,\
	.name=(cname),\
	.parent_names=(pnames),\
	.num_parents=ARRAY_SIZE(pnames),\
	.flags=(f),\
	.muxdiv_offset=(o),\
	.mux_shift=(s),\
	.mux_width=(w),\
	.mux_flags=(mf),\
	.div_offset=-1,\
	.gate_offset=-1 \
}

#define MUXGRF(_id,cname,pnames,f,o,s,w,mf,gt) { \
	.id=(_id),\
	.branch_type=branch_grf_mux,\
	.name=(cname),\
	.parent_names=(pnames),\
	.num_parents=ARRAY_SIZE(pnames),\
	.flags=(f),\
	.muxdiv_offset=(o),\
	.mux_shift=(s),\
	.mux_width=(w),\
	.mux_flags=(mf),\
	.div_offset=-1,\
	.gate_offset=-1,\
	.grf_type=(gt) \
}

#define DIV(_id,cname,pname,f,o,s,w,df) { \
	.id=(_id),\
	.branch_type=branch_divider,\
	.name=(cname),\
	.parent_names=(const char*[]){(pname)},\
	.num_parents=1,\
	.flags=(f),\
	.muxdiv_offset=(o),\
	.div_offset=-1,\
	.div_shift=(s),\
	.div_width=(w),\
	.div_flags=(df),\
	.gate_offset=-1 \
}

#define GATE(_id,cname,pname,f,o,b,gf) { \
	.id=(_id),\
	.branch_type=branch_gate,\
	.name=(cname),\
	.parent_names=(const char*[]){(pname)},\
	.num_parents=1,\
	.flags=(f),\
	.div_offset=-1,\
	.gate_offset=(o),\
	.gate_shift=(b),\
	.gate_flags=(gf) \
}

#define GATE_LINK(_id,cname,pname,linked,f,o,b,gf) { \
	.id=(_id),\
	.branch_type=branch_linked_gate,\
	.name=(cname),\
	.parent_names=(const char*[]){(pname)},\
	.num_parents=1,\
	.flags=(f),\
	.div_offset=-1,\
	.gate_offset=(o),\
	.gate_shift=(b),\
	.gate_flags=(gf),\
	.linked_clk_id=(linked) \
}

#define MMC(_id,cname,pname,o,s) { \
	.id=(_id),\
	.branch_type=branch_mmc,\
	.name=(cname),\
	.parent_names=(const char*[]){(pname)},\
	.num_parents=1,\
	.muxdiv_offset=(o),\
	.div_offset=-1,\
	.div_shift=(s),\
	.gate_offset=-1 \
}

#define FACTOR(_id,cname,pname,f,mul,div) { \
	.id=(_id),\
	.branch_type=branch_factor,\
	.name=(cname),\
	.parent_names=(const char*[]){(pname)},\
	.num_parents=1,\
	.flags=(f),\
	.div_offset=-1,\
	.div_shift=(mul),\
	.div_width=(div),\
	.gate_offset=-1 \
}

enum rockchip_pll_type{
	pll_rk3036,
	pll_rk3066,
	pll_rk3328,
	pll_rk3399,
	pll_rk3588,
	pll_rk3588_core,
	pll_rk3588_ddr,
};

struct rockchip_pll_rate_table{
	unsigned long rate;
	union{
		struct{
			unsigned fbdiv;
			unsigned postdiv1;
			unsigned refdiv;
			unsigned postdiv2;
			unsigned dsmpd;
			unsigned frac;
		};
		struct{
			unsigned m;
			unsigned p;
			unsigned s;
			unsigned k;
		};
	};
};

#define RK3036_PLL_RATE(_rate,_refdiv,_fbdiv,_postdiv1,_postdiv2,_dsmpd,_frac) { \
	.rate=(_rate##U),\
	.fbdiv=(_fbdiv),\
	.postdiv1=(_postdiv1),\
	.refdiv=(_refdiv),\
	.postdiv2=(_postdiv2),\
	.dsmpd=(_dsmpd),\
	.frac=(_frac) \
}

#define RK3588_PLL_RATE(_rate,_p,_m,_s,_k) {.rate=(_rate##U),.p=(_p),.m=(_m),.s=(_s),.k=(_k)}

struct rockchip_pll_clock{
	unsigned id;
	const char*name;
	const char*const*parent_names;
	u8 num_parents;
	unsigned long flags;
	int con_offset;
	int mode_offset;
	int mode_shift;
	int lock_shift;
	enum rockchip_pll_type type;
	u8 pll_flags;
	struct rockchip_pll_rate_table*rate_table;
};

#define PLL(_type,_id,_name,_pnames,_flags,_con,_mode,_mshift,_lshift,_pflags,_rates) { \
	.id=(_id),\
	.type=(_type),\
	.name=(_name),\
	.parent_names=(_pnames),\
	.num_parents=ARRAY_SIZE(_pnames),\
	.flags=CLK_GET_RATE_NOCACHE|(_flags),\
	.con_offset=(_con),\
	.mode_offset=(_mode),\
	.mode_shift=(_mshift),\
	.lock_shift=(_lshift),\
	.pll_flags=(_pflags),\
	.rate_table=(_rates) \
}

#define ROCKCHIP_CPUCLK_NUM_DIVIDERS 6
#define ROCKCHIP_CPUCLK_MAX_CORES 4

struct rockchip_cpuclk_clksel{
	int reg;
	u32 val;
};

struct rockchip_cpuclk_rate_table{
	unsigned long prate;
	struct rockchip_cpuclk_clksel divs[ROCKCHIP_CPUCLK_NUM_DIVIDERS];
	struct rockchip_cpuclk_clksel pre_muxs[ROCKCHIP_CPUCLK_NUM_DIVIDERS];
	struct rockchip_cpuclk_clksel post_muxs[ROCKCHIP_CPUCLK_NUM_DIVIDERS];
};

struct rockchip_cpuclk_reg_data{
	int core_reg[ROCKCHIP_CPUCLK_MAX_CORES];
	u8 div_core_shift[ROCKCHIP_CPUCLK_MAX_CORES];
	u32 div_core_mask[ROCKCHIP_CPUCLK_MAX_CORES];
	int num_cores;
	int mux_core_reg;
	u8 mux_core_alt;
	u8 mux_core_main;
	u8 mux_core_shift;
	u32 mux_core_mask;
};

typedef struct rk_cpu_clock_desc{
	unsigned id;
	const char*name;
	const char*const*parent_names;
	unsigned num_parents;
	const struct rockchip_cpuclk_reg_data*reg_data;
	const struct rockchip_cpuclk_rate_table*rates;
	unsigned rate_count;
}rk_cpu_clock_desc;

typedef struct rk_branch_group{
	const struct rockchip_clk_branch*branches;
	unsigned count;
}rk_branch_group;

typedef struct rk_soc_data{
	const struct rockchip_pll_clock*plls;
	unsigned pll_count;
	const struct rockchip_clk_branch*branches;
	unsigned branch_count;
	const struct rockchip_clk_branch*late_branches;
	unsigned late_branch_count;
	const rk_branch_group*branch_groups;
	unsigned branch_group_count;
	const rk_branch_group*late_branch_groups;
	unsigned late_branch_group_count;
	const rk_cpu_clock_desc*cpu_clocks;
	unsigned cpu_clock_count;
	const char*const*critical_clocks;
	unsigned critical_clock_count;
	unsigned num_clocks;
	uint32_t reset_base;
	unsigned reset_count;
	const int*reset_lut;
	unsigned reset_lut_count;
	int (*reset_lookup)(uint32_t id,uint32_t*offset);
	uint64_t minimum_size;
}rk_soc_data;

/* Register layout shared with the Linux Rockchip tables. */
#define RK2928_PLL_CON(_x) ((_x)*0x4)

#define RK3568_PLL_CON(_x) RK2928_PLL_CON(_x)
#define RK3568_MODE_CON0 0xc0
#define RK3568_MISC_CON2 0xcc
#define RK3568_CLKSEL_CON(_x) ((_x)*0x4+0x100)
#define RK3568_CLKGATE_CON(_x) ((_x)*0x4+0x300)
#define RK3568_SOFTRST_CON(_x) ((_x)*0x4+0x400)
#define RK3568_SDMMC0_CON0 0x580
#define RK3568_SDMMC0_CON1 0x584
#define RK3568_SDMMC1_CON0 0x588
#define RK3568_SDMMC1_CON1 0x58c
#define RK3568_SDMMC2_CON0 0x590
#define RK3568_SDMMC2_CON1 0x594
#define RK3568_EMMC_CON0 0x598
#define RK3568_EMMC_CON1 0x59c
#define RK3568_PMU_PLL_CON(_x) RK2928_PLL_CON(_x)
#define RK3568_PMU_MODE_CON0 0x80
#define RK3568_PMU_CLKSEL_CON(_x) ((_x)*0x4+0x100)
#define RK3568_PMU_CLKGATE_CON(_x) ((_x)*0x4+0x180)
#define RK3568_PMU_SOFTRST_CON(_x) ((_x)*0x4+0x200)

#define RK3588_PHP_CRU_BASE 0x08000
#define RK3588_PMU_CRU_BASE 0x30000
#define RK3588_BIGCORE0_CRU_BASE 0x50000
#define RK3588_BIGCORE1_CRU_BASE 0x52000
#define RK3588_DSU_CRU_BASE 0x58000
#define RK3588_PLL_CON(_x) RK2928_PLL_CON(_x)
#define RK3588_MODE_CON0 0x280
#define RK3588_B0_PLL_MODE_CON0 (RK3588_BIGCORE0_CRU_BASE+0x280)
#define RK3588_B1_PLL_MODE_CON0 (RK3588_BIGCORE1_CRU_BASE+0x280)
#define RK3588_LPLL_MODE_CON0 (RK3588_DSU_CRU_BASE+0x280)
#define RK3588_CLKSEL_CON(_x) ((_x)*0x4+0x300)
#define RK3588_CLKGATE_CON(_x) ((_x)*0x4+0x800)
#define RK3588_SOFTRST_CON(_x) ((_x)*0x4+0xa00)
#define RK3588_SDIO_CON0 0xc24
#define RK3588_SDIO_CON1 0xc28
#define RK3588_SDMMC_CON0 0xc30
#define RK3588_SDMMC_CON1 0xc34
#define RK3588_PHP_CLKGATE_CON(_x) ((_x)*0x4+RK3588_PHP_CRU_BASE+0x800)
#define RK3588_PMU_PLL_CON(_x) ((_x)*0x4+RK3588_PHP_CRU_BASE)
#define RK3588_PMU_CLKSEL_CON(_x) ((_x)*0x4+RK3588_PMU_CRU_BASE+0x300)
#define RK3588_PMU_CLKGATE_CON(_x) ((_x)*0x4+RK3588_PMU_CRU_BASE+0x800)
#define RK3588_B0_PLL_CON(_x) ((_x)*0x4+RK3588_BIGCORE0_CRU_BASE)
#define RK3588_BIGCORE0_CLKSEL_CON(_x) ((_x)*0x4+RK3588_BIGCORE0_CRU_BASE+0x300)
#define RK3588_BIGCORE0_CLKGATE_CON(_x) ((_x)*0x4+RK3588_BIGCORE0_CRU_BASE+0x800)
#define RK3588_B1_PLL_CON(_x) ((_x)*0x4+RK3588_BIGCORE1_CRU_BASE)
#define RK3588_BIGCORE1_CLKSEL_CON(_x) ((_x)*0x4+RK3588_BIGCORE1_CRU_BASE+0x300)
#define RK3588_BIGCORE1_CLKGATE_CON(_x) ((_x)*0x4+RK3588_BIGCORE1_CRU_BASE+0x800)
#define RK3588_LPLL_CON(_x) ((_x)*0x4+RK3588_DSU_CRU_BASE)
#define RK3588_DSU_CLKSEL_CON(_x) ((_x)*0x4+RK3588_DSU_CRU_BASE+0x300)
#define RK3588_DSU_CLKGATE_CON(_x) ((_x)*0x4+RK3588_DSU_CRU_BASE+0x800)

struct device;
extern int rk_cru_probe(struct device*dev,const rk_soc_data*soc);

#endif
