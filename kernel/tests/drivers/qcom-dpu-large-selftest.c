// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "dpu-large-test"
#include "../../drivers/interaction/display/qcom/dpu/internal.h"
#include "../../drivers/interaction/display/qcom/dpu/catalog/catalog.h"
#include "../../drivers/soc/iommu/arm-smmu-pgtable.h"
#include <kernel/soc/iommu.h>
#include <kernel/mm/memory.h>
#include <kernel/mm/fault.h>
#include <kernel/tests/selftest.h>
#include <kernel/task/handoff.h>
#include <kernel/soc/cpu.h>
#include <kernel/video/bootlogo.h>
#include <kernel/video/pixel-ops.h>
#include <kernel/video/window.h>
#include <libfdt.h>
#include <kernel/core/of.h>
#include <stdio.h>
#include <stdlib.h>

struct large_segment {
	struct large_segment *next;
	uint64_t iova, physical;
	size_t size;
};

struct large_fixture {
	qcom_dpu dpu;
	device dev, *provider_dev;
	iommu_provider provider;
	iommu_domain domain;
	arm_lpae_pgtable table;
	struct large_segment *segments;
	fdt tree;
	uint64_t storage[512];
	display_output output;
	display_connector connector;
	display_timing timing;
	display_mode mode;
	display_plane_ops plane_ops;
	display_layer *background, *logo;
	window_compositor *compositor;
	window *win;
	uint32_t *background_pixels, *logo_pixels;
	void *retained_pixels;
	uint64_t retained_address;
	qcom_dpu_handoff_saved saved;
	void *registers;
	task *worker;
	bool stop, attached, domain_live, provider_registered;
	bool retained_mapped;
	unsigned int frame_delay_ms;
	unsigned frames;
	bool pause_frames,worker_paused;
	bool probe_armed,probe_ran,probe_checked,probe_progress;
};

static struct large_fixture *large_fixture;
static unsigned int passed, failed;

static bool check(bool ok, const char *message)
{
	if (ok)
		passed++;
	else {
		failed++;
		log_error("FAIL: %s", message);
	}
	return ok;
}

static iommu_domain *large_domain_alloc(
	iommu_provider *provider, device *consumer,const iommu_fwspec *specs,unsigned int count
)
{
	struct large_fixture *f = provider->private;

	(void)specs;
	(void)count;
	if (f->domain_live || consumer != &f->dev)
		return NULL;
	if (arm_lpae_pgtable_init(&f->table, provider->dev, 32, UINT64_C(0x0000ffffffffffff)))
		return NULL;
	f->domain_live = true;
	f->domain.private = f;
	f->domain.aperture_end = UINT32_MAX;
	return &f->domain;
}

static void large_domain_free(iommu_domain *domain)
{
	struct large_fixture *f = domain->private;

	check(!f->attached && !f->segments, "domain removal follows every owned mapping");
	arm_lpae_pgtable_destroy(&f->table);
	f->domain_live = false;
}

static int large_attach(iommu_domain *domain, device *consumer,
			const iommu_fwspec *spec, unsigned int count)
{
	struct large_fixture *f = domain->private;

	if (consumer != &f->dev || count != 1 || spec->args_count != 1 || spec->args[0] != 0x800)
		return EINVAL;
	f->attached = true;
	return 0;
}

static int large_detach(iommu_domain *domain, device *consumer)
{
	struct large_fixture *f = domain->private;

	if (consumer != &f->dev)
		return EINVAL;
	f->attached = false;
	return 0;
}

static int large_map(iommu_domain *domain, uint64_t iova, uint64_t physical,
		     size_t size, unsigned int prot)
{
	struct large_fixture *f = domain->private;
	struct large_segment *segment;
	int r;

	if (!size || size % PAGE_SIZE || iova % PAGE_SIZE || physical % PAGE_SIZE ||
	    !(prot & IOMMU_READ))
		return EINVAL;
	for (segment = f->segments; segment; segment = segment->next)
		if (iova < segment->iova + segment->size && segment->iova < iova + size)
			return EEXIST;
	segment = zalloc(sizeof(*segment));
	if (!segment)
		return ENOMEM;
	r = arm_lpae_map(&f->table, iova, physical, size, prot);
	if (r) {
		free(segment);
		return r;
	}
	*segment = (struct large_segment) {
		.next = f->segments, .iova = iova, .physical = physical, .size = size,
	};
	f->segments = segment;
	return 0;
}

