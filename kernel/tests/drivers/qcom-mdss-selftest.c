// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "qcom-mdss-test"
#include <defines.h>
#include <errno.h>
#include <libfdt.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <kernel/core/driver.h>
#include <kernel/soc/iommu.h>
#include <kernel/core/fdt.h>
#include <kernel/core/of.h>
#include <kernel/core/irq.h>
#include <kernel/core/log.h>
#include <kernel/power/power_domain.h>
#include <kernel/power/regulator.h>
#include <kernel/tests/selftest.h>
#include "../../drivers/interaction/display/qcom/dpu/catalog/catalog.h"
#include "../../drivers/interaction/display/qcom/dpu/internal.h"
#include "../../drivers/interaction/display/qcom/qcom-display.h"

#define MDSS_TEST_PARENT 115U
#define MDSS_TEST_STATUS (0x10U / sizeof(uint32_t))

struct mdss_fixture;

struct mdss_child {
	struct mdss_fixture *fixture;
	unsigned int bit, hits;
	bool registered;
	bool consumed;
};

struct mdss_fixture {
	device dev;
	device_mem resource;
	const driver *driver;
	irq_chip root_chip;
	irq_domain *root, *children;
	struct mdss_child child[2];
	unsigned int parent, child_irq[2], masks, eois;
	bool probed;
	regulator_dev *supply;
	unsigned int enables, disables, voltage_reads, voltage_writes, first_selector;
	fdt tree;
	uint32_t storage[1024];
	uint32_t regs[0x200 / sizeof(uint32_t)];
	qcom_dpu *dpu;
	display_pipeline pipeline;
	unsigned int dpu_irq;
	bool dpu_registered;
	/* a GDSC model for the failed takeover case */
	device gdsc_dev, gdsc_user;
	power_domain gdsc;
	power_domain *gdsc_domains[1];
	power_domain_provider gdsc_provider;
	unsigned int gdsc_ons, gdsc_offs, voltage_writes_kept;
};

static struct mdss_fixture *retained;
static unsigned int passed, failed;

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

static void parent_mask(irq_data *data)
{
	struct mdss_fixture *fixture = data->chip_data;

	fixture->masks++;
}

static void parent_eoi(irq_data *data, uint64_t token)
{
	struct mdss_fixture *fixture = data->chip_data;

	(void)token;
	fixture->eois++;
}

static int parent_translate(irq_domain *domain, const irq_fwspec *spec,
			    uint64_t *hwirq, irq_type *type)
{
	(void)domain;
	if (spec->param_count != 3 || spec->param[0] || spec->param[1] != 83 ||
	    spec->param[2] != IRQ_TYPE_LEVEL_HIGH)
		return EINVAL;
	*hwirq = spec->param[1] + 32;
	*type = spec->param[2];
	return 0;
}

static const irq_domain_ops parent_ops = { .translate = parent_translate };

static bool child_irq(unsigned int irq, void *private)
{
	struct mdss_child *child = private;

	(void)irq;
	child->hits++;
	child->fixture->regs[MDSS_TEST_STATUS] &= ~BIT(child->bit);
	/* Model a poller that already consumed the device status. */
	if (child->consumed) {
		child->consumed = false;
		return false;
	}
	return true;
}

static int fixture_tree(struct mdss_fixture *fixture, const char *compatible)
{
	fdt tree = fixture->storage;
	const fdt32_t interrupts[] = {cpu_to_fdt32(0), cpu_to_fdt32(83), cpu_to_fdt32(4)};
	int node;

	if (fdt_create_empty_tree(tree, sizeof(fixture->storage)) ||
	    fdt_add_subnode(tree, 0, "display-controller") < 0)
		return EIO;
	node = fdt_add_subnode(tree, 0, "interrupt-controller");
	if (node < 0 || fdt_setprop_u32(tree, node, "#interrupt-cells", 3) ||
	    fdt_setprop_u32(tree, node, "phandle", 0x100))
		return EIO;
	node = of_path_offset(tree, "/display-controller");
	if (node < 0 || fdt_setprop_string(tree, node, "compatible", compatible) ||
	    fdt_setprop_u32(tree, node, "interrupt-parent", 0x100) ||
	    fdt_setprop(tree, node, "interrupts", interrupts, sizeof(interrupts)) ||
	    fdt_setprop_u32(tree, node, "#interrupt-cells", 1) ||
	    fdt_setprop(tree, node, "interrupt-controller", NULL, 0) ||
	    fdt_setprop_u32(tree, node, "#power-domain-cells", 0) ||
	    fdt_setprop_u32(tree, node, "phandle", 0x200))
		return EIO;
	node = fdt_add_subnode(tree, node, "rotator");
	if (node < 0 || fdt_setprop_u32(tree, node, "power-domains", 0x200))
		return EIO;
	node = fdt_add_subnode(tree, of_path_offset(tree, "/display-controller"), "dpu");
	if (node < 0 || fdt_setprop_u32(tree, node, "interrupt-parent", 0x200) ||
	    fdt_setprop_u32(tree, node, "interrupts", 0))
		return EIO;
	fixture->tree = tree;
	fixture->dev.of.fdt = &fixture->tree;
	fixture->dev.of.node = of_path_offset(tree, "/display-controller");
	return 0;
}

