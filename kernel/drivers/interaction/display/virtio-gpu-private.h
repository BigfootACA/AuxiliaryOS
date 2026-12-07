#ifndef KERNEL_DRIVERS_INTERACTION_DISPLAY_VIRTIO_GPU_PRIVATE_H
#define KERNEL_DRIVERS_INTERACTION_DISPLAY_VIRTIO_GPU_PRIVATE_H

#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/video/area.h>
#include<kernel/interaction/display/display.h>
#include<kernel/interaction/display/display-endpoint.h>
#include<kernel/virtio/virtio.h>
#include<kernel/core/device-handoff.h>
#include"virtio-gpu.h"

#define VGPU_CONTROL_QUEUE 0
#define VGPU_CURSOR_QUEUE  1
#define VGPU_MAX_MODES 32

typedef struct virtio_gpu_device virtio_gpu_device;
typedef struct virtio_gpu_output virtio_gpu_output;
typedef struct vgpu_present_batch vgpu_present_batch;
#define VGPU_PRESENT_WORKER_TEST 1
typedef int(*vgpu_test_present_hook)(virtio_gpu_output*output,const area*dirty);

struct vgpu_present_batch{
	area dirty;
	display_commit commit;
	vgpu_present_batch*next;
	bool commit_valid;
};

struct virtio_gpu_device{
	virtio_device*vdev;
	virtio_queue*controlq;
	virtio_queue*cursorq;
	mutex command_lock;
	mutex output_lock;
	completion command_done;
	void*command_response;
	size_t command_response_size;
	bool command_broken;
	work_struct hotplug_work;
	work_struct remove_work;
	delayed_work hotplug_delayed;
	spinlock hotplug_lock;
	device_handoff_participant handoff;
	char handoff_name[64];
	device*outputs[VIRTIO_GPU_MAX_SCANOUTS];
	size_t output_count;
	uint32_t num_scanouts;
	size_t refs;
	bool hotplug_retry;
	bool removing;
	bool handoff_registered;
};

struct virtio_gpu_output{
	/* display_device must remain first for display_from_device(). */
	display_device display;
	device*dev;
	virtio_gpu_device*gpu;
	display_mode mode;
	display_mode modes[VGPU_MAX_MODES];
	size_t mode_count;
	void*buffer;
	dma_addr_t buffer_dma;
	size_t buffer_size;
	/*
	 * The compositor draws here and each flush copies the damaged rows into
	 * the transfer buffer above. Compositing straight into the transferred
	 * pages let the present worker capture a half-drawn frame.
	 */
	void*compose;
	uint32_t scanout_id;
	uint32_t resource_id;
	uint64_t present_count;
	uint32_t pending_width;
	uint32_t pending_height;
	bool resource_ready;
	bool active;
	bool scanout_enabled;
	bool gpu_retained;
	spinlock present_lock;
	wait_queue present_wait;
	vgpu_present_batch*present_head;
	vgpu_present_batch*present_tail;
	bool present_running;
	bool present_stop;
	task*present_worker;
	vgpu_test_present_hook test_present;
	bool test_worker;
};

void vgpu_device_get(virtio_gpu_device*gpu);
void vgpu_device_put(virtio_gpu_device*gpu);

extern bool vgpu_control_irq(virtio_queue*vq);
extern int vgpu_get_display_info(virtio_gpu_device*gpu,virtio_gpu_resp_display_info*response);
extern int vgpu_unref_resource(virtio_gpu_output*output);
extern int vgpu_set_scanout(virtio_gpu_output*output,bool enable);
extern int vgpu_register_output(virtio_gpu_device*gpu,unsigned scanout,uint32_t width,uint32_t height);
extern int vgpu_output_start(virtio_gpu_output*output,uint32_t width,uint32_t height);
extern int vgpu_output_stop(virtio_gpu_output*output);
extern int vgpu_output_refresh(virtio_gpu_output*output,uint32_t width,uint32_t height);
extern void vgpu_output_destroy(virtio_gpu_output*output);
extern int vgpu_present_start(virtio_gpu_output*output);
extern void vgpu_present_stop(virtio_gpu_output*output);
extern void vgpu_present_quiesce(virtio_gpu_output*output);
/* Complete one queued batch with its captured provider token. */
extern bool vgpu_complete_batch(
	virtio_gpu_output*output,const vgpu_present_batch*batch,int status
);
extern int vgpu_test_flush_worker(virtio_gpu_output*output,const area*dirty);
extern void vgpu_present_resume(virtio_gpu_output*output);
extern int vgpu_read_edid(virtio_gpu_output*output);
extern void vgpu_config_changed(virtio_device*vdev);
extern void vgpu_hotplug_work(work_struct*work);
extern void vgpu_hotplug_deferred(work_struct*work);
extern size_t vgpu_live_command_responses(void);
extern int vgpu_command(
	virtio_gpu_device*gpu,void*command,size_t command_size,
	void*data,size_t data_size,void*response,size_t response_size,uint32_t expected
);

#endif
