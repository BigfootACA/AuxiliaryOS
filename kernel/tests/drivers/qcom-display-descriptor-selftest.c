// SPDX-License-Identifier: LGPL-3.0-or-later
#include "../../drivers/interaction/display/core/display/display-core.h"
#include "../../drivers/interaction/display/core/fbdev/fbdev.h"
#undef TAG
#define TAG "qcom-display-descriptor-test"
#include <kernel/core/kernel.h>
#include <kernel/tests/selftest.h>
#include <kernel/soc/dma.h>
#include <linux/fb.h>

struct descriptor_fixture {
	display_output output;
	device dev, master;
	display_pipeline pipeline;
	display_plane plane;
	display_crtc crtc;
	display_encoder encoder;
	display_connector connector;
	file *fb_file;
	uint32_t pixels[16];
	const void *committed_buffer;
	uint32_t fb_layer_id;
	unsigned int commits, flushes, crtc_enables, crtc_stops, plane_stops, stop_order;
	int stop_error;
	bool fb_committed;
};

static struct descriptor_fixture *retained;
static unsigned int passed, failed;

static bool check(bool good, const char *driver_id, const char *message)
{
	if (good)
		passed++;
	else {
		failed++;
		log_error("FAIL: %s: %s", driver_id, message);
	}
	return good;
}

static int plane_commit(display_plane *plane, display_crtc *crtc, const display_timing *mode,
			const display_layer_view *layers, size_t count)
{
	struct descriptor_fixture *f = plane->private;

	(void)crtc;
	(void)mode;
	f->commits++;
	for (size_t i = 0; i < count; i++) {
		if (!f->fb_layer_id || layers[i].info.id != f->fb_layer_id)
			continue;
		if (!layers[i].buffer || layers[i].info.buffer_size < sizeof(f->pixels))
			return EINVAL;
		memcpy(f->pixels, layers[i].buffer, sizeof(f->pixels));
		f->committed_buffer = layers[i].buffer;
		f->fb_committed = true;
	}
	return 0;
}

static int plane_stop(display_plane *plane, display_crtc *crtc)
{
	struct descriptor_fixture *f = plane->private;

	(void)crtc;
	if (f->stop_order != 1)
		return EFAULT;
	f->stop_order = 2;
	f->plane_stops++;
	return 0;
}

static int crtc_enable(display_crtc *crtc, const display_timing *mode)
{
	struct descriptor_fixture *f = crtc->private;

	if (mode->hdisplay != 4 || mode->vdisplay != 4)
		return EINVAL;
	f->crtc_enables++;
	return 0;
}

static int crtc_stop(display_crtc *crtc)
{
	struct descriptor_fixture *f = crtc->private;

	f->stop_order = 1;
	f->crtc_stops++;
	return f->stop_error;
}

static int crtc_flush(display_crtc *crtc)
{
	struct descriptor_fixture *f = crtc->private;

	f->flushes++;
	return 0;
}

static display_connector_status connector_detect(display_connector *connector)
{
	(void)connector;
	return DISPLAY_CONNECTOR_STATUS_CONNECTED;
}

static const display_plane_ops plane_ops = {
	.commit = plane_commit, .disable_checked = plane_stop,
};

static const display_crtc_ops crtc_ops = {
	.atomic_enable = crtc_enable, .atomic_disable_checked = crtc_stop,
	.atomic_flush = crtc_flush,
};

static const display_encoder_ops encoder_ops;
static const display_connector_ops connector_ops = { .detect = connector_detect };