static int fixture_stop(struct mdss_fixture *fixture)
{
	int error;

	if (fixture->dpu_registered) {
		error = irq_unregister_handler(fixture->dpu_irq, dpu_irq_handler, fixture->dpu);
		if (error)
			return error;
		fixture->dpu_registered = false;
	}
	if (fixture->dpu) {
		qcom_dpu_pipe *pipe = &fixture->dpu->pipes[0];

		if (pipe->mode_on || pipe->frame_pending)
			return EBUSY;
		error = dpu_scanout_release(pipe);
		if (error)
			return error;
		free(fixture->dpu->base);
		free(fixture->dpu);
		fixture->dpu = NULL;
	}
	for (unsigned int i = 0; i < ARRAY_SIZE(fixture->child); i++) {
		if (!fixture->child[i].registered)
			continue;
		error = irq_unregister_handler(fixture->child_irq[i], child_irq,
					       &fixture->child[i]);
		if (error)
			return error;
		fixture->child[i].registered = false;
	}
	if (fixture->probed || fixture->dev.remove_pending) {
		error = fixture->driver->remove(&fixture->dev);
		if (error)
			return error;
		fixture->probed = false;
		fixture->dev.remove_pending = false;
	}
	return 0;
}

/* A command panel responds to an armed CTL kick with TE, then DMA done. */
static bool panel_event(struct mdss_fixture *fixture, bool done)
{
	qcom_dpu *dpu = fixture->dpu;
	qcom_dpu_pipe *pipe = &dpu->pipes[0];
	uint32_t ctl = dpu->variant->ctl[0], intf = dpu->variant->intf[1];
	struct dpu_irq source = done ? dpu_frame_irq(pipe) : dpu_vblank_irq(pipe);
	const struct dpu_irq_regs *bank = dpu_irq_bank(dpu, source.bank);
	bool handled;

	if (!dpu_read(dpu, ctl + CTL_START) || !dpu_read(dpu, intf + INTF_TE_ENABLE) ||
	    !bank || !(dpu_read(dpu, bank->enable) & BIT(source.bit)))
		return false;
	dpu_write(dpu, bank->clear, 0);
	if (done) {
		dpu_block_write(dpu, ctl, CTL_FLUSH, 0);
		dpu_block_write(dpu, ctl, CTL_START, 0);
	}
	dpu_write(dpu, bank->status, BIT(source.bit));
	fixture->regs[MDSS_TEST_STATUS] = BIT(0);
	handled = irq_dispatch_domain(fixture->root, MDSS_TEST_PARENT, MDSS_TEST_PARENT);
	/* RAM registers require the model to implement the handler's W1C writes. */
	if (dpu_read(dpu, bank->clear) & BIT(source.bit)) {
		dpu_write(dpu, bank->status, 0);
		dpu_write(dpu, bank->clear, 0);
		fixture->regs[MDSS_TEST_STATUS] = 0;
	}
	return handled;
}

