// SPDX-License-Identifier: LGPL-3.0-or-later
#include "catalog.h"

const struct dpu_irq_regs dpu_irq_banks_legacy[DPU_IRQ_BANK_COUNT] = {
	[DPU_IRQ_TOP0] = {.enable = 0x10, .status = 0x14, .clear = 0x18},
	[DPU_IRQ_TOP2] = {.enable = 0x08, .status = 0x0c, .clear = 0x2c},
};

const struct dpu_irq_regs dpu_irq_banks_intf[DPU_IRQ_BANK_COUNT] = {
	[DPU_IRQ_TOP0] = {.enable = 0x10, .status = 0x14, .clear = 0x18},
	[DPU_IRQ_TOP2] = {.enable = 0x08, .status = 0x0c, .clear = 0x2c},
	[DPU_IRQ_INTF1_TE] = {.enable = 0x35800, .status = 0x35804, .clear = 0x35808},
	[DPU_IRQ_INTF2_TE] = {.enable = 0x36800, .status = 0x36804, .clear = 0x36808},
};

const struct dpu_irq dpu_pp_done_legacy[4] = {
	{DPU_IRQ_TOP0, 8},
	{DPU_IRQ_TOP0, 9},
	{DPU_IRQ_TOP0, 10},
	{DPU_IRQ_TOP0, 11},
};

const struct dpu_irq dpu_pp_rdptr_legacy[4] = {
	{DPU_IRQ_TOP0, 12},
	{DPU_IRQ_TOP0, 13},
	{DPU_IRQ_TOP0, 14},
	{DPU_IRQ_TOP0, 15},
};
