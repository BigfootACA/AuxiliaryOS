// SPDX-License-Identifier: LGPL-3.0-or-later
#include "internal.h"

const struct dpu_irq_regs *dpu_irq_bank(qcom_dpu *dpu, unsigned int bank)
{
	static const struct dpu_irq_regs top0 = {
	    .enable = DPU_TOP_INTR_EN,
	    .status = DPU_TOP_INTR_STATUS,
	    .clear = DPU_TOP_INTR_CLEAR,
	};
	const struct dpu_irq_regs *regs;

	if (!dpu || !dpu->variant)
		return NULL;
	if (!bank || bank >= DPU_IRQ_BANK_COUNT)
		return NULL;
	if (!dpu->variant->irq_banks)
		return bank == DPU_IRQ_TOP0 ? &top0 : NULL;
	regs = &dpu->variant->irq_banks[bank];
	if (!regs->enable || !regs->status || !regs->clear ||
	    ((regs->enable | regs->status | regs->clear) & 3) ||
	    regs->enable > dpu->variant->maximum_offset ||
	    regs->status > dpu->variant->maximum_offset ||
	    regs->clear > dpu->variant->maximum_offset)
		return NULL;
	return regs;
}

bool dpu_irq_valid(qcom_dpu *dpu, struct dpu_irq irq)
{
	return irq.bit < 32 && dpu_irq_bank(dpu, irq.bank);
}

static struct dpu_irq dpu_video_irq(qcom_dpu_pipe *pipe)
{
	const qcom_dpu_variant *variant = pipe->dpu->variant;
	unsigned int bit;

	if (pipe->intf_id >= variant->intf_count)
		return (struct dpu_irq) {0};
	if (variant->intf_vsync)
		return variant->intf_vsync[pipe->intf_id];
	bit = dpu_vsync_bit(pipe->intf_id);
	return bit < 32 ? (struct dpu_irq) {DPU_IRQ_TOP0, bit} : (struct dpu_irq) {0};
}

struct dpu_irq dpu_frame_irq(qcom_dpu_pipe *pipe)
{
	const qcom_dpu_variant *variant = pipe->dpu->variant;
	unsigned int index = (unsigned int)(pipe - pipe->dpu->pipes);

	if (pipe->video_mode)
		return dpu_video_irq(pipe);
	if (index >= variant->pipe_count || !variant->pingpong_done)
		return (struct dpu_irq) {0};
	return variant->pingpong_done[index];
}

struct dpu_irq dpu_vblank_irq(qcom_dpu_pipe *pipe)
{
	const qcom_dpu_variant *variant = pipe->dpu->variant;
	unsigned int index = (unsigned int)(pipe - pipe->dpu->pipes);

	if (pipe->video_mode)
		return dpu_video_irq(pipe);
	if (variant->te_location == DPU_TE_PINGPONG && index < variant->pipe_count &&
	    variant->pingpong_rdptr)
		return variant->pingpong_rdptr[index];
	if (variant->te_location == DPU_TE_INTF && pipe->intf_id < variant->intf_count &&
	    variant->intf_rdptr)
		return variant->intf_rdptr[pipe->intf_id];
	return (struct dpu_irq) {0};
}

struct dpu_irq dpu_underrun_irq(qcom_dpu_pipe *pipe)
{
	const qcom_dpu_variant *variant = pipe->dpu->variant;
	unsigned int bit;

	if (!pipe->video_mode || pipe->intf_id >= variant->intf_count)
		return (struct dpu_irq) {0};
	if (variant->intf_underrun)
		return variant->intf_underrun[pipe->intf_id];
	if (variant->intf_vsync)
		return (struct dpu_irq) {0};
	/* Legacy TOP0 layout places each underrun just below its vsync. */
	bit = dpu_vsync_bit(pipe->intf_id);
	return bit && bit < 32 ? (struct dpu_irq) {DPU_IRQ_TOP0, bit - 1} : (struct dpu_irq) {0};
}

int dpu_irq_collect(qcom_dpu_pipe *pipe, bool frame_only, uint32_t masks[DPU_IRQ_BANK_COUNT])
{
	qcom_dpu_pipe *part = pipe;

	for (unsigned int i = 0; part; i++) {
		struct dpu_irq frame = dpu_frame_irq(part);
		struct dpu_irq vblank = dpu_vblank_irq(part);
		struct dpu_irq underrun = dpu_underrun_irq(part);

		if (!dpu_irq_valid(pipe->dpu, frame) ||
		    (!frame_only && !dpu_irq_valid(pipe->dpu, vblank)))
			return ENOTSUP;
		masks[frame.bank] |= BIT(frame.bit);
		if (!frame_only)
			masks[vblank.bank] |= BIT(vblank.bit);
		if (!frame_only && dpu_irq_valid(pipe->dpu, underrun))
			masks[underrun.bank] |= BIT(underrun.bit);
		part = !i && !pipe->single_intf_split ? pipe->split_peer : NULL;
	}
	return 0;
}

void dpu_irq_clear(qcom_dpu *dpu, const uint32_t masks[DPU_IRQ_BANK_COUNT])
{
	for (unsigned int bank = 1; bank < DPU_IRQ_BANK_COUNT; bank++) {
		const struct dpu_irq_regs *regs = dpu_irq_bank(dpu, bank);

		if (regs && masks[bank])
			dpu_write(dpu, regs->clear, masks[bank]);
	}
}

/* Retire the firmware interrupt that owns the line before our handler exists. */
void dpu_irq_handoff_from_firmware(qcom_dpu *dpu)
{
	bool raised = dpu_read(dpu, DPU_TOP_INTR_STATUS) != 0;

	for (unsigned int bank = 1; bank < DPU_IRQ_BANK_COUNT; bank++) {
		const struct dpu_irq_regs *regs = dpu_irq_bank(dpu, bank);

		if (!regs)
			continue;
		if (dpu_read(dpu, regs->status) & dpu_read(dpu, regs->enable))
			raised = true;
		dpu_write(dpu, regs->enable, 0);
		dpu_write(dpu, regs->clear, UINT32_MAX);
	}
	dpu->irq_consumed = raised;
}

/* Whether a masked interrupt is raised and enabled, so it drives the line. */
bool dpu_irq_raised(qcom_dpu *dpu, const uint32_t masks[DPU_IRQ_BANK_COUNT])
{
	for (unsigned int bank = 1; bank < DPU_IRQ_BANK_COUNT; bank++) {
		const struct dpu_irq_regs *regs = dpu_irq_bank(dpu, bank);

		if (regs && masks[bank] &&
		    (dpu_read(dpu, regs->status) & dpu_read(dpu, regs->enable) & masks[bank]))
			return true;
	}
	return false;
}

void dpu_irq_update(qcom_dpu *dpu, const uint32_t masks[DPU_IRQ_BANK_COUNT], bool enable)
{
	for (unsigned int bank = 1; bank < DPU_IRQ_BANK_COUNT; bank++) {
		const struct dpu_irq_regs *regs = dpu_irq_bank(dpu, bank);
		uint32_t value;

		if (!regs || !masks[bank])
			continue;
		value = dpu_read(dpu, regs->enable);
		value = enable ? value | masks[bank] : value & ~masks[bank];
		dpu_write(dpu, regs->enable, value);
	}
}
