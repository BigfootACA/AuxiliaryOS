// SPDX-License-Identifier: LGPL-3.0-or-later
/* Interface TE, distinct IRQ banks and checked command scanout retirement. */
#define TAG "qcom-dpu-command-test"
#include "../../drivers/interaction/display/qcom/dpu/catalog/catalog.h"
#include "../../drivers/interaction/display/qcom/dpu/internal.h"
#include <kernel/tests/selftest.h>
#include <stdlib.h>

struct command_fixture {
	qcom_dpu dpu;
	device dev, output;
	display_pipeline pipeline;
	qcom_dpu_variant variant;
	struct dpu_irq_regs banks[DPU_IRQ_BANK_COUNT];
	uint8_t *registers;
	uint8_t tree[4096];
	fdt holder;
	task *worker;
	completion worker_ready;
	bool stop_worker, observed_owned, reset_worker;
};

static struct command_fixture *retained;
static unsigned int passed, failed;
static const display_timing mode = {
	.clock_khz = 1000,
	.hdisplay = 8,
	.hsync_start = 10,
	.hsync_end = 12,
	.htotal = 14,
	.vdisplay = 4,
	.vsync_start = 5,
	.vsync_end = 6,
	.vtotal = 8,
};

static void check(bool good, const char *message)
{
	if (good)
		passed++;
	else {
		failed++;
		log_error("FAIL: %s", message);
	}
}

static int source_tree(struct command_fixture *fixture)
{
	fdt tree = fixture->tree;
	int node, ports, port, endpoint;

	if (fdt_create_empty_tree(tree, sizeof(fixture->tree)))
		return EIO;
	node = fdt_add_subnode(tree, 0, "dsi");
	if (node < 0)
		return EIO;
	ports = fdt_add_subnode(tree, node, "ports");
	if (ports < 0 || fdt_setprop_u32(tree, ports, "#address-cells", 1) ||
	    fdt_setprop_u32(tree, ports, "#size-cells", 0))
		return EIO;
	port = fdt_add_subnode(tree, ports, "port@1");
	if (port < 0 || fdt_setprop_u32(tree, port, "reg", 1))
		return EIO;
	endpoint = fdt_add_subnode(tree, port, "endpoint");
	if (endpoint < 0)
		return EIO;
	fixture->holder = tree;
	fixture->output.of = (of_node) {
	    .fdt = &fixture->holder,
	    .node = fdt_path_offset(tree, "/dsi"),
	};
	return 0;
}

static int set_source(struct command_fixture *fixture, const char *source)
{
	fdt tree = fixture->tree;
	int endpoint = fdt_path_offset(tree, "/dsi/ports/port@1/endpoint");

	if (endpoint < 0)
		return EIO;
	return fdt_setprop_string(tree, endpoint, "qcom,te-source", source) ? EIO : 0;
}

static void source_tests(struct command_fixture *fixture)
{
	uint8_t source = 0xff;
	int endpoint, r;
	const char malformed[] = {'t', 'i', 'm', 'e', 'r', '0'};

	r = dpu_parse_te_source(&fixture->dpu, &fixture->output, &source);
	check(!r && !source, "an absent mainline TE source selects the documented primary GPIO");
	r = set_source(fixture, "mdp_vsync_e");
	if (!r)
		r = dpu_parse_te_source(&fixture->dpu, &fixture->output, &source);
	check(!r && source == 2, "parse an explicit endpoint TE GPIO without rewriting the graph");
	r = set_source(fixture, "timer1");
	if (!r)
		r = dpu_parse_te_source(&fixture->dpu, &fixture->output, &source);
	check(r == ENOTSUP, "reject an unsupported watchdog source rather than selecting another");
	r = set_source(fixture, "timer0");
	if (!r)
		r = dpu_parse_te_source(&fixture->dpu, &fixture->output, &source);
	check(!r && source == 15, "accept the timer0 source provided by the catalog capability");
	r = set_source(fixture, "unknown");
	if (!r)
		r = dpu_parse_te_source(&fixture->dpu, &fixture->output, &source);
	check(r == EINVAL, "reject a TE source outside the binding enumeration");
	endpoint = fdt_path_offset(fixture->tree, "/dsi/ports/port@1/endpoint");
	r = fdt_setprop(fixture->tree, endpoint, "qcom,te-source", malformed, sizeof(malformed));
	if (!r)
		r = dpu_parse_te_source(&fixture->dpu, &fixture->output, &source);
	check(r == EINVAL, "reject malformed endpoint source data before touching hardware");
}