static int fixture_init(struct descriptor_fixture *f, const driver *registered)
{
	static const display_timing modes[] = {
		{
			.id = 0, .clock_khz = 1,
			.hdisplay = 4, .hsync_start = 5, .hsync_end = 6, .htotal = 8,
			.vdisplay = 4, .vsync_start = 5, .vsync_end = 6, .vtotal = 8,
			.flags = DISPLAY_TIMING_PREFERRED,
		}, {
			.id = 1, .clock_khz = 2,
			.hdisplay = 4, .hsync_start = 5, .hsync_end = 6, .htotal = 8,
			.vdisplay = 4, .vsync_start = 5, .vsync_end = 6, .vtotal = 8,
		},
	};
	bool dsi = !strcmp(registered->id, "qcom-dsi");
	int r;

	snprintf(f->dev.id, sizeof(f->dev.id), "%s-descriptor-test", registered->id);
	f->dev.driver = registered;
	f->dev.data = &f->output;
	f->dev.status = DEVICE_PROBING;
	spinlock_init(&f->dev.lock);
	spinlock_init(&f->dev.tx_lock);
	r = dma_set_mask_and_coherent(&f->dev, UINT32_MAX);
	if (r)
		return r;
	r = display_pipeline_init(&f->pipeline, &f->master, f->dev.id);
	if (r)
		return r;
	f->plane = (display_plane) {
		.dev = &f->dev, .name = "descriptor-plane", .ops = &plane_ops,
		.type = DISPLAY_PLANE_PRIMARY, .max_layers = 4, .private = f,
	};
	r = display_plane_register(&f->pipeline, &f->plane);
	if (r)
		return r;
	f->crtc = (display_crtc) {
		.dev = &f->dev, .name = "descriptor-crtc", .ops = &crtc_ops,
		.primary = &f->plane, .private = f,
	};
	r = display_crtc_register(&f->pipeline, &f->crtc);
	if (r)
		return r;
	f->encoder = (display_encoder) {
		.dev = &f->dev, .name = "descriptor-encoder", .ops = &encoder_ops,
		.type = dsi ? DISPLAY_ENCODER_DSI : DISPLAY_ENCODER_DP,
	};
	r = display_encoder_register(&f->pipeline, &f->encoder);
	if (r)
		return r;
	f->connector = (display_connector) {
		.dev = &f->dev, .name = "descriptor-connector", .ops = &connector_ops,
		.type = dsi ? DISPLAY_CONNECTOR_DSI : DISPLAY_CONNECTOR_DISPLAYPORT,
		.encoder = &f->encoder,
	};
	r = display_connector_register(&f->pipeline, &f->connector);
	if (r)
		return r;
	return display_output_init(&f->output, &f->dev, &f->pipeline, &f->plane, &f->crtc,
				   &f->encoder, &f->connector, modes, ARRAY_SIZE(modes));
}

static fbdev *fixture_framebuffer(struct descriptor_fixture *f)
{
	fbdev *fb = NULL;
	display_layer *layer;
	uintn_t flags = spinlock_lock_irqsave(&f->output.display.layer_lock);

	for (layer = f->output.display.layers; layer; layer = layer->next) {
		if (layer->id < FBDEV_LAYER_ID_BASE ||
		    layer->id >= FBDEV_LAYER_ID_BASE + FB_MAX || !layer->owner)
			continue;
		fb = (fbdev *)layer->owner;
		if (fb->display == &f->dev && fb->layer == layer)
			break;
		fb = NULL;
	}
	spinlock_unlock_irqrestore(&f->output.display.layer_lock, flags);
	return fb;
}

static int fixture_cleanup(struct descriptor_fixture *f)
{
	int r;

	f->stop_error = 0;
	if (f->output.pipeline) {
		r = display_output_deinit(&f->output);
		if (r)
			return r;
	}
	if (f->fb_file) {
		r = file_close(f->fb_file);
		if (r)
			return r;
		f->fb_file = NULL;
	}
	if (f->connector.pipeline) {
		r = display_connector_unregister(&f->connector);
		if (r)
			return r;
	}
	if (f->encoder.pipeline) {
		r = display_encoder_unregister(&f->encoder);
		if (r)
			return r;
	}
	if (f->crtc.pipeline) {
		r = display_crtc_unregister(&f->crtc);
		if (r)
			return r;
	}
	if (f->plane.pipeline) {
		r = display_plane_unregister(&f->plane);
		if (r)
			return r;
	}
	return f->pipeline.initialized ? display_pipeline_deinit(&f->pipeline) : 0;
}

