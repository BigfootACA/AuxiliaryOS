// SPDX-License-Identifier: LGPL-3.0-or-later
#include "../../drivers/interaction/display/qcom/dpu/internal.h"
#include "../../drivers/interaction/display/qcom/dpu/catalog/catalog.h"
#undef TAG
#define TAG "qcom-dpu-fetch-test"
#include <kernel/tests/selftest.h>
#include <libfdt.h>
#include <kernel/core/of.h>
#include <stdlib.h>

struct fetch_fixture {
	qcom_dpu dpu;
	qcom_dpu_variant variant;
	struct dpu_fetch_cfg cfg;
	device dev, parent;
	device_mem resources[2];
	uint8_t *mdp;
	uint32_t vbif[0x3000 / 4];
	uint8_t source[128];
	fdt tree;
	regmap *map;
	uint32_t fail_reg;
	unsigned int failures, writes, active_pipe;
	bool drop, force_seen, reenter, reentry_busy;
};

static struct fetch_fixture *retained;
static unsigned int passed, failed;
static const display_timing mode = {
	.clock_khz = 1000, .hdisplay = 8, .hsync_start = 10,
	.hsync_end = 12, .htotal = 14, .vdisplay = 4,
	.vsync_start = 5, .vsync_end = 6, .vtotal = 8,
};

static bool check(bool good, const char *message)
{
	if (good)
		passed++;
	else {
		failed++;
		log_error("FAIL: %s", message);
	}
	return good;
}

static int bus_read(void *private, uint32_t reg, uint32_t *value)
{
	struct fetch_fixture *f = private;

	if (reg >= sizeof(f->vbif))
		return ERANGE;
	*value = f->vbif[reg / 4];
	return 0;
}

static int bus_write(void *private, uint32_t reg, uint32_t value)
{
	struct fetch_fixture *f = private;
	uint32_t sspp = f->variant.sspp[f->active_pipe];

	if (reg >= sizeof(f->vbif))
		return ERANGE;
	f->writes++;
	if (reg >= 0x550 && reg <= 0x5cc) {
		f->force_seen |= (dpu_read(&f->dpu, sspp + 0x330) & 1) != 0;
		if (f->reenter) {
			f->reenter = false;
			f->reentry_busy = dpu_fetch_release(&f->dpu) == EBUSY;
		}
	}
	if (reg == f->fail_reg && f->failures) {
		f->failures--;
		return f->drop ? 0 : EREMOTEIO;
	}
	f->vbif[reg / 4] = value;
	return 0;
}

static const regmap_bus fetch_bus = { .read = bus_read, .write = bus_write };

static void poison_vbif(struct fetch_fixture *f)
{
	for (size_t i = 0; i < ARRAY_SIZE(f->vbif); i++)
		f->vbif[i] = UINT32_C(0x88888888);
	f->vbif[0x160 / 4] = f->vbif[0x164 / 4] = UINT32_C(0xaaaaaaaa);
}

static void poison_remap(struct fetch_fixture *f)
{
	for (unsigned int i = 0x550; i <= 0x5cc; i += 4)
		f->vbif[i / 4] = UINT32_C(0x88888888);
}

static bool memtypes_match(struct fetch_fixture *f)
{
	return f->vbif[0x160 / 4] == UINT32_C(0xbbbbbbbb) &&
		f->vbif[0x164 / 4] == UINT32_C(0xbbbbbbbb) &&
		f->vbif[0x15c / 4] == UINT32_C(0x88888888) &&
		f->vbif[0x168 / 4] == UINT32_C(0x88888888);
}

static bool remap_matches(struct fetch_fixture *f, unsigned int xin)
{
	static const unsigned int priority[] = { 4, 4, 5, 5, 5, 5, 5, 6 };
	uint32_t shift = (xin % 8) * 4, mask = 7U << shift;

	for (unsigned int i = 0; i < ARRAY_SIZE(priority); i++) {
		uint32_t offset = (xin / 8) * 4 + i * 8;
		uint32_t rp = f->vbif[(0x550 + offset) / 4];
		uint32_t level = f->vbif[(0x590 + offset) / 4];

		if (((rp >> shift) & 7) != priority[i] ||
		    ((level >> shift) & 7) != priority[i] ||
		    ((rp ^ UINT32_C(0x88888888)) & ~mask) ||
		    ((level ^ UINT32_C(0x88888888)) & ~mask))
			return false;
	}
	return true;
}