static size_t large_unmap(iommu_domain *domain, uint64_t iova, size_t size)
{
	struct large_fixture *f = domain->private;
	size_t done = 0;

	size = arm_lpae_unmap(&f->table, iova, size);
	while (done < size) {
		struct large_segment **at, *segment, *tail = NULL;
		uint64_t address = iova + done;
		size_t offset, length;

		for (at = &f->segments; *at; at = &(*at)->next)
			if (address >= (*at)->iova && address - (*at)->iova < (*at)->size)
				break;
		if (!(segment = *at))
			break;
		offset = address - segment->iova;
		length = MIN(size - done, segment->size - offset);
		if (offset && offset + length < segment->size) {
			tail = zalloc(sizeof(*tail));
			if (!tail)
				break;
			*tail = (struct large_segment) {
				.next = segment->next, .iova = address + length,
				.physical = segment->physical + offset + length,
				.size = segment->size - offset - length,
			};
		}
		if (!offset && length == segment->size) {
			*at = segment->next;
			free(segment);
		} else if (!offset) {
			segment->iova += length;
			segment->physical += length;
			segment->size -= length;
		} else {
			segment->size = offset;
			if (tail)
				segment->next = tail;
		}
		done += length;
	}
	return done;
}

static uint64_t large_translate(iommu_domain *domain, uint64_t iova)
{
	struct large_fixture *f = domain->private;

	return arm_lpae_iova_to_phys(&f->table, iova);
}

static int large_dma_traffic(struct large_fixture *f, bool live)
{
	void *cpu = mm_mem_alloc_align(PAGE_SIZE, PAGE_SIZE);
	device *devices[] = { f->provider_dev, &f->dev };
	uint64_t start, elapsed, physical;
	unsigned int count;
	int r = 0;

	if (!cpu)
		return ENOMEM;
	physical = mm_virt_to_phys((uintptr_t)cpu);
	for (size_t i = 0; i < ARRAY_SIZE(devices); i++) {
		start = timer_read_tick();
		for (count = 0; count < 256; count++) {
			dma_addr_t dma = dma_map_single(devices[i], cpu, PAGE_SIZE, DMA_TO_DEVICE);
			bool mapped;

			if (dma == UINT64_MAX)
				break;
			/* Behind the IOMMU the buffer gets an IOVA of its own. */
			mapped = (i ? iommu_iova_to_phys_device(devices[i], dma) : dma) == physical;
			dma_unmap_single(devices[i], dma, PAGE_SIZE, DMA_TO_DEVICE);
			if (!mapped || (i && iommu_iova_to_phys_device(devices[i], dma) == physical))
				break;
		}
		elapsed = timer_read_tick() - start;
		log_debug("%s DMA %s 3K planes: %u maps in %llu us",
			 i ? "Translated" : "Unrelated", live ? "with" : "without", count,
			 (unsigned long long)(elapsed * 1000000 / timer_read_freq()));
		if (!check(count == 256, "streaming DMA survives live scanout buffers"))
			r = EIO;
	}
	mm_mem_free(cpu);
	return r;
}

static const iommu_ops large_iommu_ops = {
	.domain_alloc = large_domain_alloc, .domain_free = large_domain_free,
	.attach_dev = large_attach, .detach_dev = large_detach,
	.map = large_map, .unmap = large_unmap, .iova_to_phys = large_translate,
};

static int large_provider_probe(device *dev)
{
	struct large_fixture *f = *(struct large_fixture **)dev->data;

	f->provider = (iommu_provider) {
		.dev = dev, .ops = &large_iommu_ops, .iommu_cells = 1, .private = f,
	};
	return iommu_provider_register(&f->provider);
}

static int large_provider_remove(device *dev)
{
	struct large_fixture *f = *(struct large_fixture **)dev->data;

	return iommu_provider_unregister(&f->provider);
}

static const driver large_provider_driver = {
	.id = "dpu-large-provider", .name = "DPU large scanout RAM IOMMU",
	.type = DRIVER_GENERIC, .data_size = sizeof(struct large_fixture *),
	.probe = large_provider_probe, .remove = large_provider_remove,
};

