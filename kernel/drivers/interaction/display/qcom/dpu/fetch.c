// SPDX-License-Identifier: LGPL-3.0-or-later
#include "internal.h"
#include "fetch.h"
#include <stdlib.h>

#define VBIF_MEMTYPE0 0x160U
#define VBIF_OUT_AXI_ASHARED 0x170U
#define SSPP_DANGER_LUT 0x60U
#define SSPP_SAFE_LUT 0x64U
#define SSPP_CREQ_LUT 0x68U
#define SSPP_QOS_CTRL 0x6cU
#define SSPP_CREQ_LUT0 0x74U
#define SSPP_CREQ_LUT1 0x78U

struct qcom_dpu_fetch {
	regmap *vbif;
	mutex lock;
};

static int cfg_valid(qcom_dpu *dpu, regmap *map)
{
	const qcom_dpu_variant *v = dpu->variant;
	const struct dpu_fetch_cfg *cfg = v->fetch;
	uint32_t seen = 0, last;

	if (!cfg || !dpu->base || !map || !map->registered ||
	    map->config.reg_bits != 32 || map->config.val_bits != 32 ||
	    map->config.reg_stride != 4 || !cfg->xin_count ||
	    cfg->xin_count > DPU_FETCH_MAX_XINS || !cfg->level_count ||
	    cfg->level_count > DPU_FETCH_MAX_LEVELS || cfg->vbif_size < VBIF_MEMTYPE0 + 8 ||
	    cfg->vbif_size - 4 > map->config.max_register ||
	    (map->mmio && map->mmio_size < cfg->vbif_size) ||
	    ((cfg->remap_rp | cfg->remap_level | cfg->clk_ctrl) & 3) || !cfg->clk_mask ||
	    v->pipe_count > QCOM_DPU_MAX_PIPES)
		return EINVAL;
	last = ((cfg->xin_count - 1) / 8) * 4 + (cfg->level_count - 1) * 8;
	if (cfg->remap_rp > cfg->vbif_size - 4 ||
	    last > cfg->vbif_size - 4 - cfg->remap_rp ||
	    cfg->remap_level > cfg->vbif_size - 4 ||
	    last > cfg->vbif_size - 4 - cfg->remap_level)
		return ERANGE;
	for (unsigned int i = 0; i < cfg->xin_count; i++)
		if (cfg->memtype[i] > 7)
			return EINVAL;
	for (unsigned int i = 0; i < cfg->level_count; i++)
		if (cfg->priority[i] > 7)
			return EINVAL;
	for (unsigned int i = 0; i < v->pipe_count; i++) {
		if (v->sspp_id[i] >= 32)
			return EINVAL;
		if (!(cfg->sspp_mask & BIT(v->sspp_id[i])))
			continue;
		if (cfg->xin[i] >= cfg->xin_count || (seen & BIT(cfg->xin[i])) ||
		    v->sspp[i] > v->maximum_offset ||
		    cfg->clk_ctrl > v->maximum_offset - v->sspp[i] ||
		    v->maximum_offset - v->sspp[i] < SSPP_CREQ_LUT1)
			return EINVAL;
		seen |= BIT(cfg->xin[i]);
	}
	return 0;
}

static int update_checked(regmap *map, uint32_t reg, uint32_t mask, uint32_t value)
{
	uint32_t readback;
	int r = regmap_update_bits(map, reg, mask, value);

	if (!r)
		r = regmap_read(map, reg, &readback);
	return r ? r : (readback & mask) == (value & mask) ? 0 : EIO;
}

/*
 * Fetch clients a takeover halted (dpu_stop_firmware_fetch) run again; any
 * other halt bit is left as it is. Every dpu_fetch_bind() path past its
 * checks comes here, failed ones included: no later path releases them.
 */
static int release_takeover_halt(regmap *vbif, unsigned int xin_count)
{
	uint32_t halted = dpu_takeover_halted_xins & BITMASK(xin_count);
	int r;

	if (!halted)
		return 0;
	r = update_checked(vbif, VBIF_XIN_HALT_CTRL0, halted, 0);
	if (!r)
		dpu_takeover_halted_xins &= ~halted;
	return r;
}