static bool qos_matches(struct fetch_fixture *f, unsigned int index)
{
	uint32_t sspp = f->variant.sspp[index];

	return dpu_read(&f->dpu, sspp + 0x60) == 0x3ffff &&
		dpu_read(&f->dpu, sspp + 0x64) == 0xfe00 &&
		dpu_read(&f->dpu, sspp + 0x74) == 0x22335777 &&
		dpu_read(&f->dpu, sspp + 0x78) == 0x00112222 &&
		dpu_read(&f->dpu, sspp + 0x6c) == 1;
}

static int fixture_init(struct fetch_fixture *f)
{
	f->variant = dpu_v12_0_sm8750;
	f->cfg = dpu_fetch_sm8750;
	f->variant.fetch = &f->cfg;
	f->mdp = zalloc(f->variant.maximum_offset + 4);
	f->tree = malloc(2048);
	if (!f->mdp || !f->tree)
		return ENOMEM;
	f->dpu.dev = &f->dev;
	f->dpu.variant = &f->variant;
	f->dpu.base = f->mdp;
	f->dpu.vsync_rate = 19200000;
	spinlock_init(&f->dpu.irq_lock);
	memcpy(f->dev.id, "dpu-fetch-fixture", sizeof("dpu-fetch-fixture"));
	spinlock_init(&f->dev.lock);
	spinlock_init(&f->dev.tx_lock);
	f->fail_reg = UINT32_MAX;
	for (unsigned int i = 0; i < f->variant.pipe_count; i++) {
		qcom_dpu_pipe *pipe = &f->dpu.pipes[i];

		pipe->dpu = &f->dpu;
		pipe->bound = pipe->video_mode = true;
		pipe->intf_type = QCOM_DPU_INTF_DP;
		pipe->plane.private = pipe->crtc.private = pipe;
		pipe->active_dma = UINT64_MAX;
		spinlock_init(&pipe->frame_lock);
		completion_init(&pipe->frame_done, "fetch-frame");
	}
	poison_vbif(f);
	for (unsigned int offset = 0x130; offset <= 0x158; offset += 4)
		dpu_write(&f->dpu, f->variant.sspp[0] + offset, UINT32_C(0x5aa5a55a));
	return dma_set_mask_and_coherent(&f->dev, UINT32_MAX);
}

static int set_names(struct fetch_fixture *f, const char *names, size_t length)
{
	int node, r = fdt_create_empty_tree(f->tree, 2048);

	if (r)
		return EINVAL;
	node = fdt_add_subnode(f->tree, 0, "display");
	if (node < 0 || fdt_setprop(f->tree, node, "reg-names", names, (int)length))
		return EINVAL;
	f->dev.of.fdt = &f->tree;
	f->dev.of.node = node;
	return 0;
}