static void inject_irq(struct command_fixture *fixture, uint32_t top0, uint32_t top2, uint32_t te1,
		       uint32_t te2)
{
	qcom_dpu *dpu = &fixture->dpu;

	dpu_write(dpu, 0x014, top0);
	dpu_write(dpu, 0x00c, top2);
	dpu_write(dpu, 0x35804, te1);
	dpu_write(dpu, 0x36804, te2);
	(void)dpu_irq_handler(0, dpu);
	/* RAM needs explicit W1C emulation after the native IRQ handler runs. */
	dpu_write(dpu, 0x014, 0);
	dpu_write(dpu, 0x00c, 0);
	dpu_write(dpu, 0x35804, 0);
	dpu_write(dpu, 0x36804, 0);
}

static void irq_handoff_test(struct command_fixture *fixture)
{
	qcom_dpu *dpu = &fixture->dpu;
	const struct dpu_irq_regs *bank = dpu_irq_bank(dpu, DPU_IRQ_TOP2);

	dpu_write(dpu, DPU_TOP_INTR_STATUS, BIT(0));
	dpu_irq_handoff_from_firmware(dpu);
	/* RAM needs explicit W1C emulation for the top status register. */
	dpu_write(dpu, DPU_TOP_INTR_STATUS, 0);
	check(!dpu_read(dpu, DPU_TOP_INTR_STATUS) &&
	      !dpu_read(dpu, DPU_TOP_INTR_EN) && dpu->irq_consumed &&
	      dpu_irq_handler(0, dpu) && !dpu->irq_consumed &&
	      !dpu_irq_handler(0, dpu),
	      "firmware top status is retired and claims exactly one in-flight child IRQ");
	dpu_irq_handoff_from_firmware(dpu);
	check(!dpu->irq_consumed && !dpu_irq_handler(0, dpu),
	      "an empty pre-handler state does not fabricate an interrupt");
	dpu_write(dpu, bank->enable, BIT(30));
	dpu_write(dpu, bank->status, BIT(30));
	dpu_irq_handoff_from_firmware(dpu);
	check(dpu->irq_consumed && !dpu_read(dpu, bank->enable) &&
	      dpu_read(dpu, bank->clear) == UINT32_MAX,
	      "retire firmware interrupts from later banks before unmasking the cascade");
	dpu_write(dpu, bank->status, 0);
	dpu->irq_consumed = false;
}

static void acknowledge(struct command_fixture *fixture, bool start)
{
	qcom_dpu *dpu = &fixture->dpu;

	for (unsigned int i = 4; i <= 5; i++) {
		dpu_block_write(dpu, dpu->variant->ctl[i], CTL_FLUSH, 0);
		if (start)
			dpu_block_write(dpu, dpu->variant->ctl[i], CTL_START, 0);
	}
}

static int finish_worker(void *arg)
{
	struct command_fixture *fixture = arg;
	qcom_dpu_pipe *pipe = &fixture->dpu.pipes[4];
	uint64_t deadline = timer_read_milliseconds() + 2000;

	complete(&fixture->worker_ready);
	while (!__atomic_load_n(&fixture->stop_worker, __ATOMIC_ACQUIRE)) {
		if (fixture->reset_worker)
			for (unsigned int i = 0; i < fixture->dpu.variant->pipe_count; i++) {
				uint32_t base = fixture->dpu.variant->ctl[i];

				if (dpu_read(&fixture->dpu, base + CTL_SW_RESET) & 1U)
					dpu_block_write(&fixture->dpu, base, CTL_SW_RESET, 0);
			}
		if (pipe->frame_pending) {
			for (unsigned int i = 0; i < ARRAY_SIZE(pipe->scanout); i++) {
				struct qcom_dpu_buffer *slot = &pipe->scanout[i].buffers[0];

				if (slot->cpu && dma_is_coherent_allocation(&fixture->dev,
									    slot->dma, slot->size))
					fixture->observed_owned = true;
			}
			acknowledge(fixture, true);
			inject_irq(fixture, 0, BIT(30) | BIT(31), 0, 0);
		}
		if (timer_read_milliseconds() >= deadline)
			return ETIMEDOUT;
		if (fixture->reset_worker)
			task_yield();
		else
			task_msleep(1);
	}
	return 0;
}