int dpu_fetch_bind(qcom_dpu *dpu, regmap *vbif)
{
	struct qcom_dpu_fetch *fetch;
	const struct dpu_fetch_cfg *cfg;
	int r, released;

	if (!dpu || !dpu->variant || dpu->fetch)
		return EINVAL;
	r = cfg_valid(dpu, vbif);
	if (r)
		return r;
	cfg = dpu->variant->fetch;
	fetch = zalloc(sizeof(*fetch));
	if (!fetch) {
		r = ENOMEM;
		goto release;
	}
	mutex_init(&fetch->lock, "dpu-fetch");
	fetch->vbif = vbif;
	for (unsigned int i = 0; i < cfg->xin_count && !r; i++) {
		uint32_t shift = (i % 8) * 4;

		r = update_checked(vbif, VBIF_MEMTYPE0 + (i / 8) * 4,
				   7U << shift, (uint32_t)cfg->memtype[i] << shift);
	}
	/*
	 * Fetches stay shareable, as after a reset, so the scanout reads what
	 * the CPU wrote through its caches; firmware scanning out of uncached
	 * memory may have cleared this.
	 */
	if (!r)
		r = update_checked(vbif, VBIF_OUT_AXI_ASHARED, BITMASK(cfg->xin_count),
				   BITMASK(cfg->xin_count));
release:
	released = release_takeover_halt(vbif, cfg->xin_count);
	if (!r)
		r = released;
	if (r) {
		free(fetch);
		return r;
	}
	dpu->fetch = fetch;
	dpu->fetch_required = true;
	return 0;
}

device_mem *dpu_vbif_resource(device *dev, bool ordered)
{
	static const char *const names[] = { "vbif", "vbif_phys" };
	device_mem *resource;
	fdt tree;
	int index = -1;

	if (!dev)
		return NULL;
	tree = of_node_get_fdt(&dev->of);
	if (tree) {
		for (size_t i = 0; i < ARRAY_SIZE(names) && index < 0; i++)
			index = fdt_stringlist_search(tree, dev->of.node, "reg-names", names[i]);
		if (index < 0 && fdt_getprop(tree, dev->of.node, "reg-names", NULL))
			return NULL;
	}
	if (index < 0) {
		if (!ordered)
			return NULL;
		index = 1;
	}
	resource = dev->res;
	while (resource && index--)
		resource = resource->next;
	return resource;
}

int dpu_fetch_probe(qcom_dpu *dpu)
{
	const struct dpu_fetch_cfg *cfg;
	regmap_config config = { .reg_bits = 32, .val_bits = 32, .reg_stride = 4 };
	device *parent;
	device_mem *resource;
	regmap *map;
	int r;

	if (!dpu || !dpu->variant || !dpu->dev)
		return EINVAL;
	cfg = dpu->variant->fetch;
	dpu->fetch_required = cfg != NULL;
	if (!cfg)
		return 0;
	resource = dpu_vbif_resource(dpu->dev, true);
	if (!resource) {
		parent = qcom_mdss_device(dpu->mdss);
		if (!parent)
			parent = dpu->dev->parent;
		resource = dpu_vbif_resource(parent, false);
	}
	if (!resource || !resource->base)
		return ENODEV;
	if (resource->length > SIZE_MAX || resource->length < cfg->vbif_size || cfg->vbif_size < 4)
		return ERANGE;
	config.max_register = cfg->vbif_size - 4;
	map = regmap_init_mmio(dpu->dev, (void *)(uintptr_t)resource->base,
			       (size_t)resource->length, &config);
	if (!map)
		return errno ? errno : ENOMEM;
	r = dpu_fetch_bind(dpu, map);
	if (r)
		(void)regmap_exit(map);
	return r;
}

