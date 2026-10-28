// SPDX-License-Identifier: LGPL-3.0-or-later
#include "internal.h"
#include <platform.h>

int dpu_parse_te_source(qcom_dpu *dpu, device *output, uint8_t *source)
{
	static const struct {
		const char *name;
		uint8_t id;
	} sources[] = {
	    {"mdp_vsync_p", 0}, {"mdp_vsync_s", 1}, {"mdp_vsync_e", 2}, {"timer0", 15},
	    {"timer1", 14},	{"timer2", 13},	    {"timer3", 12},	{"timer4", 11},
	};
	of_node endpoint;
	fdt tree;
	const char *value = NULL;
	int length, r;

	if (!dpu || !dpu->variant || !output || !source)
		return EINVAL;
	tree = of_node_get_fdt(&output->of);
	*source = 0;
	if (tree) {
		r = of_graph_get_endpoint_by_id(&output->of, 1, 0, &endpoint);
		if (r && r != ENOENT)
			return r;
		if (!r) {
			value = fdt_getprop(tree, endpoint.node, "qcom,te-source", &length);
			if (!value && length != -FDT_ERR_NOTFOUND)
				return EINVAL;
			if (value && (length <= 0 || value[length - 1] ||
				      strnlen(value, length) != (size_t)length - 1))
				return EINVAL;
		}
	}
	if (value) {
		bool found = false;

		for (unsigned int i = 0; i < ARRAY_SIZE(sources); i++) {
			if (strcmp(value, sources[i].name))
				continue;
			*source = sources[i].id;
			found = true;
			break;
		}
		if (!found)
			return EINVAL;
	}
	return dpu->variant->te_sources & BIT(*source) ? 0 : ENOTSUP;
}

int dpu_command_supported(qcom_dpu_pipe *pipe, uint8_t source)
{
	const qcom_dpu_variant *variant;
	unsigned int index;
	struct dpu_irq rdptr;

	if (!pipe || !pipe->dpu || !pipe->dpu->variant)
		return EINVAL;
	variant = pipe->dpu->variant;
	index = (unsigned int)(pipe - pipe->dpu->pipes);
	if (index >= variant->pipe_count || pipe->intf_id >= variant->intf_count ||
	    variant->intf_type[pipe->intf_id] != DPU_INTF_DSI || !variant->intf[pipe->intf_id] ||
	    !variant->pingpong[index] || !variant->pingpong_done || source >= 16 ||
	    !(variant->te_sources & BIT(source)))
		return ENOTSUP;
	if (variant->te_location == DPU_TE_PINGPONG && variant->pingpong_rdptr)
		rdptr = variant->pingpong_rdptr[index];
	else if (variant->te_location == DPU_TE_INTF && variant->intf_rdptr &&
		 variant->pingpong_ids)
		rdptr = variant->intf_rdptr[pipe->intf_id];
	else
		return ENOTSUP;
	if (!dpu_irq_valid(pipe->dpu, variant->pingpong_done[index]) ||
	    !dpu_irq_valid(pipe->dpu, rdptr))
		return ENOTSUP;
	if (variant->te_location == DPU_TE_PINGPONG &&
	    (variant->core_major >= 5 || index >= 4))
		return ENOTSUP;
	return 0;
}

static int dpu_te_values(qcom_dpu_pipe *pipe, const display_timing *mode,
			 qcom_dpu_tearcheck *values, uint32_t *timer_load)
{
	const qcom_dpu_variant *variant = pipe->dpu->variant;
	uint64_t pixels, refresh, load;
	int r = dpu_command_supported(pipe, pipe->te_source);

	if (r)
		return r;
	r = dpu_command_tearcheck_values(mode, pipe->dpu->vsync_rate, values);
	if (r)
		return r;
	*timer_load = 0;
	if (variant->te_location != DPU_TE_INTF)
		return 0;
	if (mode->vtotal > UINT16_MAX / 2)
		return ERANGE;
	values->sync_height = mode->vtotal * 2;
	if (pipe->te_source != 15)
		return 0;
	pixels = (uint64_t)mode->htotal * mode->vtotal;
	refresh = ((uint64_t)mode->clock_khz * 1000 + pixels / 2) / pixels;
	if (!refresh || !variant->te_timer_rate)
		return ERANGE;
	load = variant->te_timer_rate / (refresh * 16);
	if (!load || load > UINT32_MAX)
		return ERANGE;
	*timer_load = load;
	return 0;
}