static int command_panel_case(struct mdss_fixture *fixture,
			      const qcom_dpu_variant *variant)
{
	const display_timing mode = {
		.clock_khz = 1000, .hdisplay = 8, .hsync_start = 10, .hsync_end = 12,
		.htotal = 14, .vdisplay = 4, .vsync_start = 5, .vsync_end = 6, .vtotal = 8,
	};
	uint32_t pixels[32] = {0};
	display_layer_view layer = {
		.info = {
			.state = { .visible = true, .opacity = 255 },
			.width = 8, .height = 4, .stride = 32, .buffer_size = sizeof(pixels),
			.format = FORMAT_BGRA8888,
		},
		.buffer = pixels,
	};
	device consumer = { .of = { .fdt = &fixture->tree } };
	qcom_dpu *dpu;
	qcom_dpu_pipe *pipe;
	irq_type type;
	int r;

#define require_panel(condition, message) do { \
	if (!check(condition, message)) \
		return EIO; \
} while (0)
	dpu = fixture->dpu = zalloc(sizeof(*dpu));
	if (!dpu)
		return ENOMEM;
	dpu->variant = variant;
	dpu->base = zalloc(dpu->variant->maximum_offset + 4);
	if (!dpu->base)
		return ENOMEM;
	dpu->dev = &fixture->dev;
	dpu->vsync_rate = 19200000;
	spinlock_init(&dpu->irq_lock);
	fixture->pipeline.initialized = true;
	pipe = &dpu->pipes[0];
	pipe->dpu = dpu;
	pipe->bound = true;
	pipe->intf_id = 1;
	pipe->active_dma = UINT64_MAX;
	pipe->crtc.private = pipe;
	pipe->crtc.pipeline = &fixture->pipeline;
	pipe->plane.private = pipe;
	pipe->commit_nonblocking = true;
	completion_init(&pipe->frame_done, "mdss-command-frame");
	consumer.of.node = of_path_offset(fixture->tree, "/display-controller/dpu");
	r = of_irq_get(&consumer.of, 0, &fixture->dpu_irq, &type);
	require_panel(!r && type == IRQ_TYPE_LEVEL_HIGH &&
		irq_get_data(fixture->parent)->hwirq == MDSS_TEST_PARENT &&
		irq_get_data(fixture->parent)->type == IRQ_TYPE_LEVEL_HIGH &&
		irq_get_data(fixture->dpu_irq)->hwirq == 0,
		"vendor SPI 83 level-high route resolves through MDSS child zero");
	r = irq_register(fixture->dpu_irq, dpu_irq_handler, dpu, "mdss-command-dpu");
	if (r)
		return r;
	fixture->dpu_registered = true;
	irq_enable(fixture->dpu_irq);
	r = dma_set_mask_and_coherent(&fixture->dev, UINT32_MAX);
	if (!r)
		r = dpu_crtc_ops.atomic_enable(&pipe->crtc, &mode);
	require_panel(!r, "the catalog enables a native command panel with interface TE");
	for (unsigned int frame = 0; frame < 2; frame++) {
		uint64_t events = pipe->frame_events, vblank = pipe->crtc.vblank_count;
		unsigned int kicks = pipe->command_kicks;

		pixels[0]++;
		r = dpu_plane_ops.commit(&pipe->plane, &pipe->crtc, &mode, &layer, 1);
		if (!r)
			r = dpu_crtc_ops.atomic_flush(&pipe->crtc);
		require_panel(!r && pipe->frame_pending && pipe->command_kicks == kicks + 1,
			"native framebuffer update submits a fresh command CTL kick");
		if (!frame && variant == &dpu_v12_4_eliza) {
			pipe->commit_nonblocking = false;
			r = dpu_crtc_ops.atomic_flush(&pipe->crtc);
			pipe->commit_nonblocking = true;
			require_panel(r == ETIMEDOUT && pipe->frame_pending &&
				pipe->frame_events == events && pipe->crtc.vblank_count == vblank,
				"the first commit times out safely with both TE and DMA done absent");
		}
		require_panel(panel_event(fixture, false) && pipe->frame_pending &&
			pipe->frame_events == events && pipe->crtc.vblank_count == vblank + 1,
			"panel TE crosses MDSS and reports vblank while DMA remains pending");
		irq_disable(fixture->dpu_irq);
		require_panel(!panel_event(fixture, true) && pipe->frame_pending &&
			pipe->frame_events == events,
			"masked MDSS child cannot complete an otherwise finished panel transfer");
		irq_enable(fixture->dpu_irq);
		r = !irq_dispatch_domain(fixture->root, MDSS_TEST_PARENT, MDSS_TEST_PARENT);
		require_panel(!r &&
			!wait_for_completion_timeout(&pipe->frame_done, 500) &&
			pipe->frame_events == events + 1 && !pipe->frame_pending,
			"MDSS unmask delivers pingpong done and completes the real frame waiter");
		dpu_write(dpu, dpu_irq_bank(dpu, dpu_frame_irq(pipe).bank)->status, 0);
		dpu_write(dpu, dpu_irq_bank(dpu, dpu_frame_irq(pipe).bank)->clear, 0);
		fixture->regs[MDSS_TEST_STATUS] = 0;
		require_panel(!dpu_crtc_ops.atomic_flush(&pipe->crtc) && pipe->active_slot,
			"completed command scanout accepts the next console update");
	}
	r = dpu_crtc_ops.atomic_disable_checked(&pipe->crtc);
	require_panel(r == ETIMEDOUT && pipe->stop_pending && panel_event(fixture, true),
		"checked stop retains ownership until its own command completion");
	require_panel(!dpu_crtc_ops.atomic_disable_checked(&pipe->crtc) &&
		!dpu_plane_ops.disable_checked(&pipe->plane, &pipe->crtc),
		"panel stop completion permits coherent scanout retirement");
	pipe->dsc = (display_dsc_config) {
		.dsc_version_major = 1, .dsc_version_minor = 2,
		.bits_per_component = 8, .line_buf_depth = 9, .bits_per_pixel = 128,
		.pic_width = 1440, .pic_height = 2560, .slice_width = 720,
		.slice_height = 16, .slice_count = 2, .slice_chunk_size = 720,
		.initial_xmit_delay = 512, .convert_rgb = true,
	};
	pipe->dsc_configured = true;
	{
		const display_timing compressed = {
			.clock_khz = 245822, .hdisplay = 1440, .hsync_start = 1540,
			.hsync_end = 1556, .htotal = 1588, .vdisplay = 2560,
			.vsync_start = 2570, .vsync_end = 2572, .vtotal = 2580,
		};

		r = dpu_crtc_ops.atomic_enable(&pipe->crtc, &compressed);
		/* DSC 1.2: the encoder binds itself; the ping-pong has no DSC mode. */
		require_panel(!r && !dpu_read(dpu, 0x69000 + PP_DSC_MODE) &&
			(dpu_read(dpu, 0x80000 + DSC_CTL_BASE_EVEN + DSC_CFG) & BIT(0)) &&
			!dpu_read(dpu, 0x80000 + DSC_CTL_BASE_EVEN + DSC_CTL) &&
			(dpu_read(dpu, 0x35000 + INTF_CONFIG2) & (BIT(0) | BIT(12))) ==
			(BIT(0) | BIT(12)),
			"compression uses the first DSC engine and its matching interface pixel bus");
	}
	require_panel(!dpu_crtc_ops.atomic_disable_checked(&pipe->crtc),
		"retire the idle compressed panel configuration");
	return 0;
#undef require_panel
}

static int fixture_cleanup(struct mdss_fixture *fixture)
{
	int error = fixture_stop(fixture);

	if (error)
		return error;
	if (fixture->supply) {
		error = regulator_unregister(fixture->supply);
		if (error)
			return error;
		fixture->supply = NULL;
	}
	if (fixture->root) {
		error = irq_domain_dispose_mappings(fixture->root);
		if (!error)
			error = irq_domain_remove(fixture->root);
		if (error)
			return error;
		fixture->root = NULL;
	}
	return 0;
}