static display_driver large_display_driver = {
	.driver = {
		.id = "dpu-large-display", .name = "DPU large test display", .type = DRIVER_DISPLAY,
	},
	.ops = &display_pipeline_ops,
};

static int large_start(struct large_fixture *f)
{
	fdt32_t spec[] = { cpu_to_fdt32(1), cpu_to_fdt32(0x800) };
	int node, r;

	f->tree = f->storage;
	if (fdt_create_empty_tree(f->tree, sizeof(f->storage)))
		return EINVAL;
	node = fdt_add_subnode(f->tree, 0, "display");
	if (node < 0 || fdt_setprop(f->tree, node, "iommus", spec, sizeof(spec)) ||
	    fdt_setprop(f->tree, node, "dma-coherent", NULL, 0))
		return EINVAL;
	node = fdt_add_subnode(f->tree, 0, "iommu");
	if (node < 0 || fdt_setprop_u32(f->tree, node, "phandle", 1) ||
	    fdt_setprop_u32(f->tree, node, "#iommu-cells", 1))
		return EINVAL;
	f->provider_dev = device_create_by_driver(&large_provider_driver);
	if (!f->provider_dev)
		return ENOMEM;
	*(struct large_fixture **)f->provider_dev->data = f;
	f->provider_dev->of = (of_node) { .fdt = &f->tree, .node = node };
	snprintf(f->provider_dev->id, sizeof(f->provider_dev->id), "dpu-large-iommu");
	r = device_register(drv_system, f->provider_dev);
	if (r)
		return r;
	f->provider_registered = true;
	r = driver_call_probe(f->provider_dev);
	if (r)
		return r;
	f->dev.of = (of_node) { .fdt = &f->tree, .node = of_path_offset(f->tree, "/display") };
	f->dev.driver = &large_display_driver.driver;
	f->dev.data = &f->output;
	snprintf(f->dev.id, sizeof(f->dev.id), "dpu-large-display");
	r = iommu_attach_device(&f->dev);
	return r ? r : dma_set_mask_and_coherent(&f->dev, UINT32_MAX);
}

static int large_worker(void *arg)
{
	struct large_fixture *f = arg;
	qcom_dpu *dpu = &f->dpu;
	qcom_dpu_pipe *pipe = &dpu->pipes[0];

	selftest_wait_while(!__atomic_load_n(&f->stop, __ATOMIC_ACQUIRE)) {
		if (__atomic_load_n(&f->pause_frames, __ATOMIC_ACQUIRE)) {
			__atomic_store_n(&f->worker_paused, true, __ATOMIC_RELEASE);
			task_msleep(1);
			continue;
		}
		__atomic_store_n(&f->worker_paused, false, __ATOMIC_RELEASE);
		if (pipe->frame_pending) {
			dpu_write(dpu, dpu->variant->ctl[0] + CTL_FLUSH, 0);
			dpu_write(dpu, dpu->variant->ctl[0] + CTL_START, 0);
			dpu_write(dpu, DPU_TOP_INTR_STATUS,
				  BIT(dpu_vsync_bit(pipe->intf_id)) |
				  BIT(dpu_vsync_bit(pipe->split_peer->intf_id)));
			(void)dpu_irq_handler(0, dpu);
			dpu_write(dpu, DPU_TOP_INTR_STATUS, 0);
			__atomic_add_fetch(&f->frames, 1, __ATOMIC_RELEASE);
		}
		task_msleep(f->frame_delay_ms ?: 1);
	}
	return 0;
}