static int resource_tests(struct fetch_fixture *f)
{
	static const char mainline[] = "mdp\0vbif";
	static const char downstream[] = "mdp_phys\0vbif_phys";
	static const char unrelated[] = "mdp\0unrelated";
	qcom_dpu *dpu = &f->dpu;
	int r, child;

	dpu->variant = &dpu_v4_0_sdm845;
	check(!dpu_fetch_probe(dpu) && !dpu->fetch && !dpu->fetch_required &&
	      !dpu_fetch_prepare(&dpu->pipes[0]),
	      "an unmatched legacy catalog keeps its resource-free fetch path");
	dpu->variant = &f->variant;
	r = dpu_fetch_probe(dpu);
	check(r == ENODEV && dpu->fetch_required && !dpu->fetch &&
	      dpu_crtc_ops.atomic_enable(&dpu->pipes[0].crtc, &mode) == ENODEV &&
	      !dpu_read(dpu, 0x34000),
	      "a required missing VBIF fails before timing or DMA starts");
	f->resources[0] = (device_mem) {
		.base = (uintptr_t)f->mdp, .length = f->variant.maximum_offset + 4,
		.next = &f->resources[1],
	};
	f->resources[1] = (device_mem) {
		.base = (uintptr_t)f->vbif, .length = 0x200,
	};
	f->dev.res = &f->resources[0];
	if (set_names(f, mainline, sizeof(mainline)))
		return EINVAL;
	check(dpu_fetch_probe(dpu) == ERANGE && !dpu->fetch &&
	      f->vbif[0x160 / 4] == UINT32_C(0xaaaaaaaa),
	      "a short named VBIF is rejected before any register write");
	f->resources[1].length = sizeof(f->vbif);
	r = dpu_fetch_probe(dpu);
	if (!check(!r && dpu->fetch && memtypes_match(f),
		   "mainline resources initialize all memory types and preserve reserved bits"))
		return r ? r : EIO;
	check(!dpu_fetch_release(dpu) && !regmap_lookup_by_device(&f->dev),
	      "checked release retires the actual mainline MMIO regmap");
	if (set_names(f, downstream, sizeof(downstream)))
		return EINVAL;
	poison_vbif(f);
	r = dpu_fetch_probe(dpu);
	if (!check(!r && memtypes_match(f),
		   "downstream resource aliases use the same complete memory-type initialization"))
		return r ? r : EIO;
	check(!dpu_fetch_release(dpu) && !regmap_lookup_by_device(&f->dev),
	      "checked release retires the actual downstream MMIO regmap");
	if (set_names(f, unrelated, sizeof(unrelated)))
		return EINVAL;
	poison_vbif(f);
	check(dpu_fetch_probe(dpu) == ENODEV && !dpu->fetch &&
	      f->vbif[0x160 / 4] == UINT32_C(0xaaaaaaaa),
	      "explicit unrelated resource names are not reinterpreted by position");
	if (set_names(f, downstream, sizeof(downstream)))
		return EINVAL;
	f->parent.of = f->dev.of;
	f->parent.res = f->dev.res;
	f->dev.parent = &f->parent;
	child = fdt_add_subnode(f->tree, 0, "child");
	if (child < 0 || fdt_setprop_string(f->tree, child, "reg-names", "mdp"))
		return EINVAL;
	f->parent.of.node = of_path_offset(f->tree, "/display");
	if (f->parent.of.node < 0)
		return EINVAL;
	f->dev.of.node = child;
	r = dpu_fetch_probe(dpu);
	if (!check(!r && memtypes_match(f),
		   "the parent's named VBIF serves the child without a firmware rewrite"))
		return r ? r : EIO;
	check(!dpu_fetch_release(dpu) && !regmap_lookup_by_device(&f->dev),
	      "parent-resource release retires the consumer map without altering its supplier");
	f->dev.parent = NULL;
	f->dev.res = NULL;
	return 0;
}