static int supply_enable(regulator_dev *rdev)
{
	struct mdss_fixture *fixture = regulator_get_drvdata(rdev);

	fixture->enables++;
	return 0;
}

static int supply_disable(regulator_dev *rdev)
{
	struct mdss_fixture *fixture = regulator_get_drvdata(rdev);

	fixture->disables++;
	return 0;
}

static int supply_voltage_get(regulator_dev *rdev)
{
	struct mdss_fixture *fixture = regulator_get_drvdata(rdev);

	fixture->voltage_reads++;
	return 1;
}

static int supply_voltage_set(regulator_dev *rdev, unsigned int selector)
{
	struct mdss_fixture *fixture = regulator_get_drvdata(rdev);

	if (!fixture->voltage_writes++)
		fixture->first_selector = selector;
	return selector < 2 ? 0 : EINVAL;
}

static int mdss_supply_case(bool has_supply, bool voltage_controlled, bool provider_ready)
{
	static const regulator_ops switch_ops = {
		.enable = supply_enable, .disable = supply_disable,
	};
	static const regulator_ops ops = {
		.enable = supply_enable, .disable = supply_disable,
		.get_voltage_sel = supply_voltage_get,
		.set_voltage_sel = supply_voltage_set,
	};
	regulator_desc desc = {
		.name = "mdss-test-supply", .ops = voltage_controlled ? &ops : &switch_ops,
		.n_voltages = voltage_controlled ? 2 : 0,
		.min_uV = 600000, .uV_step = 100000,
	};
	struct mdss_fixture *fixture = zalloc(sizeof(*fixture));
	regulator_config config;
	bool vote = has_supply && provider_ready;
	int expected = has_supply && !provider_ready ? EPROBE_DEFER : ERANGE;
	int error = EIO, cleanup;

	if (!fixture)
		return ENOMEM;
	memcpy(fixture->dev.id, "mdss-supply-fixture", sizeof("mdss-supply-fixture"));
	if (fixture_tree(fixture, "qcom,sde-kms") ||
	    (has_supply &&
	     fdt_setprop_u32(fixture->tree, fixture->dev.of.node, "sde-vdd-supply", 0x200)))
		goto out;
	fixture->driver = driver_find_by_compatible("qcom,sde-kms", strlen("qcom,sde-kms"),
						  &fixture->dev.of.match);
	if (!fixture->driver)
		goto out;
	fixture->dev.data = zalloc(fixture->driver->data_size);
	if (!fixture->dev.data)
		goto out;
	config = (regulator_config) {
		.dev = &fixture->dev, .of_node = &fixture->dev.of, .driver_data = fixture,
	};
	if (vote) {
		fixture->supply = regulator_register(&desc, &config);
		if (!fixture->supply)
			goto out;
	}
	/* Stop at the deliberately truncated DPU aperture. */
	fixture->resource = (device_mem) {
		.base = (uintptr_t)fixture->regs, .length = sizeof(fixture->regs),
	};
	fixture->dev.res = &fixture->resource;
	if (!check(fixture->driver->probe(&fixture->dev) == expected,
		   expected == EPROBE_DEFER ? "wait for a declared supply provider" :
		   "reach DPU validation after resolving core supply requirements"))
		goto out;
	check(fixture->enables == vote && fixture->disables == vote,
	      "only vote on an available supply and balance the vote");
	check(voltage_controlled ? fixture->voltage_reads && fixture->voltage_writes &&
	      fixture->first_selector == 1 :
	      !fixture->voltage_reads && !fixture->voltage_writes,
	      "retain the boot voltage only on supplies with selectors");
	error = 0;
out:
	cleanup = fixture_cleanup(fixture);
	check(!cleanup, "retire the supply fixture");
	if (cleanup) {
		retained = fixture;
		return cleanup;
	}
	free(fixture->dev.data);
	free(fixture);
	return error;
}

/*
 * The MDSS's IOMMU has a driver but has not probed: probe waits for it,
 * as Linux's driver core does, before it touches anything a firmware
 * scanout may run on (mode 0). An iommus entry that does not resolve
 * (mode 1) or an empty iommus list (mode 2) fails probe, equally early.
 * The supply is the probe's first hardware change.
 */
