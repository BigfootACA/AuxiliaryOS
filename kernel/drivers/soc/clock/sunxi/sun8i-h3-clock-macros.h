/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef _KERNEL_DRIVERS_SOC_CLOCK_SUNXI_SUN8I_H3_CLOCK_MACROS_H
#define _KERNEL_DRIVERS_SOC_CLOCK_SUNXI_SUN8I_H3_CLOCK_MACROS_H

#include "sun8i-h3.h"

#define P1(_p) \
	.parent_count=1, \
	.parents={(_p)}
#define P2(_a,_b) \
	.parent_count=2, \
	.parents={(_a),(_b)}
#define P3(_a,_b,_c) \
	.parent_count=3, \
	.parents={(_a),(_b),(_c)}
#define P4(_a,_b,_c,_d) \
	.parent_count=4, \
	.parents={(_a),(_b),(_c),(_d)}
#define GATE(_id,_name,_reg,_bit,_parent) \
	[_id]={ \
		.name=(_name), \
		.kind=SUNXI_CCU_GATE, \
		.reg=(_reg), \
		.gate=BIT(_bit), \
		P1(_parent) \
	}
#define FACTOR(_id,_name,_parent,_mult,_div,_flags) \
	[_id]={ \
		.name=(_name), \
		.kind=SUNXI_CCU_FIXED_FACTOR, \
		.fixed_mult=(_mult), \
		.fixed_div=(_div), \
		.flags=(_flags), \
		P1(_parent) \
	}
#define MOD_MP(_id,_name,_reg,_parents) \
	[_id]={ \
		.name=(_name), \
		.kind=SUNXI_CCU_MP, \
		.reg=(_reg), \
		.gate=BIT(31), \
		.m=SUNXI_CCU_FIELD(0,4), \
		.p=SUNXI_CCU_FIELD(16,2), \
		.mux_shift=24, \
		.mux_width=2, \
		_parents \
	}

#endif