static bool large_frame(struct large_fixture *f, bool visible)
{
	qcom_dpu_pipe *pipe = &f->dpu.pipes[0];
	bool translated = true, programmed = true, background = false, window = false;
	struct qcom_dpu_scanout *frame;

	if (!check(!dpu_crtc_ops.atomic_flush(&pipe->crtc),
		   "wait for the submitted frame to latch"))
		return false;
	if (!check(pipe->active_slot && pipe->multi && f->output.hardware_composed &&
		   !f->output.software_layers && !pipe->planes_fallback_reported,
		   "the window compositor submits hardware planes without a software fallback"))
		return false;
	frame = &pipe->scanout[pipe->active_slot - 1];
	for (unsigned int i = 0; i < pipe->planes.layers; i++) {
		struct qcom_dpu_buffer *buffer = &frame->buffers[i];
		size_t size = pipe->planes.sizes[i];

		if (!size)
			continue;
		translated &= buffer->cpu && dma_is_coherent_allocation(&f->dev, buffer->dma, size);
		if (!buffer->cpu)
			continue;
		for (size_t off = 0; off < size; off += PAGE_SIZE)
			translated &= iommu_iova_to_phys_device(&f->dev, buffer->dma + off) ==
				      mm_virt_to_phys((uintn_t)buffer->cpu + off);
		if (size == f->mode.buffer_length) {
			uint32_t *pixels = buffer->cpu;

			background |= pixels[0] == 0xff112233 && pixels[size / 4 - 1] == 0xff112233;
			window |= pixels[0] == 0xffff0000 && pixels[size / 4 - 1] == 0xffff0000;
		}
	}
	for (unsigned int i = 0; i < pipe->planes.count; i++) {
		dpu_plane_part *part = &pipe->planes.parts[i];
		uint32_t base = f->dpu.variant->mixers->sources[part->source].base;

		programmed &= dpu_read(&f->dpu, base + SSPP_SRC0_ADDR) ==
			      frame->buffers[part->layer].dma;
	}
	if (!translated || !programmed || !background || (visible && !window))
		log_error("surface checks: translated=%u programmed=%u background=%u window=%u",
			  translated, programmed, background, window);
	return check(translated && programmed && background && (!visible || window),
		     "surface IOVAs and SSPP addresses refer to the copied pages") &&
	       check(!visible || (pipe->planes.size > dma_max_coherent_size(&f->dev) &&
				  pipe->planes.count >= 5),
		     "two full-resolution surfaces plus the boot logo exceed one coherent arena");
}

static int large_handoff(struct large_fixture *f)
{
	qcom_dpu_pipe *pipe = &f->dpu.pipes[0];
	unsigned int slot;
	int r = dpu_crtc_ops.atomic_wait(&pipe->crtc);

	if (r)
		return r;
	slot = pipe->active_slot;

	f->retained_pixels = mm_mem_alloc_align_below(PAGE_SIZE, f->mode.buffer_length, UINT32_MAX);
	if (!f->retained_pixels)
		return ENOMEM;
	f->retained_address = mm_virt_to_phys((uintn_t)f->retained_pixels);
	pixel_fill32(f->retained_pixels, 0xff445566, f->mode.buffer_length / 4);
	r = iommu_map_device(&f->dev, f->retained_address, f->retained_address,
			     f->mode.buffer_length, IOMMU_READ);
	if (r)
		return r;
	f->retained_mapped = true;
	r = dpu_handoff_bind(pipe, (uint32_t)f->retained_address, f->mode.stride, &f->saved);
	if (r)
		return r;
	if (!check(f->saved.multi && f->saved.slot == slot && pipe->handoff_bound && !pipe->multi,
		   "handoff latches an identity framebuffer while retaining every plane buffer"))
		return EIO;
	r = dpu_handoff_unbind(pipe, &f->saved);
	if (r)
		return r;
	if (!check(pipe->multi && pipe->active_slot == slot && !pipe->handoff_bound,
		   "rollback restores the owned multi-surface frame") || !large_frame(f, true))
		return EIO;
	if (iommu_unmap_device(&f->dev, f->retained_address, f->mode.buffer_length) !=
	    f->mode.buffer_length)
		return EIO;
	f->retained_mapped = false;
	mm_mem_free(f->retained_pixels);
	f->retained_pixels = NULL;
	return 0;
}

static int large_prepare_probe(void *arg)
{
	struct large_fixture *f = arg;

	while (!__atomic_load_n(&f->probe_armed, __ATOMIC_ACQUIRE))
		task_msleep(1);
	__atomic_store_n(&f->probe_ran, true, __ATOMIC_RELEASE);
	return 0;
}

