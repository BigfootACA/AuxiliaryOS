// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "qcom-dpu-metadata-test"
#include "../../drivers/interaction/display/qcom/dpu/internal.h"
#include "../../drivers/interaction/display/qcom/dpu/catalog/catalog.h"
#include <kernel/tests/selftest.h>
#include <stdlib.h>

struct metadata_fixture {
	qcom_dpu dpu;
	device dev;
	qcom_dpu_variant variant;
	uint8_t ids[QCOM_DPU_MAX_PIPES];
	uint8_t *registers;
};

static struct metadata_fixture *retained;
static unsigned int passed, failed;
static const display_timing mode = {
	.clock_khz = 1000, .hdisplay = 8, .hsync_start = 10, .hsync_end = 11,
	.htotal = 12, .vdisplay = 4, .vsync_start = 5, .vsync_end = 6, .vtotal = 8,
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

static qcom_dpu_pipe *select_pipe(struct metadata_fixture *fixture,
				  const qcom_dpu_variant *variant,
				  unsigned int index, unsigned int intf)
{
	qcom_dpu_pipe *pipe = &fixture->dpu.pipes[index];

	fixture->dpu.variant = variant;
	pipe->bound = pipe->video_mode = true;
	pipe->intf_id = intf;
	return pipe;
}

static int qcom_dpu_metadata_selftest(void)
{
	struct metadata_fixture *fixture;
	qcom_dpu *dpu;
	qcom_dpu_pipe *pipe;
	bool identities = true;
	int r;

	if (retained)
		return EBUSY;
	fixture = zalloc(sizeof(*fixture));
	if (!fixture)
		return ENOMEM;
	fixture->registers = zalloc(MAX(dpu_v12_0_sm8750.maximum_offset,
					 dpu_v4_0_sdm845.maximum_offset) + 4);
	if (!fixture->registers) {
		free(fixture);
		return ENOMEM;
	}
	passed = failed = 0;
	dpu = &fixture->dpu;
	dpu->base = fixture->registers;
	dpu->dev = &fixture->dev;
	spinlock_init(&dpu->irq_lock);
	for (unsigned int i = 0; i < QCOM_DPU_MAX_PIPES; i++) {
		dpu->pipes[i].dpu = dpu;
		dpu->pipes[i].crtc.private = &dpu->pipes[i];
	}
	for (unsigned int i = 0; i < dpu_v12_0_sm8750.pipe_count; i++)
		identities &= dpu_v12_0_sm8750.pingpong_ids &&
			      dpu_v12_0_sm8750.pingpong_ids[i] == i;
	check(identities, "catalog explicitly maps every supported pipe to its pingpong identity");
	pipe = select_pipe(fixture, &dpu_v12_0_sm8750, 0, 1);
	dpu_block_write(dpu, 0x35000, INTF_MUX, 0xa5a5000f);
	r = dpu_crtc_ops.atomic_enable(&pipe->crtc, &mode);
	check(!r && dpu_read(dpu, 0x35000 + INTF_MUX) == 0xa5a50000 &&
	      !(dpu_read(dpu, 0x15000 + CTL_TOP) & BIT(17)),
	      "modern video binds PP0 while preserving the other interface mux bits");
	r = dpu_crtc_ops.atomic_disable_checked(&pipe->crtc);
	check(!r && dpu_read(dpu, 0x35000 + INTF_MUX) == 0xa5a5000f,
	      "checked video stop disconnects the first interface pingpong mux");
	pipe = select_pipe(fixture, &dpu_v12_0_sm8750, 1, 2);
	dpu_block_write(dpu, 0x36000, INTF_MUX, 0xb6b6000f);
	r = dpu_crtc_ops.atomic_enable(&pipe->crtc, &mode);
	check(!r && dpu_read(dpu, 0x36000 + INTF_MUX) == 0xb6b60001,
	      "the next interface selects its explicit PP1 identity");
	r = dpu_crtc_ops.atomic_disable_checked(&pipe->crtc);
	check(!r && dpu_read(dpu, 0x36000 + INTF_MUX) == 0xb6b6000f,
	      "checked stop disconnects PP1 without disturbing upper mux bits");
	pipe = select_pipe(fixture, &dpu_v4_0_sdm845, 0, 2);
	dpu_block_write(dpu, 0x6b000, INTF_MUX, 0xc7c7000a);
	r = dpu_crtc_ops.atomic_enable(&pipe->crtc, &mode);
	check(!r && dpu_read(dpu, 0x6b000 + INTF_MUX) == 0xc7c7000a,
	      "legacy video does not touch an interface mux absent from its catalog");
	r = dpu_crtc_ops.atomic_disable_checked(&pipe->crtc);
	check(!r && dpu_read(dpu, 0x6b000 + INTF_MUX) == 0xc7c7000a,
	      "legacy stop preserves the unrelated register window");
	fixture->variant = dpu_v12_0_sm8750;
	memcpy(fixture->ids, fixture->variant.pingpong_ids, fixture->variant.pipe_count);
	fixture->ids[0] = 8;
	fixture->variant.pingpong_ids = fixture->ids;
	pipe = select_pipe(fixture, &fixture->variant, 0, 1);
	dpu_block_write(dpu, 0x35000, INTF_MUX, 0xd8d8000f);
	r = dpu_crtc_ops.atomic_enable(&pipe->crtc, &mode);
	check(r == ERANGE && !pipe->mode_on &&
	      dpu_read(dpu, 0x35000 + INTF_MUX) == 0xd8d8000f,
	      "invalid catalog identities fail before the interface route is changed");
	for (unsigned int i = 0; i < QCOM_DPU_MAX_PIPES; i++) {
		if (!dpu->pipes[i].mode_on)
			continue;
		r = dpu_crtc_ops.atomic_disable_checked(&dpu->pipes[i].crtc);
		if (r) {
			retained = fixture;
			return r;
		}
	}
	free(fixture->registers);
	free(fixture);
	log_info("Qualcomm DPU metadata self test done: %u passed, %u failed", passed, failed);
	return failed ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(qcom_dpu_metadata, "qcom-dpu-metadata",
			 "Qualcomm interface routing metadata", qcom_dpu_metadata_selftest,
			 SELFTEST_DEFAULT);