static int program_qos(qcom_dpu *dpu, const struct dpu_fetch_cfg *cfg,
		       uint32_t sspp, unsigned int xin)
{
	regmap *map = dpu->fetch->vbif;
	uint32_t shift = (xin % 8) * 4, mask = 7U << shift;
	int r;

	for (unsigned int i = 0; i < cfg->level_count; i++) {
		uint32_t offset = (xin / 8) * 4 + i * 8;
		uint32_t value = (uint32_t)cfg->priority[i] << shift;

		r = update_checked(map, cfg->remap_rp + offset, mask, value);
		if (!r)
			r = update_checked(map, cfg->remap_level + offset, mask, value);
		if (r)
			return r;
	}
	dpu_block_write(dpu, sspp, SSPP_DANGER_LUT, cfg->danger);
	dpu_block_write(dpu, sspp, SSPP_SAFE_LUT, cfg->safe);
	if (cfg->qos_8level) {
		dpu_block_write(dpu, sspp, SSPP_CREQ_LUT0, (uint32_t)cfg->creq);
		dpu_block_write(dpu, sspp, SSPP_CREQ_LUT1, (uint32_t)(cfg->creq >> 32));
	} else {
		dpu_block_write(dpu, sspp, SSPP_CREQ_LUT, (uint32_t)cfg->creq);
	}
	dpu_block_write(dpu, sspp, SSPP_QOS_CTRL, BIT(0));
	return 0;
}

int dpu_fetch_prepare(qcom_dpu_pipe *pipe)
{
	qcom_dpu *dpu = pipe ? pipe->dpu : NULL;
	const struct dpu_fetch_cfg *cfg;
	unsigned int index;

	if (!dpu || !dpu->variant)
		return EINVAL;
	if (!dpu->fetch)
		return dpu->fetch_required ? ENODEV : 0;
	cfg = dpu->variant->fetch;
	index = (unsigned int)(pipe - dpu->pipes);
	if (!cfg || index >= dpu->variant->pipe_count || !pipe->bound)
		return EINVAL;
	if (!(cfg->sspp_mask & BIT(dpu->variant->sspp_id[index])))
		return 0;
	return dpu_fetch_source(dpu, dpu->variant->sspp[index], cfg->xin[index]);
}

int dpu_fetch_source(qcom_dpu *dpu, uint32_t base, unsigned int xin)
{
	const struct dpu_fetch_cfg *cfg = dpu->variant->fetch;
	uint32_t reg, previous, current;
	int r;

	if (!dpu->fetch)
		return dpu->fetch_required ? ENODEV : 0;
	if (!cfg || xin >= cfg->xin_count)
		return EINVAL;
	r = mutex_lock(&dpu->fetch->lock);
	if (r)
		return r;
	reg = base + cfg->clk_ctrl;
	previous = dpu_read(dpu, reg);
	dpu_write(dpu, reg, previous | cfg->clk_mask);
	if ((dpu_read(dpu, reg) & cfg->clk_mask) != cfg->clk_mask)
		r = EIO;
	else
		r = program_qos(dpu, cfg, base, xin);
	current = dpu_read(dpu, reg);
	dpu_write(dpu, reg, (current & ~cfg->clk_mask) | (previous & cfg->clk_mask));
	if ((dpu_read(dpu, reg) & cfg->clk_mask) != (previous & cfg->clk_mask))
		r = EIO;
	mutex_unlock(&dpu->fetch->lock);
	return r;
}

int dpu_fetch_release(qcom_dpu *dpu)
{
	struct qcom_dpu_fetch *fetch;
	int r;

	if (!dpu)
		return EINVAL;
	fetch = dpu->fetch;
	if (!fetch)
		return 0;
	if (mutex_trylock(&fetch->lock))
		return EBUSY;
	for (unsigned int i = 0; i < dpu->variant->pipe_count; i++) {
		qcom_dpu_pipe *pipe = &dpu->pipes[i];

		if (pipe->mode_on || pipe->frame_pending || pipe->stop_pending) {
			mutex_unlock(&fetch->lock);
			return EBUSY;
		}
	}
	r = regmap_exit(fetch->vbif);
	mutex_unlock(&fetch->lock);
	if (!r) {
		dpu->fetch = NULL;
		free(fetch);
	}
	return r;
}