static int mdss_iommu_defer_case(unsigned int mode)
{
	static const regulator_ops ops = {
		.enable = supply_enable, .disable = supply_disable,
	};
	static const char *const iommu_compatibles[] = {
		"qcom,smmu-v2", "arm,mmu-500", "arm,smmu-v3",
	};
	regulator_desc desc = { .name = "mdss-test-supply", .ops = &ops };
	struct mdss_fixture *fixture = zalloc(sizeof(*fixture));
	regulator_config config;
	const fdt32_t iommus[] = {
		cpu_to_fdt32(0x300), cpu_to_fdt32(0x800), cpu_to_fdt32(mode == 1 ? 0x999 : 0x300),
		cpu_to_fdt32(0x801),
	};
	const char *compatible = NULL;
	device probe = {0};
	int error = EIO, cleanup, node, r;

	if (!fixture)
		return ENOMEM;
	/* the waited-for IOMMU needs a driver this kernel has */
	for (unsigned int i = 0; i < ARRAY_SIZE(iommu_compatibles) && !compatible; i++)
		if (driver_find_by_compatible(iommu_compatibles[i], strlen(iommu_compatibles[i]),
					      &probe.of.match))
			compatible = iommu_compatibles[i];
	if (!compatible) {
		log_info("MDSS IOMMU wait not checked: this kernel has no IOMMU driver");
		free(fixture);
		return 0;
	}
	memcpy(fixture->dev.id, "mdss-iommu-fixture", sizeof("mdss-iommu-fixture"));
	if (fixture_tree(fixture, "qcom,sde-kms") ||
	    fdt_setprop_u32(fixture->tree, fixture->dev.of.node, "sde-vdd-supply", 0x200) ||
	    (node = fdt_add_subnode(fixture->tree, 0, "iommu")) < 0 ||
	    fdt_setprop_string(fixture->tree, node, "compatible", compatible) ||
	    fdt_setprop_u32(fixture->tree, node, "#iommu-cells", 1) ||
	    fdt_setprop_u32(fixture->tree, node, "phandle", 0x300))
		goto out;
	fixture->dev.of.node = fdt_path_offset(fixture->tree, "/display-controller");
	if (fdt_setprop(fixture->tree, fixture->dev.of.node, "iommus", iommus, mode == 2 ? 0 : sizeof(iommus)))
		goto out;
	fixture->driver = driver_find_by_compatible("qcom,sde-kms", strlen("qcom,sde-kms"),
						  &fixture->dev.of.match);
	if (!fixture->driver)
		goto out;
	fixture->dev.data = zalloc(fixture->driver->data_size);
	if (!fixture->dev.data)
		goto out;
	config = (regulator_config) {
		.dev = &fixture->dev, .of_node = &fixture->dev.of, .driver_data = fixture,
	};
	fixture->supply = regulator_register(&desc, &config);
	if (!fixture->supply)
		goto out;
	fixture->resource = (device_mem) {
		.base = (uintptr_t)fixture->regs, .length = sizeof(fixture->regs),
	};
	fixture->dev.res = &fixture->resource;
	r = fixture->driver->probe(&fixture->dev);
	if (mode)
		check(r && r != EPROBE_DEFER && r != ERANGE,
		      "fail probe on an iommus list that is empty or does not resolve");
	else
		check(r == EPROBE_DEFER, "wait for the IOMMU of the MDSS");
	if (mode == 1) {
		/*
		 * Through the driver core, as boot probes it: a display DMA
		 * context below this MDSS never attaches while the MDSS failed
		 * before deciding (the core holds a child of a failed parent),
		 * nor once it started without deciding for this context.
		 */
		device context = {0};
		int probed;

		fixture->dev.driver = fixture->driver;
		fixture->dev.status = DEVICE_FAILED;
		node = fdt_add_subnode(fixture->tree, fixture->dev.of.node, "context");
		if (node >= 0 && !fdt_setprop_string(fixture->tree, node, "compatible", "qcom,smmu_sde_unsec")) {
			context.of = (of_node){ .fdt = &fixture->tree,
				.node = fdt_subnode_offset(fixture->tree, fixture->dev.of.node, "context") };
			context.parent = &fixture->dev;
			strlcpy(context.id, "mdss-test-context", sizeof(context.id));
			context.driver = driver_find_by_compatible("qcom,smmu_sde_unsec",
								   strlen("qcom,smmu_sde_unsec"), &context.of.match);
			context.data = context.driver ? zalloc(context.driver->data_size ?: 1) : NULL;
			probed = context.data ? driver_call_probe(&context) : ENOMEM;
			check(probed == ENODEV && context.parent_failed &&
			      context.status != DEVICE_STARTED && context.status != DEVICE_DEFERRED &&
			      !iommu_device_is_attached(&context),
			      "a display context of an MDSS that failed before deciding is held, never attaches");
			fixture->dev.status = DEVICE_STARTED;
			context.status = DEVICE_NONE;
			probed = context.data ? driver_call_probe(&context) : ENOMEM;
			/* refused by the context driver's own check, not by a later probe step */
			check(probed == ENODEV && context.status != DEVICE_STARTED &&
			      !iommu_device_is_attached(&context) && context.driver->probe_check &&
			      context.driver->probe_check(&context) == ENODEV,
			      "a display context its started MDSS never decided for never attaches");
			if (context.status == DEVICE_STARTED)
				(void)driver_call_remove(&context);
			free(context.data);
		} else {
			check(false, "add a display context to the failed MDSS");
		}
		fixture->dev.driver = NULL;
		fixture->dev.status = DEVICE_NONE;
	}
	check(!fixture->enables && !fixture->disables,
	      "change no hardware state before the IOMMUs are known");
	error = 0;
out:
	cleanup = fixture_cleanup(fixture);
	check(!cleanup, "retire the IOMMU wait fixture");
	if (cleanup) {
		retained = fixture;
		return cleanup;
	}
	free(fixture->dev.data);
	free(fixture);
	return error;
}

static int gdsc_power_on(power_domain *domain)
{
	struct mdss_fixture *fixture = domain->private;

	fixture->gdsc_ons++;
	return 0;
}

static int gdsc_power_off(power_domain *domain)
{
	struct mdss_fixture *fixture = domain->private;

	fixture->gdsc_offs++;
	return 0;
}

static const power_domain_ops gdsc_ops = {
	.power_on = gdsc_power_on, .power_off = gdsc_power_off,
};

/*
 * After the failed probe and the next probe's power acquisition, before
 * the later remove: what the scanout still has, and nothing taken twice.
 */