static int start_worker(struct command_fixture *fixture)
{
	int r;

	fixture->stop_worker = false;
	fixture->observed_owned = false;
	completion_init(&fixture->worker_ready, "dpu-command-worker");
	fixture->worker = task_create_kernel_ex("dpu-command-latch", finish_worker, fixture,
						TASK_PRIORITY_DEFAULT, false);
	if (!fixture->worker)
		return ENOMEM;
	r = task_start(fixture->worker);
	if (r) {
		task_free(fixture->worker);
		fixture->worker = NULL;
	}
	if (!r)
		r = wait_for_completion_timeout(&fixture->worker_ready, 500);
	return r;
}

static int join_worker(struct command_fixture *fixture)
{
	int result, r;

	__atomic_store_n(&fixture->stop_worker, true, __ATOMIC_RELEASE);
	r = task_join(fixture->worker, &result);
	if (!r)
		fixture->worker = NULL;
	return r ? r : result;
}

static int reset_test(struct command_fixture *fixture)
{
	qcom_dpu *dpu = &fixture->dpu;
	qcom_dpu_pipe *pipe = &dpu->pipes[4];
	int r, cleanup;

	pipe->mode_on = true;
	r = qcom_dpu_reset_firmware(dpu);
	check(r == EBUSY && !dpu_read(dpu, dpu->variant->ctl[0] + CTL_SW_RESET),
	      "cold fallback cannot reset an active native output");
	pipe->mode_on = false;
	dpu_block_write(dpu, dpu->variant->ctl[0], CTL_TOP, BIT(17));
	dpu_block_write(dpu, 0x35000, INTF_TE_AUTOREFRESH, BIT(31));
	fixture->reset_worker = true;
	r = start_worker(fixture);
	if (r)
		return r;
	r = qcom_dpu_reset_firmware(dpu);
	cleanup = join_worker(fixture);
	fixture->reset_worker = false;
	check(!r && !dpu_read(dpu, dpu->variant->ctl[0] + CTL_TOP) &&
	      !dpu_read(dpu, 0x35000 + INTF_TE_AUTOREFRESH),
	      "a DT without an MDSS reset line uses checked CTL reset and stops autorefresh");
	if (r || cleanup)
		return r ? r : cleanup;
	r = qcom_dpu_reset_firmware(dpu);
	check(r == ETIMEDOUT, "an unacknowledged cold reset cannot be reported as complete");
	dpu_block_write(dpu, dpu->variant->ctl[0], CTL_SW_RESET, 0);
	return 0;
}