int dpu_te_check(qcom_dpu_pipe *pipe, const display_timing *mode)
{
	qcom_dpu_tearcheck values;
	uint32_t timer_load;

	return dpu_te_values(pipe, mode, &values, &timer_load);
}

int dpu_te_configure(qcom_dpu_pipe *pipe, const display_timing *mode)
{
	qcom_dpu *dpu = pipe->dpu;
	const qcom_dpu_variant *variant = dpu->variant;
	qcom_dpu_tearcheck values;
	unsigned int index = (unsigned int)(pipe - dpu->pipes);
	uint32_t base, timer_load;
	int r = dpu_te_values(pipe, mode, &values, &timer_load);

	if (r)
		return r;
	if (variant->te_location == DPU_TE_PINGPONG) {
		static const uint8_t shifts[] = {12, 8, 4, 19};
		uint32_t shift = shifts[index];
		uint32_t select = dpu_read(dpu, DPU_TOP_VSYNC_SEL);

		select = (select & ~(0xfU << shift)) | ((uint32_t)pipe->te_source << shift);
		dpu_write(dpu, DPU_TOP_VSYNC_SEL, select);
		base = variant->pingpong[index];
		dpu_block_write(dpu, base, PP_AUTOREFRESH_CONFIG, 0);
		dpu_block_write(dpu, base, PP_SYNC_CONFIG_VSYNC, values.sync_config);
		dpu_block_write(dpu, base, PP_SYNC_CONFIG_HEIGHT, values.sync_height);
		dpu_block_write(dpu, base, PP_SYNC_WRCOUNT, values.write_count);
		dpu_block_write(dpu, base, PP_VSYNC_INIT_VAL, values.vsync_init);
		dpu_block_write(dpu, base, PP_SYNC_THRESH, values.sync_threshold);
		dpu_block_write(dpu, base, PP_START_POS, values.start_position);
		dpu_block_write(dpu, base, PP_RD_PTR_IRQ, values.read_pointer_irq);
		dpu_block_write(dpu, base, PP_TEAR_CHECK_EN, 1);
		return 0;
	}
	base = variant->intf[pipe->intf_id];
	dpu_block_write(dpu, base, INTF_TE_AUTOREFRESH, 0);
	dpu_block_write(dpu, base, INTF_WD_TIMER_CTL2, 0);
	if (timer_load) {
		dpu_block_write(dpu, base, INTF_WD_TIMER_LOAD, timer_load);
		dpu_block_write(dpu, base, INTF_WD_TIMER_CTL, BIT(0));
		dpu_block_write(dpu, base, INTF_WD_TIMER_CTL2, BIT(8) | BIT(0) | BIT(1));
	}
	dpu_block_write(dpu, base, INTF_TE_SOURCE, pipe->te_source);
	dpu_block_write(dpu, base, INTF_TE_SYNC_CONFIG, values.sync_config);
	dpu_block_write(dpu, base, INTF_TE_SYNC_HEIGHT, values.sync_height);
	dpu_block_write(dpu, base, INTF_TE_WRCOUNT, values.write_count);
	dpu_block_write(dpu, base, INTF_TE_INIT, values.vsync_init);
	dpu_block_write(dpu, base, INTF_TE_THRESHOLD, values.sync_threshold);
	dpu_block_write(dpu, base, INTF_TE_START, values.start_position);
	dpu_block_write(dpu, base, INTF_TE_RDPTR, values.read_pointer_irq);
	mem_barrier();
	dpu_block_write(dpu, base, INTF_TE_ENABLE, 1);
	return 0;
}

void dpu_te_disable(qcom_dpu_pipe *pipe)
{
	qcom_dpu *dpu = pipe->dpu;
	unsigned int index = (unsigned int)(pipe - dpu->pipes);

	if (dpu->variant->te_location == DPU_TE_PINGPONG)
		dpu_block_write(dpu, dpu->variant->pingpong[index], PP_TEAR_CHECK_EN, 0);
	else if (dpu->variant->te_location == DPU_TE_INTF) {
		uint32_t base = dpu->variant->intf[pipe->intf_id];

		dpu_block_write(dpu, base, INTF_TE_ENABLE, 0);
		dpu_block_write(dpu, base, INTF_TE_AUTOREFRESH, 0);
		dpu_block_write(dpu, base, INTF_WD_TIMER_CTL2, 0);
	}
}