static int takeover_held(void *arg, bool held)
{
	struct mdss_fixture *fixture = arg;
	bool kept = fixture->voltage_writes_kept != UINT_MAX;

	check(held == kept, kept ? "a failed probe holds a kept scanout's power" :
	      "a failed probe without a kept scanout holds nothing");
	if (kept) {
		check(!fixture->gdsc_offs && !fixture->disables &&
		      fixture->voltage_writes == fixture->voltage_writes_kept,
		      "the held GDSC, supply and core voltage stay as they were");
		check(fixture->gdsc_ons == 1 && fixture->enables == 1,
		      "the next probe continues with the held power instead of taking it again");
	}
	else
		check(fixture->gdsc_offs == 1 && fixture->disables == 1,
		      "a failed probe without a kept scanout powers its votes off");
	return 0;
}

/*
 * A probe that fails after keeping a firmware scanout leaves the power it
 * runs on as firmware left it: the GDSC stays on, the voltage-controlled
 * core supply stays enabled at its voltage, and the next probe continues
 * with them; a later remove releases each exactly once. Without a kept
 * scanout the failed probe releases everything as before.
 */
static int mdss_failed_takeover_case(bool kept)
{
	static const regulator_ops ops = {
		.enable = supply_enable, .disable = supply_disable,
		.get_voltage_sel = supply_voltage_get,
		.set_voltage_sel = supply_voltage_set,
	};
	regulator_desc desc = {
		.name = "mdss-test-supply", .ops = &ops, .n_voltages = 2,
		.min_uV = 600000, .uV_step = 100000,
	};
	struct mdss_fixture *fixture = zalloc(sizeof(*fixture));
	regulator_config config;
	regulator *supply = NULL;
	power_domain_handle *gdsc = NULL;
	bool registered = false;
	bool supply_enabled = false;
	int error = EIO, cleanup, node, voltage;

	if (!fixture)
		return ENOMEM;
	memcpy(fixture->dev.id, "mdss-takeover-fixture", sizeof("mdss-takeover-fixture"));
	if (fixture_tree(fixture, "qcom,sde-kms") ||
	    fdt_setprop_u32(fixture->tree, fixture->dev.of.node, "sde-vdd-supply", 0x200) ||
	    (node = fdt_add_subnode(fixture->tree, 0, "gdsc")) < 0 ||
	    fdt_setprop_u32(fixture->tree, node, "#power-domain-cells", 0) ||
	    fdt_setprop_u32(fixture->tree, node, "phandle", 0x500) ||
	    (node = fdt_add_subnode(fixture->tree, 0, "gdsc-user")) < 0 ||
	    fdt_setprop_u32(fixture->tree, node, "power-domains", 0x500))
		goto out;
	fixture->dev.of.node = fdt_path_offset(fixture->tree, "/display-controller");
	config = (regulator_config) {
		.dev = &fixture->dev, .of_node = &fixture->dev.of, .driver_data = fixture,
	};
	fixture->supply = regulator_register(&desc, &config);
	if (!fixture->supply || !(supply = regulator_get(&fixture->dev, "sde-vdd")))
		goto out;
	/* as probe does: hold the boot voltage, then enable */
	voltage = regulator_get_voltage(supply);
	if (voltage <= 0 || regulator_set_voltage(supply, voltage, INT_MAX) || regulator_enable(supply))
		goto out;
	supply_enabled = true;
	strlcpy(fixture->gdsc_dev.id, "mdss-test-gdsc", sizeof(fixture->gdsc_dev.id));
	fixture->gdsc_dev.status = DEVICE_STARTED;
	fixture->gdsc = (power_domain) {
		.name = "mdss-test-gdsc", .ops = &gdsc_ops, .private = fixture,
	};
	fixture->gdsc_domains[0] = &fixture->gdsc;
	fixture->gdsc_provider = (power_domain_provider) {
		.dev = &fixture->gdsc_dev, .domains = fixture->gdsc_domains, .num_domains = 1,
		.of_fdt = fixture->tree, .of_node = fdt_path_offset(fixture->tree, "/gdsc"),
		.of_node_valid = true,
	};
	if (power_domain_provider_register(&fixture->gdsc_provider))
		goto out;
	registered = true;
	strlcpy(fixture->gdsc_user.id, "mdss-test-gdsc-user", sizeof(fixture->gdsc_user.id));
	fixture->gdsc_user.of = (of_node) {
		.fdt = &fixture->tree, .node = fdt_path_offset(fixture->tree, "/gdsc-user"),
	};
	if (!(gdsc = power_domain_get_index(&fixture->gdsc_user, 0)) || power_domain_power_on(gdsc))
		goto out;
	fixture->voltage_writes_kept = kept ? fixture->voltage_writes : UINT_MAX;
	check(fixture->gdsc_ons == 1 && fixture->enables == 1, "power the model GDSC and supply");
	check(!qcom_mdss_failed_probe_selftest(supply, gdsc, kept, takeover_held, fixture),
	      "release a failed probe, then remove");
	supply = NULL;
	gdsc = NULL;
	check(fixture->gdsc_offs == 1 && fixture->disables == 1 && fixture->enables == 1,
	      "each held power is released exactly once");
	error = 0;
out:
	if (gdsc)
		power_domain_put(gdsc);
	if (supply) {
		if (supply_enabled && regulator_disable(supply))
			error = EIO;
		if (regulator_put_checked(supply))
			error = EIO;
	}
	if (registered && power_domain_provider_unregister(&fixture->gdsc_provider))
		error = EIO;
	cleanup = fixture_cleanup(fixture);
	check(!cleanup, "retire the failed takeover fixture");
	if (cleanup) {
		retained = fixture;
		return cleanup;
	}
	free(fixture->dev.data);
	free(fixture);
	return error;
}