static void descriptor_cases(struct descriptor_fixture *f, const char *id)
{
	uint32_t pixel = UINT32_C(0xff123456);
	dma_addr_t scanout_dma = f->output.scanout_dma;
	size_t scanout_size = f->output.scanout_size, done = 0;
	unsigned int commits, flushes, enables, crtc_stops, plane_stops;
	fbdev *fb;
	file *reopened = NULL;
	char path[24];
	int r;

	check(display_has_hardware_layers(&f->dev) && f->output.active,
	      id, "the registered driver services hardware-layer queries on an active RAM output");
	fb = fixture_framebuffer(f);
	if (!check(fb && fb->registered && fb->dma_allocation && fb->screen &&
		   dma_is_coherent_allocation(&f->dev, fb->allocation_dma, fb->map_size),
		   id, "the real fbdev client attaches an owned coherent layer during probe"))
		return;
	f->fb_layer_id = FBDEV_LAYER_ID_BASE + fb->index;
	snprintf(path, sizeof(path), "/dev/fb%u", fb->index);
	r = file_open(NULL, &f->fb_file, path, FILE_RW);
	if (!check(!r && f->fb_file && f->fb_file->ops == &fbdev_fops &&
		   f->fb_file->private == fb && fb->open_count == 1,
		   id, "open only the framebuffer published for this registered driver output"))
		return;
	commits = f->commits;
	r = file_write(f->fb_file, &pixel, sizeof(pixel), &done);
	check(!r && done == sizeof(pixel) && f->commits > commits && f->fb_committed &&
		f->committed_buffer == fb->allocation && f->pixels[0] == pixel,
	      id, "fbdev writes reach RAM through the real driver compose operations");
	flushes = f->flushes;
	enables = f->crtc_enables;
	check(!display_mode_set(&f->dev, 1) && !display_refresh(&f->dev) &&
		f->output.current_mode == 1 && f->output.display.current_mode == 1 &&
		f->crtc_enables == enables + 1 && f->flushes > flushes,
	      id, "public mode and refresh calls dispatch through the registered display backend");
	crtc_stops = f->crtc_stops;
	plane_stops = f->plane_stops;
	f->stop_error = EIO;
	r = display_output_deinit(&f->output);
	check(r == EIO && f->output.registered && f->output.active && fb->registered &&
		fb->layer && fb->allocation &&
		dma_is_coherent_allocation(&f->dev, fb->allocation_dma, fb->map_size) &&
		dma_is_coherent_allocation(&f->dev, scanout_dma, scanout_size) &&
		f->crtc_stops == crtc_stops + 1 && f->plane_stops == plane_stops,
	      id, "checked stop failure retains the live client and scanout DMA for retry");
	f->stop_error = 0;
	r = display_output_deinit(&f->output);
	if (!check(!r && !f->output.registered && !fb->registered && fb->teardown_complete &&
		   !fb->allocation && !fb->layer && fb->open_count == 1 &&
		   f->crtc_stops == crtc_stops + 2 && f->plane_stops == plane_stops + 1 &&
		   !dma_is_coherent_allocation(&f->dev, scanout_dma, scanout_size),
		   id, "retry detaches fbdev and retires DMA after checked stops"))
		return;
	done = 1;
	r = file_write(f->fb_file, &pixel, sizeof(pixel), &done);
	check(r == ENODEV && !done && !display_has_hardware_layers(&f->dev),
	      id, "an open framebuffer rejects writes after its real display owner retires");
	r = file_open(NULL, &reopened, path, FILE_RW);
	check(r == ENOENT && !reopened,
	      id, "checked display removal unpublishes the framebuffer device node");
	if (reopened)
		(void)file_close(reopened);
}

static int qcom_display_descriptor_selftest(void)
{
	static const char *const ids[] = { "qcom-dp", "qcom-dsi" };
	int result = 0;

	if (retained)
		return EBUSY;
	passed = failed = 0;
	for (unsigned int i = 0; i < ARRAY_SIZE(ids); i++) {
		const driver *registered = driver_find_by_id(ids[i]);
		const display_driver *display = (const display_driver *)registered;
		struct descriptor_fixture *f;
		int r, cleanup;

		/* Fail before invoking a malformed descriptor's out-of-object ops. */
		if (!check(registered && registered->type == DRIVER_DISPLAY &&
			   display->ops == &display_pipeline_ops,
			   ids[i], "query the registered Qualcomm display descriptor backend"))
			continue;
		f = zalloc(sizeof(*f));
		if (!f)
			return ENOMEM;
		r = fixture_init(f, registered);
		if (!r)
			descriptor_cases(f, ids[i]);
		else
			log_error("%s descriptor fixture setup returned %s", ids[i], strerror(r));
		cleanup = fixture_cleanup(f);
		if (cleanup) {
			log_error("%s descriptor fixture cleanup returned %s",
				  ids[i], strerror(cleanup));
			retained = f;
			return cleanup;
		}
		check(!r && !f->pipeline.initialized && !f->fb_file,
		      ids[i], "checked cleanup closes fbdev and removes the RAM pipeline");
		free(f);
		if (r && !result)
			result = r;
	}
	log_info("Qualcomm display descriptor self test done: %u passed, %u failed",
		 passed, failed);
	return result ? result : (failed ? EIO : 0);
}

REGISTER_DRIVER_SELFTEST(qcom_display_descriptor, "qcom-display-descriptor",
			 "Qualcomm display descriptors and native fbdev clients",
			 qcom_display_descriptor_selftest, SELFTEST_DEFAULT);