static int failure_tests(struct fetch_fixture *f)
{
	regmap_config config = {
		.reg_bits = 32, .val_bits = 32, .reg_stride = 4, .max_register = 0x1070,
	};
	qcom_dpu *dpu = &f->dpu;
	qcom_dpu_pipe *pipe = &dpu->pipes[0];
	display_layer_view layer = {
		.info = {
			.state = { .visible = true, .opacity = 255 },
			.width = 8, .height = 4, .stride = 32,
			.buffer_size = sizeof(f->source), .format = FORMAT_BGRA8888,
		},
		.buffer = f->source,
	};
	uint32_t clock = f->variant.sspp[0] + 0x330;
	int r;

	poison_vbif(f);
	f->map = regmap_init(&f->dev, &fetch_bus, f, &config);
	if (!f->map)
		return errno ? errno : ENOMEM;
	f->cfg.priority[7] = 8;
	check(dpu_fetch_bind(dpu, f->map) == EINVAL && !f->writes && !dpu->fetch,
	      "out-of-range priorities fail before touching the real regmap bus");
	f->cfg = dpu_fetch_sm8750;
	f->cfg.xin[1] = f->cfg.xin[0];
	check(dpu_fetch_bind(dpu, f->map) == EINVAL && !f->writes,
	      "duplicate client identities cannot program another pipe's remap");
	f->cfg = dpu_fetch_sm8750;
	f->cfg.remap_level = 0x1070;
	check(dpu_fetch_bind(dpu, f->map) == ERANGE && !f->writes,
	      "the entire remap matrix must fit the described register span");
	f->cfg = dpu_fetch_sm8750;
	f->map->config.max_register = 0x200;
	check(dpu_fetch_bind(dpu, f->map) == EINVAL && !f->writes,
	      "an undersized backend cannot silently truncate required initialization");
	f->map->config.max_register = 0x1070;
	f->fail_reg = 0x160;
	f->failures = 1;
	/* clients 0 and 2 a takeover halted; the poison's halt bits are someone else's */
	f->vbif[VBIF_XIN_HALT_CTRL0 / 4] = UINT32_C(0x88888888) | BIT(0) | BIT(2);
	dpu_takeover_halted_xins = BIT(0) | BIT(2);
	check(dpu_fetch_bind(dpu, f->map) == EREMOTEIO && !dpu->fetch,
	      "a real memory-type write failure propagates without publishing fetch state");
	check(f->vbif[VBIF_XIN_HALT_CTRL0 / 4] == UINT32_C(0x88888888) && !dpu_takeover_halted_xins,
	      "a failed fetch setup still releases the clients a takeover halted, and only those");
	f->drop = true;
	f->failures = 1;
	check(dpu_fetch_bind(dpu, f->map) == EIO && !dpu->fetch,
	      "readback catches a bus that acknowledges but drops a required write");
	f->drop = false;
	f->vbif[VBIF_XIN_HALT_CTRL0 / 4] = UINT32_C(0x88888888) | BIT(4);
	dpu_takeover_halted_xins = BIT(4);
	r = dpu_fetch_bind(dpu, f->map);
	if (!check(!r && dpu->fetch && memtypes_match(f),
		   "the same native bus retries complete initialization after a failed attempt"))
		return r ? r : EIO;
	check(f->vbif[VBIF_XIN_HALT_CTRL0 / 4] == UINT32_C(0x88888888) && !dpu_takeover_halted_xins,
	      "fetch setup releases the takeover-halted clients and keeps every other halt bit");
	f->map = NULL;
	poison_remap(f);
	f->active_pipe = 2;
	r = dpu_fetch_prepare(&dpu->pipes[2]);
	check(!r && remap_matches(f, 9) && qos_matches(f, 2),
	      "high XIN clients use the high remap word and preserve unrelated clients");
	f->active_pipe = 1;
	poison_remap(f);
	dpu_write(dpu, f->variant.sspp[1] + 0x330, UINT32_C(0xa5a5a5a5));
	r = dpu_fetch_prepare(&dpu->pipes[1]);
	check(!r && remap_matches(f, 5) &&
	      dpu_read(dpu, f->variant.sspp[1] + 0x330) == UINT32_C(0xa5a5a5a5),
	      "an already forced client keeps its previous clock owner and unrelated fields");
	f->active_pipe = 0;
	poison_remap(f);
	dpu_write(dpu, clock, UINT32_C(0xa5a5a5a4));
	f->fail_reg = 0x550;
	f->failures = 1;
	f->reenter = true;
	r = dpu_crtc_ops.atomic_enable(&pipe->crtc, &mode);
	check(r == EREMOTEIO && !pipe->mode_on && !dpu_read(dpu, 0x34000) &&
	      dpu_read(dpu, clock) == UINT32_C(0xa5a5a5a4),
	      "a remap failure restores client clock state and prevents native CRTC enable");
	check(f->reentry_busy && dpu->fetch,
	      "provider reentry cannot release the fetch state while its transaction owns it");
	r = dpu_crtc_ops.atomic_enable(&pipe->crtc, &mode);
	if (!check(!r && pipe->mode_on && pipe->timing_engine_pending &&
		   !dpu_read(dpu, 0x34000) &&
		   remap_matches(f, 1) && qos_matches(f, 0) && f->force_seen &&
		   dpu_read(dpu, clock) == UINT32_C(0xa5a5a5a4),
		   "CRTC retry programs RT priorities and restores its temporary clock force"))
		return r ? r : EIO;
	check(dpu_fetch_release(dpu) == EBUSY && dpu->fetch,
	      "a live scanout retains its fetch and register-map ownership");
	memset(f->source, 0x5a, sizeof(f->source));
	poison_remap(f);
	f->failures = 1;
	r = dpu_plane_ops.commit(&pipe->plane, &pipe->crtc, &mode, &layer, 1);
	check(r == EREMOTEIO && !pipe->staged_valid && !pipe->frame_pending &&
	      !dpu_read(dpu, f->variant.sspp[0] + SSPP_SRC0_ADDR) &&
	      pipe->scanout[0].buffers[0].cpu && !dpu_read(dpu, f->variant.ctl[0] + CTL_START),
	      "a failed real plane commit retains staged storage without arming DMA or a flush");
	r = dpu_plane_ops.commit(&pipe->plane, &pipe->crtc, &mode, &layer, 1);
	memset(f->source, 0x9c, sizeof(f->source));
	check(!r && pipe->staged_valid && qos_matches(f, 0) && remap_matches(f, 1) &&
	      dpu_read(dpu, f->variant.sspp[0] + SSPP_SRC0_ADDR) ==
		      pipe->scanout[0].buffers[0].dma &&
	      ((uint8_t *)pipe->scanout[0].buffers[0].cpu)[0] == 0x5a,
	      "real commit retry uses owned coherent pixels after the caller changes its source");
	check(f->vbif[0xb0 / 4] == UINT32_C(0x88888888) &&
	      f->vbif[0x200 / 4] == UINT32_C(0x88888888) &&
	      f->vbif[0x204 / 4] == UINT32_C(0x88888888) &&
	      dpu_read(dpu, f->variant.sspp[0] + 0x130) == UINT32_C(0x5aa5a55a) &&
	      dpu_read(dpu, f->variant.sspp[0] + 0x150) == UINT32_C(0x5aa5a55a) &&
	      dpu_read(dpu, f->variant.sspp[0] + 0x154) == UINT32_C(0x5aa5a55a) &&
	      dpu_read(dpu, f->variant.sspp[0] + 0x158) == UINT32_C(0x5aa5a55a),
	      "normal fetch setup leaves OT, halt and unsupported traffic shaping registers intact");
	r = dpu_crtc_ops.atomic_disable_checked(&pipe->crtc);
	if (!r)
		r = dpu_plane_ops.disable_checked(&pipe->plane, &pipe->crtc);
	if (!check(!r && !pipe->mode_on && !dma_device_has_mappings(&f->dev),
		   "checked stop retires coherent storage before fetch teardown"))
		return r ? r : EIO;
	poison_remap(f);
	f->drop = true;
	f->failures = 1;
	r = dpu_fetch_prepare(pipe);
	check(r == EIO && dpu_read(dpu, clock) == UINT32_C(0xa5a5a5a4),
	      "a dropped remap write is detected and temporary clock ownership is rolled back");
	f->drop = false;
	check(!dpu_fetch_prepare(pipe) && remap_matches(f, 1),
	      "a detected remap readback failure remains retryable on the same state");
	check(!dpu_fetch_release(dpu) && !dpu->fetch && !regmap_lookup_by_device(&f->dev),
	      "checked final release drops the real regmap only after every hardware user stops");
	return 0;
}

