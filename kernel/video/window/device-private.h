/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_VIDEO_WINDOW_DEVICE_PRIVATE_H
#define KERNEL_VIDEO_WINDOW_DEVICE_PRIVATE_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<sys/window.h>
#include<kernel/core/driver.h>
#include<kernel/core/spinlock.h>
#include<kernel/fs/filesystem.h>
#include<kernel/mm/vma.h>
#include<kernel/task/sync.h>
#include<kernel/video/color.h>
#include<kernel/video/seat.h>
#include<kernel/video/window.h>

#define WINDOW_DEVICE_MAJOR 239U
#define WINDOW_EVENT_QUEUE_SIZE 128U

typedef struct window_device window_device;
typedef struct window_file window_file;

struct window_device{
	mutex lock;
	mutex clipboard_lock;
	mutex clipboard_update_lock;
	spinlock files_lock;
	device*display;
	window_compositor*compositor;
	window_seat*seat;
	window_file*files;
	window_file*retired;
	window_file*manager;
	window_file*accessibility_owner;
	window_file*clipboard_owner;
	void*clipboard_data;
	size_t clipboard_length;
	uint64_t clipboard_generation;
	uint32_t clipboard_format;
	uint32_t clipboard_owner_window_id;
	int32_t clipboard_owner_pid;
	uint64_t manager_generation;
	uint64_t accessibility_generation;
	unsigned input_users;
	unsigned index;
	size_t open_count;
	char name[24];
	bool registered;
	bool unregistering;
	bool teardown_complete;
};

struct window_file{
	window_device*device;
	window_file*next;
	window*win;
	mutex control_lock;
	spinlock event_lock;
	spinlock mapping_lock;
	wait_queue event_wait;
	struct window_event events[WINDOW_EVENT_QUEUE_SIZE];
	unsigned event_tail;
	unsigned event_count;
	uint64_t next_serial;
	int32_t owner_pid;
	uint32_t window_id;
	unsigned event_users;
	void*staging;
	/* The buffer of a destroyed window, kept for the client's mapping; see window_file_destroy_surface. */
	void*orphan;
	size_t orphan_size;
	size_t buffer_size;
	size_t map_size;
	size_t width;
	size_t height;
	size_t stride;
	color_format format;
	char title[WINDOW_TITLE_MAX];
	bool event_overflow;
	bool listed;
	bool has_window;
	bool manager;
	bool accessibility_owner;
	struct window_accessibility_node*accessibility_nodes;
	char*accessibility_text;
	size_t accessibility_node_count;
	size_t accessibility_text_length;
	uint64_t accessibility_snapshot_generation;
	bool closing;
	bool closed;
};

extern const file_operations window_device_fops;
extern int window_device_ioctl(
	file*fo,uint64_t action,uint64_t value,
	mm_struct*mm,intn_t*result
);
extern void window_file_queue_event(
	window_file*opened,uint32_t type,uint32_t flags,uint64_t cookie,uint64_t frame
);
extern void window_file_queue_event_data(
	window_file*opened,const struct window_event*event
);
extern bool window_file_event_get_locked(window_file*opened);
extern void window_file_event_put(window_file*opened);
extern void window_file_bind_surface(window_file*opened,uint32_t id);
extern void window_file_unbind_surface(window_file*opened);
extern int window_file_queue_configure(
	window_file*opened,uint64_t cookie,uint32_t flags
);
extern int window_file_create_retry(
	window_desktop*desktop,const window_config*config,window**result,
	unsigned retry_limit
);
extern int window_file_create(
	window_file*opened,struct window_ioctl_create*request
);
extern int window_file_resize(window_file*opened,struct window_ioctl_resize*request);
extern int window_file_damage(window_file*opened,struct window_ioctl_damage*request);
extern void window_device_seat_event(
	window_seat*seat,const window_seat_event*event,void*data
);
extern int window_device_registry_reserve(unsigned*index);
extern void window_device_registry_release(unsigned index);
extern int window_device_registry_publish(window_device*windowdev);
extern void window_device_registry_disable(window_device*windowdev);
extern void window_device_registry_remove(window_device*windowdev);
extern window_device*window_device_find(device*display);
extern window_device*window_device_acquire_output(unsigned index);
extern window_device*window_device_acquire_first_output(void);
extern window_device*window_device_acquire_next_output(size_t*cursor);
extern window_device*window_device_acquire_adjacent_output(
	unsigned index,bool next
);
extern void window_device_release_output(window_device*windowdev);
extern int window_input_add_output(window_device*windowdev);
/* Show WINDOW_LOCK_* on the LEDs of every keyboard; may sleep, so never under a spinlock. */
extern void window_input_set_leds(uint32_t locks);
extern void window_input_remove_output(window_device*windowdev);
extern void window_input_focus_changed(window_device*windowdev,bool focused);
extern int window_file_destroy_surface(window_file*opened,bool event);
/* Frees the buffer a destroyed window left behind for the client's mapping. */
extern void window_file_release_orphan(window_file*opened);
extern int window_file_fill_info(
	window_file*opened,struct window_ioctl_info*result
);
extern int window_device_manager_ioctl(
	window_file*opened,uint64_t action,uint64_t value,mm_struct*mm
);
extern int window_device_manager_snapshot(
	window_file*opened,uint32_t type,struct window_event*event
);
extern void window_device_manager_emit(
	window_device*windowdev,struct window_event*event
);
extern void window_device_manager_notify(window_file*opened,uint32_t type);
extern void window_device_manager_scene_changed(window_device*windowdev);
extern int window_device_accessibility_ioctl(
	window_file*opened,uint64_t action,uint64_t value,mm_struct*mm
);
extern void window_device_accessibility_release_owner(window_file*opened);
extern void window_device_accessibility_destroy(window_file*opened,bool notify);
extern void window_device_clipboard_init(window_device*windowdev);
extern void window_device_clipboard_destroy(window_device*windowdev);
extern void window_device_clipboard_release_owner(window_file*opened);
extern int window_device_clipboard_set_text(window_file*opened,const void*text,size_t length);
extern int window_device_clipboard_query(
	window_file*opened,struct window_ioctl_clipboard_status*status
);
extern int window_device_clipboard_read_text(
	window_file*opened,uint64_t generation,void*text,size_t capacity,bool truncate,
	struct window_ioctl_clipboard_read*result
);
extern int window_file_blit2d_fill(
	window_file*opened,struct window_ioctl_blit2d*request
);
extern int window_file_blit2d_status(
	window_file*opened,struct window_ioctl_blit2d_status*result
);
extern int window_device_clipboard_ioctl(
	window_file*opened,uint64_t action,uint64_t value,mm_struct*mm
);
extern bool window_file_mapping_matches(const file*fo,const void*data);

#endif