static int command_test(struct command_fixture *fixture)
{
	qcom_dpu *dpu = &fixture->dpu;
	qcom_dpu_pipe *pipe = &dpu->pipes[4], *peer = &dpu->pipes[5];
	uint8_t source;
	uint32_t source_base, source_address;
	uint8_t pixels[72];
	display_layer_view layer = {
		.info = {
			.state = { .visible = true, .opacity = 255 },
			.width = 5, .height = 3, .stride = 24, .buffer_size = sizeof(pixels),
			.format = FORMAT_BGRA8888,
		},
		.buffer = pixels,
	};
	int r;

	pipe->te_source = peer->te_source = 14;
	r = dpu_crtc_ops.atomic_enable(&pipe->crtc, &mode);
	check(r == ENOTSUP && !pipe->mode_on && !peer->mode_on &&
		  !dpu_read(dpu, 0x35000 + INTF_TE_ENABLE),
	      "unsupported command states fail before enabling either interface TE");
	r = set_source(fixture, "mdp_vsync_s");
	if (!r)
		r = dpu_parse_te_source(dpu, &fixture->output, &source);
	if (r)
		return r;
	pipe->te_source = peer->te_source = source;
	dpu_block_write(dpu, 0x35000, INTF_MUX, 0xabcd000f);
	dpu_block_write(dpu, 0x36000, INTF_MUX, 0x1234000f);
	dpu_write(dpu, 0x6d000, 0x11223344);
	dpu_write(dpu, 0x6e000, 0x55667788);
	dpu_write(dpu, 0x008, BIT(6));
	dpu_write(dpu, 0x35800, BIT(3));
	r = dpu_crtc_ops.atomic_enable(&pipe->crtc, &mode);
	check(!r && pipe->mode_on && peer->mode_on &&
		  dpu_read(dpu, 0x35000 + INTF_TE_ENABLE) == 1 &&
		  dpu_read(dpu, 0x36000 + INTF_TE_ENABLE) == 1 &&
		  dpu_read(dpu, 0x35000 + INTF_TE_SOURCE) == 1 &&
		  dpu_read(dpu, 0x35000 + INTF_TE_SYNC_HEIGHT) == 16 &&
		  dpu_read(dpu, 0x6d000) == 0x11223344 && dpu_read(dpu, 0x6e000) == 0x55667788,
	      "program interface TE without touching legacy PP TE registers");
	if (r)
		return r;
	check(dpu_read(dpu, 0x35000 + INTF_MUX) == 0xabcd0004 &&
		  dpu_read(dpu, 0x36000 + INTF_MUX) == 0x12340005 &&
		  dpu_read(dpu, 0x19000 + CTL_TOP) == ((0xfU << 28) | BIT(17)) &&
		  !dpu_read(dpu, 0x1a000 + CTL_TOP),
	      "bind explicit PP4/PP5 identities and use the owner's shared command CTL");
	check((dpu_read(dpu, 0x008) & (BIT(30) | BIT(31) | BIT(6))) ==
		      (BIT(30) | BIT(31) | BIT(6)) &&
		  (dpu_read(dpu, 0x35800) & (BIT(2) | BIT(3))) == (BIT(2) | BIT(3)) &&
		  (dpu_read(dpu, 0x36800) & BIT(2)),
	      "arm TOP2 DMA completion and independent interface tear IRQ banks");
	memset(pixels, 0x6a, sizeof(pixels));
	r = dpu_plane_ops.commit(&pipe->plane, &pipe->crtc, &mode, &layer, 1);
	if (r)
		return r;
	memset(pixels, 0, sizeof(pixels));
	check(pipe->scanout[0].buffers[0].cpu &&
		  ((uint8_t *)pipe->scanout[0].buffers[0].cpu)[0] == 0x6a &&
		  dma_is_coherent_allocation(&fixture->dev, pipe->scanout[0].buffers[0].dma,
					    sizeof(pixels)),
	      "modern command scanout owns real coherent pixels after caller storage changes");
	inject_irq(fixture, 0, BIT(30) | BIT(31), 0, 0);
	pipe->firmware_adopted = true;
	r = dpu_crtc_ops.atomic_flush(&pipe->crtc);
	check(r == ETIMEDOUT && pipe->firmware_adopted && pipe->frame_pending && !pipe->active_slot,
	      "first adopted command frame keeps firmware ownership until a real completion");
	acknowledge(fixture, true);
	r = dpu_crtc_ops.atomic_flush(&pipe->crtc);
	check(r == ETIMEDOUT && pipe->frame_pending && pipe->pending_slot == 1,
	      "a stale PP completion cannot latch the subsequently submitted command");
	inject_irq(fixture, 0, 0, BIT(2), BIT(2));
	r = dpu_crtc_ops.atomic_flush(&pipe->crtc);
	check(r == ETIMEDOUT && pipe->frame_pending && pipe->frame_events == pipe->frame_start[0] &&
		  peer->frame_events == pipe->frame_start[1] && pipe->crtc.vblank_count == 1,
	      "interface read-pointer IRQ reports vblank without fabricating command DMA done");
	dpu_write(dpu, 0x010, BIT(30));
	inject_irq(fixture, BIT(30), 0, 0, 0);
	r = dpu_crtc_ops.atomic_flush(&pipe->crtc);
	check(r == ETIMEDOUT && pipe->frame_pending,
	      "the same interrupt bit in a different bank cannot retire PP4");
	inject_irq(fixture, 0, BIT(30), 0, 0);
	r = dpu_crtc_ops.atomic_flush(&pipe->crtc);
	check(r == ETIMEDOUT && pipe->frame_pending && peer->frame_events == pipe->frame_start[1],
	      "one completed PP cannot retire the independent peer command transfer");
	inject_irq(fixture, 0, BIT(31), 0, 0);
	source_base = pipe->multi ? dpu->variant->mixers->sources[pipe->planes.parts[0].source].base :
		dpu->variant->sspp[4];
	source_address = dpu_read(dpu, source_base + SSPP_SRC0_ADDR);
	dpu_block_write(dpu, source_base, SSPP_SRC0_ADDR, source_address ^ 0x1000U);
	r = dpu_crtc_ops.atomic_flush(&pipe->crtc);
	check(r == EIO && pipe->firmware_adopted && !pipe->firmware_completed,
	      "a completion with a stale source address cannot retire the firmware framebuffer");
	dpu_block_write(dpu, source_base, SSPP_SRC0_ADDR, source_address);
	r = dpu_crtc_ops.atomic_flush(&pipe->crtc);
	check(!r && !pipe->frame_pending && pipe->active_slot == 1 && !pipe->firmware_adopted,
	      "both fresh TOP2 completions and cleared CTLs retire firmware ownership");
	r = dpu_crtc_ops.atomic_disable_checked(&pipe->crtc);
	check(r == ETIMEDOUT && pipe->stop_pending && pipe->mode_on && peer->mode_on &&
		  dpu_read(dpu, 0x35000 + INTF_TE_ENABLE) == 1 && pipe->scanout[0].buffers[0].cpu,
	      "command stop timeout retains interface TE, pending state and DMA ownership");
	acknowledge(fixture, false);
	inject_irq(fixture, 0, BIT(30) | BIT(31), 0, 0);
	r = dpu_crtc_ops.atomic_disable_checked(&pipe->crtc);
	check(r == ETIMEDOUT && pipe->stop_pending && pipe->mode_on &&
		  dpu_read(dpu, 0x19000 + CTL_START) == 1,
	      "PP done cannot complete checked stop while CTL START remains asserted");
	r = start_worker(fixture);
	if (r)
		return r;
	r = dpu_crtc_ops.atomic_disable_checked(&pipe->crtc);
	check(!r && !pipe->mode_on && !peer->mode_on && !pipe->frame_pending &&
		  fixture->observed_owned && !dpu_read(dpu, 0x35000 + INTF_TE_ENABLE) &&
		  !dpu_read(dpu, 0x36000 + INTF_TE_ENABLE) &&
		  dpu_read(dpu, 0x35000 + INTF_MUX) == 0xabcd000f &&
		  dpu_read(dpu, 0x36000 + INTF_MUX) == 0x1234000f,
	      "task-injected CTL acknowledgment completes retry before TE and PP mux teardown");
	if (join_worker(fixture))
		return EIO;
	check(dpu_read(dpu, 0x008) == BIT(6) && dpu_read(dpu, 0x35800) == BIT(3) &&
		  !(dpu_read(dpu, 0x36800) & BIT(2)) && pipe->scanout[0].buffers[0].cpu,
	      "stop masks only owned IRQs and leaves the coherent allocation for plane retirement");
	r = dpu_plane_ops.disable_checked(&pipe->plane, &pipe->crtc);
	check(!r && !pipe->scanout[0].buffers[0].cpu && pipe->active_dma == UINT64_MAX,
	      "checked plane cleanup retires the modern command allocation after stop");
	pipe->te_source = peer->te_source = 15;
	r = dpu_crtc_ops.atomic_enable(&pipe->crtc, &mode);
	check(!r && dpu_read(dpu, 0x35000 + INTF_TE_SOURCE) == 15 &&
		  dpu_read(dpu, 0x35000 + INTF_WD_TIMER_LOAD) == 134 &&
		  dpu_read(dpu, 0x35000 + INTF_WD_TIMER_CTL2) == 0x103,
	      "timer0 mode programs the hardware counter from its documented reference rate");
	if (r)
		return r;
	r = dpu_crtc_ops.atomic_disable_checked(&pipe->crtc);
	check(!r && !dpu_read(dpu, 0x35000 + INTF_WD_TIMER_CTL2) &&
		  !dpu_read(dpu, 0x36000 + INTF_WD_TIMER_CTL2),
	      "an idle command mode disables its watchdog source during checked stop");
	fixture->variant = dpu_v12_0_sm8750;
	memcpy(fixture->banks, fixture->variant.irq_banks, sizeof(fixture->banks));
	fixture->banks[DPU_IRQ_INTF2_TE].enable = 0;
	fixture->variant.irq_banks = fixture->banks;
	dpu->variant = &fixture->variant;
	pipe->te_source = peer->te_source = 0;
	r = dpu_crtc_ops.atomic_enable(&pipe->crtc, &mode);
	check(r == ENOTSUP && !pipe->mode_on && !peer->mode_on &&
		  !dpu_read(dpu, 0x35000 + INTF_TE_ENABLE),
	      "missing peer IRQ metadata rejects the pair before partially enabling hardware");
	dpu->variant = &dpu_v12_0_sm8750;
	pipe->dsc = (display_dsc_config) {
		.dsc_version_major = 1, .dsc_version_minor = 2,
		.bits_per_component = 8, .line_buf_depth = 9, .bits_per_pixel = 128,
		.pic_width = 1440, .pic_height = 2560, .slice_width = 360,
		.slice_height = 16, .slice_count = 2, .slice_chunk_size = 360,
		.initial_xmit_delay = 512, .convert_rgb = true,
	};
	peer->dsc = pipe->dsc;
	pipe->dsc_configured = peer->dsc_configured = true;
	const display_timing compressed_mode = {
		.clock_khz = 245822, .hdisplay = 1440, .hsync_start = 1540,
		.hsync_end = 1556, .htotal = 1588, .vdisplay = 2560,
		.vsync_start = 2570, .vsync_end = 2572, .vtotal = 2580,
	};

	r = dpu_crtc_ops.atomic_enable(&pipe->crtc, &compressed_mode);
	check(!r && (dpu_read(dpu, 0x35000 + INTF_CONFIG2) & (BIT(0) | BIT(12))) ==
	      (BIT(0) | BIT(12)) &&
	      (dpu_read(dpu, 0x36000 + INTF_CONFIG2) & (BIT(0) | BIT(12))) ==
	      (BIT(0) | BIT(12)),
	      "compressed command mode configures DSC and the matched wide pixel bus on both links");
	if (r)
		return r;
	r = dpu_crtc_ops.atomic_disable_checked(&pipe->crtc);
	if (r)
		return r;
	pipe->dsc_configured = peer->dsc_configured = false;
	r = dpu_crtc_ops.atomic_enable(&pipe->crtc, &mode);
	check(!r && !(dpu_read(dpu, 0x35000 + INTF_CONFIG2) & (BIT(0) | BIT(12))) &&
	      !(dpu_read(dpu, 0x36000 + INTF_CONFIG2) & (BIT(0) | BIT(12))),
	      "a later uncompressed command mode clears the prior compression bus flags");
	if (r)
		return r;
	return dpu_crtc_ops.atomic_disable_checked(&pipe->crtc);
}