static int split_dsc_panel_case(struct mdss_fixture *fixture)
{
	static const display_dsc_config dsc = {
		.dsc_version_major = 1, .dsc_version_minor = 2,
		.bits_per_component = 8, .line_buf_depth = 9, .bits_per_pixel = 128,
		.pic_width = 1080, .pic_height = 1920, .slice_width = 540,
		.slice_height = 12, .slice_count = 2, .slice_chunk_size = 540,
		.initial_xmit_delay = 512, .convert_rgb = true,
	};
	display_encoder encoder[2] = {{ .index = 0 }, { .index = 1 }};
	device consumer = {0};
	display_plane *plane;
	display_crtc *crtc;
	qcom_dpu *dpu = zalloc(sizeof(*dpu));
	int r;

	if (!dpu)
		return ENOMEM;
	dpu->dev = &fixture->dev;
	dpu->mdss = fixture->dev.data;
	dpu->variant = &dpu_v12_4_eliza;
	dpu->vsync_rate = 19200000;
	spinlock_init(&dpu->irq_lock);
	for (unsigned int i = 0; i < dpu->variant->pipe_count; i++) {
		dpu->pipes[i].dpu = dpu;
		dpu->pipes[i].crtc.index = i;
	}
	r = qcom_dpu_bind_output_topology(dpu, &consumer, QCOM_DPU_INTF_DSI,
					 1, 2, &encoder[0], &plane, &crtc);
	if (!check(!r && crtc == &dpu->pipes[0].crtc && dpu->pipes[0].split_peer == &dpu->pipes[1],
		   "bind two mixers to one DSI interface"))
		goto out;
	r = qcom_dpu_configure_output_mode(dpu, &consumer, &encoder[0], false);
	if (!r)
		r = qcom_dpu_configure_output_dsc(dpu, &consumer, &encoder[0], &dsc, false);
	if (!check(!r && dpu->pipes[0].dsc_configured && dpu->pipes[1].dsc_configured,
		   "configure both DSC encoders for the command panel"))
		goto out;
	r = qcom_dpu_bind_output_topology(dpu, &consumer, QCOM_DPU_INTF_DSI,
					 2, 1, &encoder[1], &plane, &crtc);
	if (!r)
		r = qcom_dpu_configure_output_mode(dpu, &consumer, &encoder[1], false);
	if (!check(!r && crtc == &dpu->pipes[2].crtc && !dpu->pipes[2].dsc_configured,
		   "retain a separate command interface beside the split DSC output"))
		goto out;
	r = 0;
out:
	free(dpu);
	return r ?: (failed ? EIO : 0);
}