static int large_animation_commit(display_plane *plane, display_crtc *crtc,
				  const display_timing *mode,
				  const display_layer_view *layers, size_t count)
{
	struct large_fixture *f = large_fixture;
	qcom_dpu_pipe *pipe = plane->private;
	task *probe;
	uintn_t flags;
	bool ready, premature;
	int r, joined, status = 0;

	flags = spinlock_lock_irqsave(&f->dpu.irq_lock);
	ready = !pipe->frame_pending && !pipe->stop_pending;
	spinlock_unlock_irqrestore(&f->dpu.irq_lock, flags);
	if (f->probe_checked || !ready || count < 2 ||
	    !display_flush_is_nonblocking(pipe->output_dev))
		return dpu_plane_ops.commit(plane, crtc, mode, layers, count);
	f->probe_armed = f->probe_ran = false;
	probe = task_create_kernel_ex("dpu-prepare-probe", large_prepare_probe, f,
				      TASK_PRIORITY_DEFAULT, false);
	if (!probe)
		return ENOMEM;
	/* A spare CPU must not hide starvation of the preparing task's CPU. */
	r = task_bind_cpu(probe, (int)cpu_get_current()->index);
	if (!r)
		r = task_start(probe);
	if (r) {
		task_free(probe);
		return r;
	}
	__atomic_store_n(&f->probe_armed, true, __ATOMIC_RELEASE);
	(void)task_wake(probe);
	premature = __atomic_load_n(&f->probe_ran, __ATOMIC_ACQUIRE);
	r = dpu_plane_ops.commit(plane, crtc, mode, layers, count);
	if (!r) {
		f->probe_progress = !premature &&
			__atomic_load_n(&f->probe_ran, __ATOMIC_ACQUIRE);
		f->probe_checked = true;
	}
	joined = task_join(probe, &status);
	return r ?: joined ?: status;
}

static int large_output_start(struct large_fixture *f)
{
	qcom_dpu *dpu = &f->dpu;
	qcom_dpu_pipe *pipe = &dpu->pipes[0];
	int r;

	f->timing = (display_timing) {
		.clock_khz = 443520, .hdisplay = 3200, .hsync_start = 3232,
		.hsync_end = 3264, .htotal = 3360, .vdisplay = 2136,
		.vsync_start = 2140, .vsync_end = 2144, .vtotal = 2200,
	};
	f->mode = (display_mode) {
		.width = 3200, .height = 2136, .stride = 12800,
		.buffer_length = 27340800, .format = FORMAT_BGRA8888,
	};
	dpu->dev = &f->dev;
	dpu->variant = &dpu_v12_0_sm8750;
	dpu->vsync_rate = 19200000;
	f->registers = zalloc(dpu->variant->maximum_offset + 4);
	if (!f->registers)
		return ENOMEM;
	dpu->base = f->registers;
	spinlock_init(&dpu->irq_lock);
	for (unsigned int i = 0; i < dpu->variant->pipe_count; i++) {
		dpu->pipes[i].dpu = dpu;
		dpu->pipes[i].plane.private = &dpu->pipes[i];
		dpu->pipes[i].crtc.private = &dpu->pipes[i];
		spinlock_init(&dpu->pipes[i].frame_lock);
		completion_init(&dpu->pipes[i].frame_done, "dpu-large-frame");
	}
	f->plane_ops = dpu_plane_ops;
	if (f->frame_delay_ms)
		f->plane_ops.commit = large_animation_commit;
	pipe->plane.ops = &f->plane_ops;
	pipe->plane.max_layers = DPU_MAX_SOURCES;
	pipe->crtc.ops = &dpu_crtc_ops;
	pipe->bound = pipe->video_mode = true;
	pipe->output_dev = &f->dev;
	pipe->intf_id = 1;
	pipe->split_peer = &dpu->pipes[1];
	pipe->split_peer->split_owner = pipe;
	pipe->split_peer->bound = pipe->split_peer->video_mode = true;
	pipe->split_peer->intf_id = 2;
	f->output.dev = &f->dev;
	f->output.plane = &pipe->plane;
	f->output.crtc = &pipe->crtc;
	f->output.connector = &f->connector;
	f->output.timings = &f->timing;
	f->output.modes = &f->mode;
	f->output.mode_count = 1;
	f->output.active = true;
	f->output.scanout_size = f->mode.buffer_length;
	mutex_init(&f->output.commit_lock, "dpu-large-commit");
	f->output.scanout = dma_alloc_noncontiguous(&f->dev, f->output.scanout_size,
						  &f->output.scanout_dma);
	f->background_pixels = vmalloc(f->mode.buffer_length);
	f->logo_pixels = vmalloc(256 * 256 * 4);
	if (!f->output.scanout || !f->background_pixels || !f->logo_pixels)
		return ENOMEM;
	pixel_fill32(f->background_pixels, 0xff112233, f->mode.buffer_length / 4);
	r = bootlogo_render(f->logo_pixels, 256, 256, 0);
	if (r)
		return r;
	r = dpu_crtc_ops.atomic_enable(&pipe->crtc, &f->timing);
	if (r)
		return r;
	f->worker = task_create_kernel_ex("dpu-large-latch", large_worker, f,
					 TASK_PRIORITY_DEFAULT, false);
	if (!f->worker)
		return ENOMEM;
	r = task_start(f->worker);
	if (r) {
		task_free(f->worker);
		f->worker = NULL;
		return r;
	}
	r = display_device_init(&f->output.display, &f->dev, f->output.scanout,
				f->output.scanout_size, &f->mode, 1, 0);
	return r;
}