static void legacy_source_tests(struct command_fixture *fixture)
{
	qcom_dpu *dpu = &fixture->dpu;
	static const uint8_t shifts[] = {12, 8, 4, 19};

	dpu->variant = &dpu_v4_0_sdm845;
	for (unsigned int i = 0; i < ARRAY_SIZE(shifts); i++) {
		qcom_dpu_pipe *pipe = &dpu->pipes[i];
		uint32_t saved = 0xa5ffffff;
		int r;

		pipe->intf_id = 2;
		pipe->te_source = 0;
		dpu_write(dpu, DPU_TOP_VSYNC_SEL, saved);
		r = dpu_te_configure(pipe, &mode);
		check(!r && dpu_read(dpu, DPU_TOP_VSYNC_SEL) ==
		      (saved & ~(0xfU << shifts[i])) &&
		      dpu_read(dpu, dpu->variant->pingpong[i] + PP_TEAR_CHECK_EN) == 1,
		      "legacy command TE routes the selected GPIO and preserves other pingpongs");
		dpu_te_disable(pipe);
	}
	dpu->variant = &dpu_v12_0_sm8750;
}

static int qcom_dpu_command_selftest(void)
{
	struct command_fixture *fixture;
	qcom_dpu *dpu;
	qcom_dpu_pipe *pipe;
	int r, cleanup;

	if (retained)
		return EBUSY;
	fixture = zalloc(sizeof(*fixture));
	if (!fixture)
		return ENOMEM;
	dpu = &fixture->dpu;
	dpu->variant = &dpu_v12_0_sm8750;
	fixture->registers = zalloc(dpu->variant->maximum_offset + 4);
	if (!fixture->registers) {
		free(fixture);
		return ENOMEM;
	}
	dpu->dev = &fixture->dev;
	dpu->base = fixture->registers;
	dpu->vsync_rate = 19200000;
	spinlock_init(&dpu->irq_lock);
	fixture->pipeline.initialized = true;
	for (unsigned int i = 0; i < QCOM_DPU_MAX_PIPES; i++) {
		qcom_dpu_pipe *part = &dpu->pipes[i];

		part->dpu = dpu;
		part->plane.private = part;
		part->crtc.private = part;
		part->crtc.pipeline = &fixture->pipeline;
		part->active_dma = UINT64_MAX;
		completion_init(&part->frame_done, "dpu-command-frame");
	}
	pipe = &dpu->pipes[4];
	pipe->bound = dpu->pipes[5].bound = true;
	pipe->split_peer = &dpu->pipes[5];
	dpu->pipes[5].split_owner = pipe;
	pipe->intf_id = 1;
	dpu->pipes[5].intf_id = 2;
	passed = failed = 0;
	irq_handoff_test(fixture);
	legacy_source_tests(fixture);
	r = dma_set_mask_and_coherent(&fixture->dev, UINT32_MAX);
	if (!r)
		r = source_tree(fixture);
	if (!r) {
		source_tests(fixture);
		r = reset_test(fixture);
		if (!r)
			r = command_test(fixture);
	}
	if (fixture->worker) {
		cleanup = join_worker(fixture);
		if (cleanup)
			goto keep;
	}
	if (pipe->mode_on) {
		dpu->variant = &dpu_v12_0_sm8750;
		cleanup = start_worker(fixture);
		if (cleanup)
			goto keep;
		cleanup = dpu_crtc_ops.atomic_disable_checked(&pipe->crtc);
		if (join_worker(fixture) && !cleanup)
			cleanup = EIO;
		if (cleanup)
			goto keep;
	}
	cleanup = dpu_scanout_release(pipe);
	if (cleanup)
		goto keep;
	free(fixture->registers);
	free(fixture);
	log_info("Qualcomm DPU command self test done: %u passed, %u failed", passed, failed);
	return r ? r : (failed ? EIO : 0);
keep:
	retained = fixture;
	return cleanup;
}

REGISTER_DRIVER_SELFTEST(qcom_dpu_command, "qcom-dpu-command",
			 "Qualcomm interface TE and command IRQs", qcom_dpu_command_selftest,
			 SELFTEST_DEFAULT);
