/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_WINDOW_CLIENT_H
#define AUXILIARYOS_GUI_WINDOW_CLIENT_H

#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<sys/types.h>
#include<sys/window.h>
#include<gui/accessibility.h>
#include<gui/geometry.h>

#ifdef __cplusplus
extern "C"{
#endif

typedef struct gui_window_client_ops gui_window_client_ops;
typedef struct gui_window_create_options gui_window_create_options;
typedef struct gui_window_client gui_window_client;

struct gui_window_client_ops{
	int(*open)(void*opaque,const char*path,int flags);
	int(*close)(void*opaque,int fd);
	int(*ioctl)(void*opaque,int fd,unsigned long action,void*value);
	void*(*map)(void*opaque,int fd,size_t length);
	int(*unmap)(void*opaque,void*address,size_t length);
	ssize_t(*read)(void*opaque,int fd,void*buffer,size_t length);
	int(*wait)(void*opaque,int fd,int timeout_ms);
};

struct gui_window_create_options{
	uint32_t flags;
	uint32_t id;
	uint32_t desktop_id;
	int64_t x;
	int64_t y;
	uint32_t width;
	uint32_t height;
	uint32_t border_width;
	uint32_t format;
	uint32_t border_argb;
	uint32_t opacity;
	uint64_t cookie;
};

struct gui_window_client{
	const gui_window_client_ops*ops;
	void*opaque;
	int fd;
	bool nonblocking;
	bool caps_valid;
	bool created;
	bool info_valid;
	bool manager_claimed;
	bool accessibility_claimed;
	bool mapping_stale;
	/* Alt state of this window's own key stream, for reserved shortcuts. */
	bool alt_held;
	struct window_ioctl_caps caps;
	struct window_ioctl_info info;
	struct window_ioctl_info mapped_info;
	void*mapping;
	size_t mapping_size;
	uint8_t event_partial[sizeof(struct window_event)];
	size_t event_partial_size;
};

extern void gui_window_client_init(gui_window_client*client);
extern int gui_window_client_set_ops(
	gui_window_client*client,const gui_window_client_ops*ops,void*opaque
);
extern int gui_window_client_open(gui_window_client*client,unsigned output,bool nonblocking);
extern int gui_window_client_open_path(
	gui_window_client*client,const char*path,bool nonblocking
);
extern int gui_window_client_close(gui_window_client*client);
extern bool gui_window_client_is_open(const gui_window_client*client);
extern int gui_window_client_get_caps(
	gui_window_client*client,struct window_ioctl_caps*caps
);
/* Pixel density reported with WINDOW_FEATURE_PHYSICAL_SIZE; ENODATA when the output has no physical size. */
extern int gui_window_caps_dpi(const struct window_ioctl_caps*caps,uint32_t*dpi);
/* Open output N briefly and return its capabilities: size, formats, density. */
extern int gui_window_output_caps(unsigned output,struct window_ioctl_caps*caps);
/* Open output N briefly and return its pixel density. */
extern int gui_window_output_dpi(unsigned output,uint32_t*dpi);
extern int gui_window_client_create(
	gui_window_client*client,const gui_window_create_options*options,uint32_t*id
);
extern int gui_window_client_destroy(gui_window_client*client);
extern int gui_window_client_get_info(
	gui_window_client*client,struct window_ioctl_info*info
);
extern int gui_window_client_map(gui_window_client*client);
extern int gui_window_client_unmap(gui_window_client*client);
extern int gui_window_client_remap(gui_window_client*client);
extern int gui_window_client_sync_mapping(gui_window_client*client);
extern void*gui_window_client_pixels(const gui_window_client*client);
extern size_t gui_window_client_mapping_size(const gui_window_client*client);
extern bool gui_window_client_event_replaces_buffer(
	const gui_window_client*client,const struct window_event*event
);
extern int gui_window_client_move(
	gui_window_client*client,int64_t x,int64_t y,uint64_t cookie
);
extern int gui_window_client_resize(
	gui_window_client*client,uint32_t width,uint32_t height,uint64_t cookie
);
extern int gui_window_client_set_border(
	gui_window_client*client,uint32_t width,uint32_t argb,uint64_t cookie
);
extern int gui_window_client_set_visible(
	gui_window_client*client,bool visible,uint64_t cookie
);
extern int gui_window_client_set_opacity(
	gui_window_client*client,uint8_t opacity,uint64_t cookie
);
/*
 * Hands the kernel's boot logo over: WINDOW_BOOT_LOGO_EXIT moves it onto the
 * size x size square at (x,y) on the output, or with size 0 shrinks it away,
 * returning once it has; WINDOW_BOOT_LOGO_DONE says the interface covers it.
 * Nothing happens once the logo has gone.
 */
extern int gui_window_client_boot_logo(
	gui_window_client*client,uint32_t flags,int64_t x,int64_t y,uint32_t size
);
/* The same through a client of its own, for an interface with no window yet. */
extern int gui_window_output_boot_logo(unsigned output,uint32_t flags,int64_t x,int64_t y,uint32_t size);
extern int gui_window_client_restack(
	gui_window_client*client,uint32_t operation,uint64_t cookie
);
extern int gui_window_client_damage(
	gui_window_client*client,const gui_rect*rect,uint64_t cookie
);
extern int gui_window_client_present(
	gui_window_client*client,bool upload_full,uint64_t cookie,uint64_t*frame
);
extern int gui_window_client_blit2d_fill(
	gui_window_client*client,const gui_rect*rect,uint32_t argb,uint64_t cookie
);
extern int gui_window_client_blit2d_status(
	gui_window_client*client,struct window_ioctl_blit2d_status*status
);
extern int gui_window_client_next_event(
	gui_window_client*client,struct window_event*event
);
extern int gui_window_client_wait_event(
	gui_window_client*client,struct window_event*event,int timeout_ms
);
extern int gui_window_client_desktop_create(
	gui_window_client*client,uint32_t requested,struct window_ioctl_desktop*desktop
);
extern int gui_window_client_desktop_destroy(gui_window_client*client,uint32_t id);
extern int gui_window_client_desktop_get(
	gui_window_client*client,uint32_t id,struct window_ioctl_desktop*desktop
);
extern int gui_window_client_desktop_get_index(
	gui_window_client*client,uint32_t index,struct window_ioctl_desktop*desktop
);
extern int gui_window_client_desktop_activate(gui_window_client*client,uint32_t id);
extern int gui_window_client_set_desktop(gui_window_client*client,uint32_t id);
extern int gui_window_client_set_title(gui_window_client*client,const char*title);
extern int gui_window_client_clipboard_set_text(
	gui_window_client*client,const char*text,size_t length,uint64_t*generation
);
extern int gui_window_client_clipboard_query(
	gui_window_client*client,struct window_ioctl_clipboard_status*status
);
extern int gui_window_client_clipboard_read_text(
	gui_window_client*client,uint64_t generation,char*text,size_t capacity,
	bool truncate,struct window_ioctl_clipboard_read*result
);
extern int gui_window_client_manager_claim(
	gui_window_client*client,struct window_ioctl_manager*status
);
extern int gui_window_client_manager_release(gui_window_client*client);
extern int gui_window_client_manager_status(
	gui_window_client*client,struct window_ioctl_manager*status
);
extern int gui_window_client_manager_window(
	gui_window_client*client,uint32_t flags,uint32_t index,uint32_t id,
	uint64_t generation,struct window_ioctl_window*window
);
extern int gui_window_client_manager_action(
	gui_window_client*client,const struct window_ioctl_manager_action*action
);
extern int gui_window_client_manager_snapshot(
	gui_window_client*client,uint32_t id,uint64_t generation,
	uint32_t width,uint32_t height,uint32_t format,void*buffer,size_t capacity,
	struct window_ioctl_manager_snapshot*result
);
/* The whole output as shown; a NULL buffer only reports its size and stride in result. */
extern int gui_window_client_manager_capture(
	gui_window_client*client,uint32_t format,void*buffer,size_t capacity,
	struct window_ioctl_manager_capture*result
);
extern int gui_window_client_manager_activate(
	gui_window_client*client,uint32_t id,bool activate_desktop,uint64_t cookie
);
extern int gui_window_client_manager_move(
	gui_window_client*client,uint32_t id,int64_t x,int64_t y,uint64_t cookie
);
/* Hold the damage back so a paired move composes both windows together. */
extern int gui_window_client_manager_move_deferred(
	gui_window_client*client,uint32_t id,int64_t x,int64_t y,uint64_t cookie,
	bool defer
);
extern int gui_window_client_manager_resize(
	gui_window_client*client,uint32_t id,uint32_t width,uint32_t height,
	uint64_t cookie
);
extern int gui_window_client_manager_set_border(
	gui_window_client*client,uint32_t id,uint32_t width,uint32_t argb,
	uint64_t cookie
);
extern int gui_window_client_manager_set_desktop(
	gui_window_client*client,uint32_t id,uint32_t desktop_id,uint64_t cookie
);
extern int gui_window_client_manager_restack(
	gui_window_client*client,uint32_t id,uint32_t operation,uint64_t cookie
);
extern int gui_window_client_manager_set_visible(
	gui_window_client*client,uint32_t id,bool visible,uint64_t cookie
);
extern int gui_window_client_manager_close_window(
	gui_window_client*client,uint32_t id
);
extern int gui_window_client_manager_inject_key(
	gui_window_client*client,uint32_t window_id,uint32_t keycode,bool pressed,
	uint64_t cookie
);
extern int gui_window_client_accessibility_set(
	gui_window_client*client,const gui_accessibility_tree*tree,uint64_t*generation
);
extern int gui_window_client_accessibility_claim(
	gui_window_client*client,struct window_ioctl_accessibility_owner*status
);
extern int gui_window_client_accessibility_release(gui_window_client*client);
extern int gui_window_client_accessibility_status(
	gui_window_client*client,struct window_ioctl_accessibility_owner*status
);
extern int gui_window_client_accessibility_window(
	gui_window_client*client,uint32_t flags,uint32_t index,uint32_t id,
	uint64_t generation,struct window_ioctl_accessibility_window*window
);
extern int gui_window_client_accessibility_read(
	gui_window_client*client,uint32_t flags,uint32_t id,uint64_t generation,
	struct window_accessibility_node*nodes,size_t node_capacity,char*text,
	size_t text_capacity,struct window_ioctl_accessibility_read*result
);
extern int gui_window_client_accessibility_action(
	gui_window_client*client,uint32_t id,uint64_t generation,uint64_t node_id,
	gui_accessibility_action action,int64_t value,uint64_t cookie
);

#ifdef __cplusplus
}
#endif

#endif