static int large_nonblocking(struct large_fixture *f)
{
	qcom_dpu_pipe *pipe = &f->dpu.pipes[0];
	area full = {{0, 0}, {3200, 2136}};
	unsigned int pending;
	uintn_t flags;
	bool retired = false;
	int r;

	__atomic_store_n(&f->pause_frames, true, __ATOMIC_RELEASE);
	selftest_wait_while(!__atomic_load_n(&f->worker_paused, __ATOMIC_ACQUIRE))
		task_msleep(1);
	if (!__atomic_load_n(&f->worker_paused, __ATOMIC_ACQUIRE)) {
		r = ETIMEDOUT;
		goto out;
	}
	r = screen_mark_dirty(&f->output.display.screen, &full);
	if (!r)
		r = display_refresh(&f->dev);
	if (r)
		goto out;
	pending = pipe->pending_slot;
	r = screen_mark_dirty(&f->output.display.screen, &full);
	if (!r)
		r = display_try_refresh(&f->dev);
	if (!check(r == EAGAIN && pipe->frame_pending && pipe->pending_slot == pending &&
		   f->output.hardware_composed,
		   "try refresh defers an unlatched frame without fallback")) {
		r = EIO;
		goto out;
	}
	mutex_lock_uninterruptible(&f->output.commit_lock);
	r = display_try_refresh(&f->dev);
	mutex_unlock(&f->output.commit_lock);
	if (!check(r == EAGAIN, "animation does not wait for another output transaction")) {
		r = EIO;
		goto out;
	}
	__atomic_store_n(&f->pause_frames, false, __ATOMIC_RELEASE);
	selftest_wait wait=selftest_wait_begin("vblank retires queued DPU frame",__FILE__,__LINE__);
	do {
		flags = spinlock_lock_irqsave(&f->dpu.irq_lock);
		retired = !pipe->frame_pending && pipe->active_slot == pending;
		unsigned active=(unsigned)pipe->active_slot;
		bool frame_pending=pipe->frame_pending;
		spinlock_unlock_irqrestore(&f->dpu.irq_lock, flags);
		if (!retired){
			selftest_wait_check(&wait,true,"active=%u expected=%u frame_pending=%u",
				active,(unsigned)pending,frame_pending);
			task_msleep(1);
		}
	} while (!retired);
	r = check(retired, "vblank IRQ retires the queued frame without another commit") ? 0 : EIO;
	if (!r)
		r = display_refresh(&f->dev);
out:
	__atomic_store_n(&f->pause_frames, false, __ATOMIC_RELEASE);
	return r;
}