static int fixture_cleanup(struct fetch_fixture *f)
{
	qcom_dpu_pipe *pipe = &f->dpu.pipes[0];
	int r;

	if (!pipe->dpu)
		return 0;
	f->failures = 0;
	if (pipe->mode_on) {
		r = dpu_crtc_ops.atomic_disable_checked(&pipe->crtc);
		if (r)
			return r;
	}
	r = dpu_scanout_release(pipe);
	if (!r)
		r = dpu_fetch_release(&f->dpu);
	if (!r && f->map) {
		if (regmap_lookup_by_device(&f->dev) == f->map)
			r = regmap_exit(f->map);
		if (!r)
			f->map = NULL;
	}
	return r;
}

static int qcom_dpu_fetch_selftest(void)
{
	struct fetch_fixture *f;
	int r, cleanup;

	if (retained)
		return EBUSY;
	f = zalloc(sizeof(*f));
	if (!f)
		return ENOMEM;
	passed = failed = 0;
	r = fixture_init(f);
	if (!r)
		r = resource_tests(f);
	if (!r)
		r = failure_tests(f);
	cleanup = fixture_cleanup(f);
	if (cleanup) {
		retained = f;
		return cleanup;
	}
	free(f->tree);
	free(f->mdp);
	free(f);
	log_info("DPU fetch QoS self test done: %u passed, %u failed", passed, failed);
	return r ? r : (failed ? EIO : 0);
}

REGISTER_DRIVER_SELFTEST(qcom_dpu_fetch, "qcom-dpu-fetch",
			 "DPU native QoS, VBIF resources and checked fetch failures",
			 qcom_dpu_fetch_selftest, SELFTEST_DEFAULT);