static int mdss_cascade_case(const char *compatible)
{
	struct mdss_fixture *fixture = zalloc(sizeof(*fixture));
	unsigned int before;
	int error = EIO, cleanup, node;

#define require(condition, message) do { \
	if (!check(condition, message)) \
		goto out; \
} while (0)
	if (!fixture)
		return ENOMEM;
	memcpy(fixture->dev.id, "mdss-irq-fixture", sizeof("mdss-irq-fixture"));
	fixture->dev.status = DEVICE_PROBING;
	require(!fixture_tree(fixture, compatible), "build a private MDSS interrupt tree");
	fixture->driver = driver_find_by_compatible(compatible, strlen(compatible),
						  &fixture->dev.of.match);
	require(fixture->driver && fixture->driver->probe && fixture->driver->remove,
		"resolve the real MDSS driver for this binding");
	fixture->dev.driver = fixture->driver;
	fixture->dev.data = zalloc(fixture->driver->data_size);
	require(fixture->dev.data, "allocate the real MDSS driver state");
	fixture->resource = (device_mem) {
		.base = (uintptr_t)fixture->regs, .length = sizeof(fixture->regs),
	};
	fixture->dev.res = &fixture->resource;
	fixture->root_chip = (irq_chip) {
		.name = "mdss-test-parent", .disable = parent_mask, .eoi = parent_eoi,
	};
	node = of_path_offset(fixture->tree, "/interrupt-controller");
	fixture->root = irq_domain_create("mdss-test-parent", fixture->tree, node, 128,
					  &fixture->root_chip, &parent_ops, fixture, NULL, 0);
	require(fixture->root, "register a private parent interrupt domain");
	require(!fixture->driver->probe(&fixture->dev), "probe MDSS against RAM registers");
	fixture->probed = true;
	{
		device consumer = {0};
		power_domain_handle *domain;

		consumer.of.fdt = &fixture->tree;
		consumer.of.node = of_path_offset(fixture->tree,
						   "/display-controller/rotator");
		domain = power_domain_get_index(&consumer, 0);
		require(domain, "publish the MDSS power domain");
		require(!power_domain_power_on(domain),
			"power on a consumer of the MDSS power domain");
		power_domain_put(domain);
	}
	fixture->parent = irq_find_mapping(fixture->root, MDSS_TEST_PARENT);
	fixture->children = irq_domain_find(fixture->tree, fixture->dev.of.node);
	require(fixture->parent != IRQ_SPURIOUS && fixture->children,
		"publish the parent action and MDSS child mappings");
	for (unsigned int i = 0; i < ARRAY_SIZE(fixture->child); i++) {
		fixture->child[i].fixture = fixture;
		fixture->child[i].bit = 2 + i * 3;
		fixture->child_irq[i] = irq_find_mapping(fixture->children, fixture->child[i].bit);
		require(fixture->child_irq[i] != IRQ_SPURIOUS &&
			!irq_register(fixture->child_irq[i], child_irq,
				      &fixture->child[i], "mdss-child"),
			"register a local child that deasserts its pending status");
		fixture->child[i].registered = true;
		irq_enable(fixture->child_irq[i]);
	}
	fixture->regs[MDSS_TEST_STATUS] = BIT(2) | BIT(5);
	require(irq_dispatch_domain(fixture->root, MDSS_TEST_PARENT, MDSS_TEST_PARENT) &&
		fixture->child[0].hits == 1 && fixture->child[1].hits == 1 &&
		!fixture->regs[MDSS_TEST_STATUS] && fixture->eois == 1 && !fixture->masks,
		"dispatch and clear both child sources while acknowledging the parent once");
	for (unsigned int i = 0; i < 3; i++)
		require(irq_dispatch_domain(fixture->root, MDSS_TEST_PARENT, MDSS_TEST_PARENT) &&
			fixture->child[0].hits == 1 && fixture->child[1].hits == 1 &&
			fixture->eois == i + 2 && !fixture->masks,
			"claim a cleared-status follow-up without masking or redispatching children");
	fixture->regs[MDSS_TEST_STATUS] = BIT(5);
	require(irq_dispatch_domain(fixture->root, MDSS_TEST_PARENT, MDSS_TEST_PARENT) &&
		fixture->child[1].hits == 2 && fixture->eois == 5 && !fixture->masks,
		"service the next real child interrupt after empty parent deliveries");
	fixture->child[0].consumed = true;
	fixture->regs[MDSS_TEST_STATUS] = BIT(2);
	require(irq_dispatch_domain(fixture->root, MDSS_TEST_PARENT, MDSS_TEST_PARENT) &&
		fixture->child[0].hits == 2 && !fixture->masks,
		"tolerate one child delivery whose status a poller already consumed");
	fixture->regs[MDSS_TEST_STATUS] = BIT(2);
	require(irq_dispatch_domain(fixture->root, MDSS_TEST_PARENT, MDSS_TEST_PARENT) &&
		fixture->child[0].hits == 3 && !fixture->masks,
		"keep delivering a child after an isolated unclaimed interrupt");
	irq_disable(fixture->child_irq[0]);
	fixture->regs[MDSS_TEST_STATUS] = BIT(2);
	require(!irq_dispatch_domain(fixture->root, MDSS_TEST_PARENT, MDSS_TEST_PARENT) &&
		fixture->child[0].hits == 3 && !fixture->masks,
		"leave a masked child undispatched and report only the parent miss");
	fixture->regs[MDSS_TEST_STATUS] = 0;
	irq_enable(fixture->child_irq[0]);
	require(!command_panel_case(fixture, !strcmp(compatible, "qcom,mdss") ?
				    &dpu_v12_4_eliza : &dpu_v9_0_sm8550),
		"complete command panel frames through native MDSS");
	if (!strcmp(compatible, "qcom,mdss"))
		require(!split_dsc_panel_case(fixture), "configure two independent downstream DSI outputs");
	before = fixture->masks;
	require(!fixture_stop(fixture) && fixture->masks == before + 1 &&
		!irq_domain_find(fixture->tree, fixture->dev.of.node),
		"remove the exact parent action and mask its line during teardown");
	before = fixture->masks;
	require(!fixture_cleanup(fixture) && fixture->masks == before + 1,
		"dispose the quiesced parent mapping with exactly one final mask");
	error = 0;
out:
	cleanup = fixture_cleanup(fixture);
	check(!cleanup, "retire every child action, parent action and private domain");
	if (cleanup) {
		retained = fixture;
		return cleanup;
	}
	free(fixture->dev.data);
	free(fixture);
	return error;
#undef require
}

static int qcom_mdss_selftest(void)
{
	int error;

	if (retained)
		return EBUSY;
	passed = failed = 0;
	error = mdss_cascade_case("qcom,sm8750-mdss");
	if (!error)
		error = mdss_cascade_case("qcom,mdss");
	if (!error)
		error = mdss_supply_case(true, false, true);
	if (!error)
		error = mdss_supply_case(true, true, true);
	if (!error)
		error = mdss_supply_case(true, false, false);
	if (!error)
		error = mdss_supply_case(false, false, false);
	if (!error)
		error = mdss_iommu_defer_case(0);
	if (!error)
		error = mdss_iommu_defer_case(1);
	if (!error)
		error = mdss_iommu_defer_case(2);
	if (!error)
		error = mdss_failed_takeover_case(false);
	if (!error)
		error = mdss_failed_takeover_case(true);
	check(!qcom_mdss_fetch_takeover_selftest(),
	      "a display context attaches only once no firmware scanout reads through its tables");
	log_info("MDSS cascade self test done: %u passed, %u failed", passed, failed);
	return error ?: (failed ? EIO : 0);
}

REGISTER_DRIVER_SELFTEST(qcom_mdss, "qcom-mdss", "MDSS chained-parent IRQ ownership",
			 qcom_mdss_selftest, SELFTEST_DEFAULT);