static int large_scene(struct large_fixture *f)
{
	display_layer_state bg = {
		.z = INT32_MIN, .opacity = 255, .visible = true, .opaque = true,
	};
	display_layer_state logo = { .x = 64, .y = 64, .z = -1, .opacity = 255, .visible = true };
	window_config config = {
		.id = 500, .width = 3200, .height = 2136, .format = FORMAT_BGRA8888,
		.opacity = 128, .visible = true,
	};
	int r = large_output_start(f);

	if (!r)
		r = display_layer_create_owned_with_state(&f->dev, &f->background,
			DISPLAY_LAYER_ID_AUTO, f->background_pixels, f->mode.buffer_length,
			3200, 2136, 12800, FORMAT_BGRA8888, &bg, f);
	if (!r)
		r = display_layer_create_owned_with_state(&f->dev, &f->logo, DISPLAY_LAYER_ID_AUTO,
			f->logo_pixels, 256 * 256 * 4, 256, 256, 1024, FORMAT_BGRA8888, &logo, f);
	if (!r)
		r = window_compositor_create(&f->dev, &f->compositor);
	if (!r)
		r = window_create(f->compositor, &config, &f->win);
	if (!r)
		r = screen_fill_screen(window_get_screen(f->win), color_gen_argb(255, 255, 0, 0));
	if (!r)
		r = window_compositor_commit(f->compositor);
	if (r || !large_frame(f, true))
		return r ?: EIO;
	r = window_move(f->win, -16, 24);
	if (!r)
		r = window_compositor_commit(f->compositor);
	if (r || !large_frame(f, true))
		return r ?: EIO;
	r = window_set_visible(f->win, false);
	if (!r)
		r = window_compositor_commit(f->compositor);
	if (r || !large_frame(f, false))
		return r ?: EIO;
	r = window_set_visible(f->win, true);
	if (!r)
		r = window_compositor_commit(f->compositor);
	if (r || !large_frame(f, true))
		return r ?: EIO;
	r = large_nonblocking(f);
	if (!r)
		r = large_dma_traffic(f, true);
	if (!r)
		r = large_handoff(f);
	if (r)
		return r;
	log_debug("3200x2136 background, boot logo and window: hardware planes, 4 window flushes");
	return 0;
}

static int large_cleanup(struct large_fixture *f)
{
	qcom_dpu_pipe *pipe = &f->dpu.pipes[0];
	int r, status;

	if (pipe->handoff_bound && (r = dpu_handoff_unbind(pipe, &f->saved)))
		return r;
	if (f->retained_mapped) {
		if (iommu_unmap_device(&f->dev, f->retained_address, f->mode.buffer_length) !=
		    f->mode.buffer_length)
			return EIO;
		f->retained_mapped = false;
	}
	mm_mem_free(f->retained_pixels);
	f->retained_pixels = NULL;
	if (f->win && (r = window_destroy(f->win)))
		return r;
	f->win = NULL;
	if (f->compositor && (r = window_compositor_destroy(f->compositor)))
		return r;
	f->compositor = NULL;
	if (f->logo && (r = display_layer_destroy_owned(f->logo, f)))
		return r;
	f->logo = NULL;
	if (f->background && (r = display_layer_destroy_owned(f->background, f)))
		return r;
	f->background = NULL;
	if (f->output.display.registered && (r = display_device_unregister(&f->output.display)))
		return r;
	if (pipe->mode_on && (r = dpu_crtc_ops.atomic_disable_checked(&pipe->crtc)))
		return r;
	if (f->worker) {
		__atomic_store_n(&f->stop, true, __ATOMIC_RELEASE);
		r = task_join(f->worker, &status);
		if (r || status)
			return r ?: status;
		f->worker = NULL;
	}
	if (f->dpu.variant && (r = dpu_scanout_release(pipe)))
		return r;
	if (f->output.scanout) {
		r = dma_free_coherent_checked(&f->dev, f->output.scanout_size,
					      f->output.scanout, f->output.scanout_dma);
		if (r)
			return r;
		f->output.scanout = NULL;
	}
	vfree(f->background_pixels);
	vfree(f->logo_pixels);
	f->background_pixels = f->logo_pixels = NULL;
	if (f->attached && (r = iommu_detach_device(&f->dev)))
		return r;
	if (f->provider_registered && (r = device_unregister(f->provider_dev)))
		return r;
	f->provider_registered = false;
	free(f->registers);
	f->registers = NULL;
	return 0;
}

static int large_selftest(void)
{
	struct large_fixture *f;
	int r, cleanup;

	if (mm_page_total_count() < ((size_t)512 << 20) / PAGE_SIZE)
		return ENODEV;
	if (large_fixture || bootlogo_wanted())
		return EBUSY;
	f = zalloc(sizeof(*f));
	if (!f)
		return ENOMEM;
	/* Registered provider tombstones retain their tree and callback context. */
	large_fixture = f;
	passed = failed = 0;
	r = large_start(f);
	if (!r)
		r = large_dma_traffic(f, false);
	if (!r)
		r = large_scene(f);
	cleanup = large_cleanup(f);
	log_info("DPU large scanout self test: %u passed, %u failed, result %d",
		 passed, failed, cleanup ?: r);
	return cleanup ?: r ?: (failed ? EIO : 0);
}

REGISTER_DRIVER_SELFTEST(qcom_dpu_large, "qcom-dpu-large", "DPU full-resolution IOMMU composition",
			 large_selftest, SELFTEST_ALLOW_ENODEV);

struct large_probe_sample {
	bool live;
	bool interleaved;
	unsigned waits;
	uint64_t total, longest;
};

static int large_probe_worker(void *arg)
{
	struct large_probe_sample *sample = arg;
	uint64_t start = timer_read_tick(), previous = start, longest = 0, now;

	for (unsigned int i = 0; i < 128; i++) {
		if (sample->live && i == 64) {
			unsigned frame = __atomic_load_n(&large_fixture->frames, __ATOMIC_ACQUIRE);

			selftest_wait_while(__atomic_load_n(&large_fixture->frames, __ATOMIC_ACQUIRE) == frame)
				task_msleep(1);
			sample->interleaved = true;
		}
		task_msleep(1);
		sample->waits++;
		now = timer_read_tick();
		longest = MAX(longest, now - previous);
		previous = now;
	}
	sample->total = (previous - start) * 1000000 / timer_read_freq();
	sample->longest = longest * 1000000 / timer_read_freq();
	log_debug("Normal worker %s animation: 128 waits total=%llu max=%llu us prio=%d",
		 sample->live ? "with" : "without",
		 (unsigned long long)sample->total, (unsigned long long)sample->longest,
		 task_current()->priority);
	return 0;
}

static int large_probe_latency(struct large_probe_sample *sample)
{
	task *worker = task_create_kernel_ex("dpu-animation-probe", large_probe_worker, sample,
					    TASK_PRIORITY_DEFAULT, false);
	int r, status;

	if (!worker)
		return ENOMEM;
	r = task_start(worker);
	if (r) {
		task_free(worker);
		return r;
	}
	r = task_join(worker, &status);
	return r ?: status;
}

static int large_animation_selftest(void)
{
	struct large_fixture *f;
	struct large_probe_sample quiet = {0}, live = {.live = true};
	bool composed = false;
	int r, cleanup;

	if (mm_page_total_count() < ((size_t)512 << 20) / PAGE_SIZE || !bootlogo_wanted())
		return ENODEV;
	if (large_fixture)
		return EBUSY;
	if (!(f = zalloc(sizeof(*f))))
		return ENOMEM;
	large_fixture = f;
	passed = failed = 0;
	f->frame_delay_ms = 16;
	r = large_start(f);
	if (!r) {
		spinlock guard = spinlock_initiator;
		uintn_t flags = spinlock_lock_irqsave(&guard);
		task *current = task_current();
		uint64_t switches = current->switches;
		bool kept;

		task_yield_if_safe();
		kept = current == task_current() && current->switches == switches;
		spinlock_unlock_irqrestore(&guard, flags);
		if (!check(kept, "cooperative rendering cannot schedule inside an atomic section"))
			r = EIO;
	}
	if (!r)
		r = large_probe_latency(&quiet);
	if (!r) {
		f->dev.status = DEVICE_STARTED;
		r = large_output_start(f);
	}
	selftest_wait_while(!r && !composed) {
		r = mutex_lock(&f->output.commit_lock);
		if (r)
			break;
		composed = f->output.hardware_composed && f->output.composition_layers > 1;
		mutex_unlock(&f->output.commit_lock);
		task_msleep(1);
	}
	if (!r && !check(composed,
			 "real boot logo activates multiple hardware planes"))
		r = EIO;
	if (!r)
		check(f->probe_checked && f->probe_progress,
		      "a ready probe on the same CPU runs before DPU preparation returns");
	if (!r)
		r = large_probe_latency(&live);
	if (!r) {
		check(live.waits == 128 && quiet.waits == 128 && live.interleaved,
		      "animation and the normal worker both progress before the probe finishes");
	}
	bootlogo_done();
	cleanup = large_cleanup(f);
	log_info("DPU animated scanout self test: %u passed, %u failed, result %d",
		 passed, failed, cleanup ?: r);
	return cleanup ?: r ?: (failed ? EIO : 0);
}

REGISTER_DRIVER_SELFTEST(qcom_dpu_animation, "qcom-dpu-animation",
			 "DPU animation and probe progress", large_animation_selftest,
			 SELFTEST_ALLOW_ENODEV);
