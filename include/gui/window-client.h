/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_WINDOW_CLIENT_H
#define AUXILIARYOS_GUI_WINDOW_CLIENT_H

/*
 * A window on an output, through the output's object on the IPC bus,
 * /kernel/window/N: the calls are the object's methods, the pixels a buffer
 * it shares, and the events come on its Events channel.
 */

#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>
#include<pthread.h>
#include<sys/types.h>
#include<sys/window.h>
#include<linux/input-event-codes.h>
#include<gui/gesture.h>
#include<ipcbus-value.h>
#include<ipcbus.h>
#include<gui/accessibility.h>
#include<gui/eink.h>
#include<gui/geometry.h>
#include<gui/safe-area.h>
#include<gui/window-configuration.h>
#include<gui/safe-area.h>

#ifdef __cplusplus
extern "C"{
#endif

#define GUI_WINDOW_PATH_MAX 32U
#define GUI_WINDOW_EVENT_QUEUE 128U

typedef struct gui_window_client_ops gui_window_client_ops;
typedef struct gui_window_answer gui_window_answer;
typedef struct gui_window_create_options gui_window_create_options;
typedef struct gui_window_caps gui_window_caps;
typedef struct gui_window_info gui_window_info;
typedef struct gui_window_desktop gui_window_desktop;
typedef struct gui_window_blit2d_status gui_window_blit2d_status;
typedef struct gui_window_manager_status gui_window_manager_status;
typedef struct gui_window_manager_window gui_window_manager_window;
typedef struct gui_window_ui_probe gui_window_ui_probe;
typedef struct gui_window_snapshot gui_window_snapshot;
typedef struct gui_window_capture gui_window_capture;
typedef struct gui_window_clipboard_status gui_window_clipboard_status;
typedef struct gui_window_clipboard_read gui_window_clipboard_read;
typedef struct gui_window_accessibility_status gui_window_accessibility_status;
typedef struct gui_window_accessibility_window gui_window_accessibility_window;
typedef struct gui_window_accessibility_read gui_window_accessibility_read;
typedef struct gui_window_client gui_window_client;
typedef struct gui_eink_output gui_eink_output;

/*
 * What a call answered: value, a MAP, is readable until the client gives
 * the answer back. A transport that makes up its answers, a test's, writes
 * them into writer and closes them with gui_window_answer_finish; one from
 * the bus keeps it in result.
 */
struct gui_window_answer{
	ipcbus_view value;
	ipcbus_result result;
	/* Made by gui_window_answer_begin, and freed with the answer. */
	ipcbus_writer*writer;
	ipcbus_fdset fds;
	bool written;
	/* result holds what the transport gives back with release. */
	bool held;
};

/*
 * How a client reaches its output: the process's bus unless a test puts in
 * a transport of its own.
 */
struct gui_window_client_ops{
	/*
	 * Calls method on the output at path: 0, or -1 and errno. What came
	 * back, with a failure too, is in *answer.
	 */
	int(*call)(void*opaque,const char*path,const char*method,ipcbus_writer*args,gui_window_answer*answer);
	/* The same, not waiting for what comes back. */
	int(*send)(void*opaque,const char*path,const char*method,ipcbus_writer*args);
	/* Reads a property on the output object; optional for transports without properties. */
	int(*read_property)(void*opaque,const char*path,const char*name,gui_window_answer*answer);
	/* Gives back an answer the transport did not write itself. */
	void(*release)(void*opaque,gui_window_answer*answer);
	/* The output's events for the client start and stop: gui_window_client_deliver hands them over. */
	int(*listen)(void*opaque,gui_window_client*client);
	void(*unlisten)(void*opaque,gui_window_client*client);
	/* The buffer an answer shared, mapped writable, and unmapped. */
	void*(*map)(void*opaque,const ipcbus_shm_ref*ref);
	int(*unmap)(void*opaque,const ipcbus_shm_ref*ref,void*address);
	/* Waits up to timeout_ms, serving what arrives: more than 0 when something did, 0 when nothing, -1 and errno. */
	int(*wait)(void*opaque,int timeout_ms);
	/*
	 * The same, also ending once wake_fd or interrupt_fd, -1 for none, turns
	 * readable, which sets *woken and leaves it unread. Without it the interrupt
	 * of the process goes unheard, so such a transport is refused with ENOTSUP.
	 */
	int(*wait_wake)(void*opaque,int wake_fd,int interrupt_fd,int timeout_ms,bool*woken);
};

struct gui_window_create_options{
	uint32_t flags;
	bool monitor_ui;
	uint32_t id;
	/* Stable application identity; optional for older clients. */
	const char*application;
	uint32_t desktop_id;
	int64_t x;
	int64_t y;
	uint32_t width;
	uint32_t height;
	uint32_t border_width;
	uint32_t format;
	uint32_t border_argb;
	uint32_t opacity;
	uint32_t capabilities;
	uint32_t role;
	uint64_t cookie;
};

struct gui_window_caps{
	uint32_t features;
	uint32_t output_index;
	uint32_t supported_formats;
	uint32_t width;
	uint32_t height;
	/* Degrees the output is turned by; width and height are already the turned ones. */
	uint32_t rotation;
	uint32_t preferred_format;
	uint64_t output_generation;
	/* Valid with WINDOW_FEATURE_PHYSICAL_SIZE: active area and pixel density. */
	uint32_t width_mm;
	uint32_t height_mm;
	uint32_t dpi_x;
	uint32_t dpi_y;
	/* WINDOW_FORM_FACTOR_* policy from the output firmware description. */
	uint32_t form_factor;
	/* Valid with WINDOW_FEATURE_SAFE_AREA: panel geometry in native pixel coordinates. */
	gui_safe_area safe_area;
	/* Output policy supplied by the display driver. */
	bool eink;
	uint32_t refresh_hz;
	uint32_t update_ms;
	uint32_t partial_limit;
	uint32_t waveform_modes;
	bool temperature_supported;
	int32_t temperature_millidegrees;
};

struct gui_window_info{
	/* WINDOW_CREATE_* the window has now. */
	uint32_t flags;
	uint32_t id;
	uint64_t birth;
	uint32_t desktop_id;
	int64_t x;
	int64_t y;
	uint32_t width;
	uint32_t height;
	uint32_t frame_width;
	uint32_t frame_height;
	uint32_t border_width;
	uint32_t format;
	uint32_t border_argb;
	uint32_t opacity;
	int32_t z;
	uint64_t stride;
	uint64_t buffer_size;
	uint64_t map_size;
	uint64_t generation;
	uint64_t gesture_exclusion_epoch;
	uint64_t gesture_exclusion_revision;
	uint64_t navigation_epoch;
	uint64_t navigation_revision;
	uint32_t navigation_mode;
	uint32_t capabilities;
	bool navigation_immersive;
	bool navigation_handle_visible;
	bool navigation_back_handler;
	uint64_t frame;
	bool focused;
};

struct gui_window_desktop{
	uint32_t id;
	uint32_t window_count;
	uint64_t generation;
	bool active;
};

struct gui_window_blit2d_status{
	bool available;
	char engine[WINDOW_BLIT2D_ENGINE_NAME_MAX];
};

struct gui_window_manager_status{
	/* WINDOW_MANAGER_CLAIMED, _POINTER, _POINTER_VISIBLE and _LOCKED. */
	uint32_t flags;
	uint64_t generation;
	uint64_t focus_serial;
	uint32_t window_count;
	uint32_t focused_id;
	int64_t pointer_x;
	int64_t pointer_y;
	/* Plugged-in typing keyboards. */
	uint32_t keyboards;
};

struct gui_window_ui_probe{
	uint64_t attachment;
	uint64_t revision;
	uint64_t serial;
	uint64_t due_ns;
	uint32_t state;
};

struct gui_window_manager_window{
	/* WINDOW_STATE_*. */
	uint32_t flags;
	uint32_t index;
	uint32_t id;
	uint32_t client_id;
	uint32_t desktop_id;
	int32_t owner_pid;
	int32_t owner_tgid;
	int32_t owner_sid;
	uint32_t owner_uid;
	uint32_t owner_gid;
	bool no_keyboard_focus;
	uint64_t owner_bus;
	uint64_t birth;
	uint32_t role;
	uint32_t width;
	uint32_t height;
	int64_t x;
	int64_t y;
	int32_t z;
	uint32_t border_width;
	uint32_t format;
	uint32_t opacity;
	uint64_t generation;
	uint64_t gesture_exclusion_epoch;
	uint64_t gesture_exclusion_revision;
	uint64_t navigation_epoch;
	uint64_t navigation_revision;
	uint32_t navigation_mode;
	uint32_t capabilities;
	bool navigation_immersive;
	bool navigation_handle_visible;
	bool navigation_back_handler;
	uint64_t frame;
	enum window_activity_state activity;
	uint32_t activity_client;
	uint64_t activity_revision,activity_ack;
	char title[WINDOW_TITLE_MAX];
	char application[WINDOW_APPLICATION_ID_MAX];
	gui_window_ui_probe ui_probe;
	bool ui_probe_valid;
};

struct gui_window_snapshot{
	uint32_t id;
	uint32_t format;
	uint32_t width;
	uint32_t height;
	uint32_t stride;
	uint64_t copied;
	uint64_t frame;
	uint64_t generation;
};

/* The whole output as it is shown, at its own size. */
struct gui_window_capture{
	uint32_t format;
	uint32_t width;
	uint32_t height;
	uint32_t stride;
	uint64_t copied;
};

struct gui_window_clipboard_status{
	/* WINDOW_CLIPBOARD_STATUS_OWNED. */
	uint32_t flags;
	uint32_t format;
	uint64_t generation;
	uint64_t length;
	uint32_t owner_window_id;
	int32_t owner_pid;
};

struct gui_window_clipboard_read{
	uint32_t format;
	uint64_t generation;
	uint64_t length;
	uint64_t copied;
};

struct gui_window_accessibility_status{
	/* WINDOW_ACCESSIBILITY_OWNER_CLAIMED. */
	uint32_t flags;
	uint64_t generation;
	uint32_t window_count;
};

struct gui_window_accessibility_window{
	uint32_t index;
	uint32_t id;
	int32_t owner_pid;
	uint64_t generation;
	uint64_t snapshot_generation;
	uint64_t node_count;
	uint64_t text_length;
};

struct gui_window_accessibility_read{
	uint32_t id;
	uint64_t window_generation;
	uint64_t generation;
	uint64_t node_count;
	uint64_t text_length;
};

struct gui_window_client{
	const gui_window_client_ops*ops;
	void*opaque;
	pthread_mutex_t activity_lock;
	bool activity_lock_ready;
	/* The output's object, and this client's number on it; 0 while closed. */
	char path[GUI_WINDOW_PATH_MAX];
	uint32_t id;
	int activity_watch;
	uint32_t activity_window;
	uint64_t activity_revision;
	enum window_activity_state activity;
	bool activity_lost,activity_pending,activity_reset;
	bool frame_pending;
	uint64_t frame_clock_generation;
	uint64_t frame_request_cookie;
	uint8_t*activity_replay;
	uint64_t activity_generation,activity_replay_generation;
	uint64_t activity_replay_start,activity_replay_next,activity_replay_end;
	uint64_t activity_event_token,activity_pending_generation,activity_pending_token;
	bool activity_pending_replay;
	size_t activity_replay_count;
	uint64_t display_endpoint_id;
	bool display_endpoint_valid;
	bool listening;
	bool caps_valid;
	bool created;
	bool info_valid;
	bool manager_claimed;
	uint32_t manager_target_id;
	uint64_t manager_target_birth;
	bool accessibility_claimed;
	bool mapping_stale;
	/* The output went away, or its events stopped for good. */
	bool hangup;
	/* Alt state of this window's own key stream, for reserved shortcuts. */
	bool alt_held;
	gui_window_caps caps;
	gui_window_info info;
	gui_window_info mapped_info;
	/*
	 * The window's buffer as last shared, its descriptor kept until the
	 * next replaces it or the client knows it stale (-1); and the one
	 * mapped, at mapping.
	 */
	ipcbus_shm_ref buffer;
	ipcbus_shm_ref mapped;
	void*mapping;
	size_t mapping_size;
	/* Space shared with the output for what it copies out: snapshots, clipboard text. */
	ipcbus_shm_ref scratch;
	void*scratch_mapping;
	/* Events delivered and not read yet, GUI_WINDOW_EVENT_QUEUE of them at most, oldest at event_head. */
	struct window_event*events;
	unsigned event_head;
	unsigned event_count;
	bool event_overflow;
	bool frame_lost;
	bool ui_probe_changed;
	bool ui_event_lost;
	gui_window_ui_probe ui_probe;
	bool ui_probe_valid;
	int probe_subscription;
	/* The transport's list of the clients it delivers to. */
	gui_window_client*listen_next;
	/* Shared output policy; all clients on one output point at one object. */
	gui_eink_output*eink_output;
	gui_rect eink_damage;
	bool eink_damage_valid;
	bool eink_damage_full;
};

extern void gui_window_client_init(gui_window_client*client);
extern int gui_window_client_set_ops(
	gui_window_client*client,const gui_window_client_ops*ops,void*opaque
);
/* The output's object path, /kernel/window/N, into path of capacity bytes. */
extern int gui_window_output_path(unsigned output,char*path,size_t capacity);
extern int gui_window_client_open(gui_window_client*client,unsigned output);
extern int gui_window_client_open_path(gui_window_client*client,const char*path);
extern int gui_window_client_close(gui_window_client*client);
extern bool gui_window_client_is_open(const gui_window_client*client);
/*
 * Reads the immutable display endpoint identity published by this window
 * object. An open window is bound to one output for its lifetime: moving it
 * means close, open_path on the destination, then resolve again. Close,
 * output loss, and a lost event invalidate the cached identity; callers must
 * not use the old ID after any of them.
 */
extern int gui_window_client_resolve_display_endpoint(
	gui_window_client*client,uint64_t*endpoint_id
);
/* The descriptor to poll for the client's events: the process's bus. */
extern int gui_window_client_poll_fd(const gui_window_client*client);
/* Whether events wait to be read, so that polling would not see them. */
extern bool gui_window_client_has_events(const gui_window_client*client);
/*
 * Hands events from the output to the client, as a transport does: when
 * they overflow its queue, discard the oldest. Lifecycle events recover
 * from the property; ordinary events report WINDOW_EVENT_OVERFLOW.
 */
extern void gui_window_client_deliver(
	gui_window_client*client,const struct window_event*events,size_t count
);
/* Events were lost on the way: the client resynchronizes as after an overflow. */
extern void gui_window_client_deliver_lost(gui_window_client*client);
/* For a transport of a test's own: the arguments a call carries, readable. */
extern int gui_window_args_view(ipcbus_writer*args,ipcbus_view*view);
/* Invoke one client method with a MAP begun by the caller. The call consumes args. */
extern int gui_window_client_call_writer(
	gui_window_client*client,const char*method,ipcbus_writer*args,gui_window_answer*answer
);
extern void gui_window_answer_release(gui_window_client*client,gui_window_answer*answer);
/* For a transport of a test's own: writer starts the answer's MAP, finish closes it. */
extern ipcbus_writer*gui_window_answer_begin(gui_window_answer*answer);
extern int gui_window_answer_finish(gui_window_answer*answer);
extern int gui_window_client_get_caps(gui_window_client*client,gui_window_caps*caps);
/* Pixel density reported with WINDOW_FEATURE_PHYSICAL_SIZE; ENODATA when the output has no physical size. */
extern int gui_window_caps_dpi(const gui_window_caps*caps,uint32_t*dpi);
/* Copy the panel safe-area geometry a Caps answer reported. */
extern int gui_window_caps_safe_area(const gui_window_caps*caps,gui_safe_area*area);
/* Output N's capabilities: size, formats, density. */
extern int gui_window_output_caps(unsigned output,gui_window_caps*caps);
/* Override the process transport used by output-only helpers; NULL restores IPCBUS. */
extern int gui_window_output_set_transport(
	const gui_window_client_ops*ops,void*opaque
);
extern int gui_window_output_panel_brightness(unsigned output,uint32_t*level,uint32_t*maximum);
extern int gui_window_output_set_panel_brightness(unsigned output,uint32_t level);
extern int gui_window_output_set_panel_power(unsigned output,bool on);
/* Output N's pixel density. */
extern int gui_window_output_dpi(unsigned output,uint32_t*dpi);
/* Kernel validates an opaque window handle and reports its owner pid. */
extern int gui_window_output_validate(
	unsigned output,uint32_t id,pid_t*owner_pid,
	char*lease_name,size_t lease_capacity
);
/* The outputs there are, their indexes into outputs: how many, or -1 and errno. */
extern int gui_window_client_create(
	gui_window_client*client,const gui_window_create_options*options,uint32_t*id
);
extern int gui_window_client_destroy(gui_window_client*client);
extern int gui_window_client_get_info(gui_window_client*client,gui_window_info*info);
extern int gui_window_client_configuration_path(
	gui_window_client*client,char*path,size_t capacity
);
/* The WM-owned app configuration for this window, and its change channel. */
extern int gui_window_client_get_configuration(
	gui_window_client*client,gui_window_configuration*configuration
);
extern int gui_window_client_watch_configuration(
	gui_window_client*client,ipcbus_event_cb callback,void*userdata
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
extern int gui_window_client_ui_probe(gui_window_client*client,gui_window_ui_probe*probe);
extern int gui_window_client_ui_checkpoint(
	gui_window_client*client,uint64_t attachment,uint64_t serial,uint64_t*revision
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
extern int gui_window_client_set_secure_input(
	gui_window_client*client,bool secure,uint64_t cookie
);
extern int gui_window_client_set_opacity(
	gui_window_client*client,uint8_t opacity,uint64_t cookie
);
extern int gui_window_client_set_opacity_deferred(
	struct gui_window_client *client, uint8_t opacity,
	bool defer, uint64_t cookie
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
/* The same with no client, for an interface with no window yet. */
extern int gui_window_output_boot_logo(unsigned output,uint32_t flags,int64_t x,int64_t y,uint32_t size);
extern int gui_window_client_restack(
	gui_window_client*client,uint32_t operation,uint64_t cookie
);
extern int gui_window_client_damage(
	gui_window_client*client,const gui_rect*rect,uint64_t cookie
);
extern int gui_window_client_damage_bo(
	gui_window_client*client,const gui_rect*rect,uint32_t bo,uint64_t cookie
);
extern int gui_window_client_present(
	gui_window_client*client,bool upload_full,uint64_t cookie,uint64_t*frame
);
/* Request one display opportunity; only one request may be pending. */
extern int gui_window_client_request_frame(
	gui_window_client*client,uint64_t generation,uint64_t cookie,
	uint64_t earliest_ns,uint64_t*accepted_generation
);
extern int gui_window_client_cancel_frame(gui_window_client*client,uint64_t cookie);
/* Bind the client's presentation requests to an E-ink refresh policy. */
extern int gui_window_client_set_eink(
    gui_window_client*client,bool enabled
);
/* Bind the output policy used by every window on this output. */
extern int gui_window_client_set_output_eink(
	gui_window_client*client,bool enabled
);
/* Cancel the current output refresh request while retaining history. */
extern void gui_window_client_eink_cancel(gui_window_client*client);
/* Discard a pending output refresh request and reset its refresh state. */
extern void gui_window_client_eink_retire(gui_window_client*client);
extern int gui_window_client_blit2d_fill(
	gui_window_client*client,const gui_rect*rect,uint32_t argb,uint64_t cookie
);
extern int gui_window_client_blit2d_status(
	gui_window_client*client,gui_window_blit2d_status*status
);
extern int gui_window_client_next_event(
	gui_window_client*client,struct window_event*event
);
/* Complete the current lifecycle callback before reading more events. */
extern int gui_window_client_ack_activity(gui_window_client*client,const struct window_event*event);
extern int gui_window_client_wait_event(
	gui_window_client*client,struct window_event*event,int timeout_ms
);
/*
 * Also ends when wake_fd turns readable; woken says so, the fd is not read.
 * ENOTSUP for a wake_fd the transport cannot wait for; -1 is none.
 */
extern int gui_window_client_wait_event_wake(
	gui_window_client*client,struct window_event*event,int wake_fd,int timeout_ms,bool*woken
);
/* The same wait, but it takes no event and a signal ends it with EINTR; 1 when something came. */
extern int gui_window_client_wait_ready(
	gui_window_client*client,int wake_fd,int timeout_ms,bool*woken
);
/*
 * A process-wide fd that ends the wake wait, for work noticed outside it:
 * a signal, or a callback that ran before the loop went to sleep. It stays
 * readable until cleared. gui_window_interrupt() is safe in a signal handler.
 */
extern int gui_window_interrupt_open(void);
extern int gui_window_interrupt_fd(void);
extern void gui_window_interrupt(void);
extern void gui_window_interrupt_clear(void);
extern int gui_window_client_desktop_create(
	gui_window_client*client,uint32_t requested,gui_window_desktop*desktop
);
extern int gui_window_client_desktop_destroy(gui_window_client*client,uint32_t id);
extern int gui_window_client_desktop_get(
	gui_window_client*client,uint32_t id,gui_window_desktop*desktop
);
extern int gui_window_client_desktop_get_index(
	gui_window_client*client,uint32_t index,gui_window_desktop*desktop
);
extern int gui_window_client_desktop_activate(gui_window_client*client,uint32_t id);
extern int gui_window_client_set_desktop(gui_window_client*client,uint32_t id);
extern int gui_window_client_set_title(gui_window_client*client,const char*title);
/*
 * Says that every pixel of the buffer has this colour, so it need not be read;
 * NULL takes it back, as a new buffer and every present or damage does. ESTALE
 * when the output has another buffer by now, ENOTSUP for a window the kernel
 * draws on itself, ENOENT from an older kernel.
 */
extern int gui_window_client_set_solid(gui_window_client*client,const uint32_t*argb);
/* A shell-role window alone; losing it hands a held focus to the next window. */
extern int gui_window_client_set_keyboard_focusable(gui_window_client*client,bool focusable);
/* A shell-role window alone: gives it the focus with no manager to do so. */
extern int gui_window_client_take_keyboard_focus(gui_window_client*client);
/* Edge-back exclusions in this window's local pixel coordinates. */
extern int gui_window_client_set_gesture_exclusion(
	gui_window_client*client,const window_gesture_exclusion*rects,size_t count,
	uint64_t expected_epoch,uint64_t expected_revision
);
extern int gui_window_client_set_navigation(
	gui_window_client*client,bool immersive,bool handle_visible,bool back_handler,
	uint64_t expected_epoch,uint64_t expected_revision
);
extern int gui_window_client_complete_back(
	gui_window_client*client,uint64_t expected_epoch,uint64_t gesture,
	uint64_t revision,bool consumed
);
/* Answers WINDOW_EVENT_CLOSE_REQUEST: the window stays. Destroy it to agree. */
extern int gui_window_client_keep_open(gui_window_client*client);
extern int gui_window_client_clipboard_set_text(
	gui_window_client*client,const char*text,size_t length,uint64_t*generation
);
extern int gui_window_client_clipboard_query(
	gui_window_client*client,gui_window_clipboard_status*status
);
extern int gui_window_client_clipboard_read_text(
	gui_window_client*client,uint64_t generation,char*text,size_t capacity,
	bool truncate,gui_window_clipboard_read*result
);
extern int gui_window_client_manager_claim(
	gui_window_client*client,gui_window_manager_status*status
);
extern int gui_window_client_manager_release(gui_window_client*client);
extern int gui_window_client_manager_status(
	gui_window_client*client,gui_window_manager_status*status
);
extern int gui_window_client_manager_gesture_regions(
	gui_window_client*client,const wm_gesture_rect*regions,size_t count,
	bool provisional
);
extern int gui_window_client_manager_resolve_gesture(
	gui_window_client*client,uint64_t gesture,bool claim
);
extern int gui_window_client_manager_window(
	gui_window_client*client,uint32_t flags,uint32_t index,uint32_t id,
	uint64_t generation,gui_window_manager_window*window
);
extern int gui_window_client_manager_gesture_exclusion(
	gui_window_client*client,uint32_t flags,uint32_t index,uint32_t id,
	uint64_t generation,window_gesture_exclusion*rects,size_t*count,
	uint64_t*epoch,uint64_t*revision
);
extern int gui_window_client_manager_back(
	gui_window_client*client,uint32_t window,uint64_t gesture,uint64_t revision,
	uint32_t action,uint32_t progress,uint32_t edge
);
extern int gui_window_client_manager_snapshot(
	gui_window_client*client,uint32_t id,uint64_t generation,
	uint32_t width,uint32_t height,uint32_t format,void*buffer,size_t capacity,
	gui_window_snapshot*result
);
/* The same into shared memory of the caller's, made with ipcbus_shm_create: fd, capacity bytes from its start. */
extern int gui_window_client_manager_snapshot_shared(
	gui_window_client*client,uint32_t id,uint64_t generation,
	uint32_t width,uint32_t height,uint32_t format,int fd,size_t capacity,
	gui_window_snapshot*result
);
/* The whole output as shown; a NULL buffer only reports its size and stride in result. */
extern int gui_window_client_manager_capture(
	gui_window_client*client,uint32_t format,void*buffer,size_t capacity,
	gui_window_capture*result
);
extern int gui_window_client_manager_capture_shared(
	gui_window_client*client,uint32_t format,int fd,size_t capacity,gui_window_capture*result
);
extern int gui_window_client_manager_activate(
	gui_window_client*client,uint32_t id,bool activate_desktop,uint64_t cookie
);
extern int gui_window_client_manager_focus(
	gui_window_client*client,uint32_t id,bool activate_desktop,uint64_t cookie
);
extern int gui_window_client_manager_activity(
	gui_window_client*client,uint32_t id,uint64_t generation,bool visible,bool focused
);
extern int gui_window_client_manager_set_modal(gui_window_client*client,uint32_t id,bool modal,uint64_t cookie);
/* Locks the output behind the window, or unlocks it; the kernel keeps it locked when the manager goes. */
extern int gui_window_client_manager_set_locked(gui_window_client*client,uint32_t id,bool locked,uint64_t cookie);
extern int gui_window_client_manager_set_cursor(gui_window_client*client,uint32_t id,bool cursor,uint64_t cookie);
extern int gui_window_client_manager_move(
	gui_window_client*client,uint32_t id,int64_t x,int64_t y,uint64_t cookie
);
/* Hold the damage back so a paired move composes both windows together. */
extern int gui_window_client_manager_move_deferred(
	gui_window_client*client,uint32_t id,int64_t x,int64_t y,uint64_t cookie,
	bool defer
);
extern int gui_window_client_manager_move_opacity(
	gui_window_client*client,uint32_t id,int64_t x,int64_t y,uint8_t opacity,
	uint64_t cookie,bool defer
);
extern int gui_window_client_manager_transform(
	gui_window_client*client,uint32_t id,int64_t x,int64_t y,
	uint32_t width,uint32_t height,uint8_t opacity,uint32_t corner_radius,
	uint64_t cookie,bool defer
);
extern int gui_window_client_manager_resize(
	gui_window_client*client,uint32_t id,uint32_t width,uint32_t height,
	uint64_t cookie
);
extern int gui_window_client_manager_set_border(
	gui_window_client*client,uint32_t id,uint32_t width,uint32_t argb,
	uint64_t cookie
);
extern int gui_window_client_manager_set_opacity(
	gui_window_client*client,uint32_t id,uint8_t opacity,uint64_t cookie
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
/* Closes the window, but asks an owner that declared it wants to be asked first. */
extern int gui_window_client_manager_request_close(
	gui_window_client*client,uint32_t id
);
extern int gui_window_client_manager_inject_key(
	gui_window_client*client,uint32_t window_id,uint64_t focus_serial,uint32_t keycode,bool pressed,
	uint64_t cookie
);
extern int gui_window_client_manager_ime_arm(
	gui_window_client*client,uint32_t window_id,uint64_t focus_serial,
	uint64_t field,uint64_t generation,uint32_t overlay
);
extern int gui_window_client_manager_ime_disarm(gui_window_client*client,uint32_t window_id,uint64_t generation);
extern int gui_window_client_manager_ime_key(
	gui_window_client*client,uint32_t window_id,uint64_t focus_serial,
	uint64_t field,uint64_t generation,uint32_t code,bool shift
);
extern int gui_window_client_manager_send_input(
	gui_window_client*client,uint32_t window_id,uint32_t source_kind,
	uint16_t source_bustype,uint16_t source_vendor,uint16_t source_product,
	uint16_t source_version,uint16_t input_type,uint16_t input_code,
	int32_t input_value,uint64_t timestamp_ms,uint64_t sequence,uint64_t cookie
);
/* Cancels the touches on a window, which then sees nothing more of them: a swipe the manager takes for itself. */
extern int gui_window_client_manager_cancel_touches(gui_window_client*client,uint32_t window_id,uint64_t cookie);
extern int gui_window_client_manager_touchpad(
	gui_window_client*client,uint16_t source_bustype,uint16_t source_vendor,
	uint16_t source_product,uint16_t source_version,bool grabbed
);
extern int gui_window_client_accessibility_set(
	gui_window_client*client,const gui_accessibility_tree*tree,uint64_t*generation
);
extern int gui_window_client_accessibility_claim(
	gui_window_client*client,gui_window_accessibility_status*status
);
extern int gui_window_client_accessibility_release(gui_window_client*client);
extern int gui_window_client_accessibility_status(
	gui_window_client*client,gui_window_accessibility_status*status
);
extern int gui_window_client_accessibility_window(
	gui_window_client*client,uint32_t flags,uint32_t index,uint32_t id,
	uint64_t generation,gui_window_accessibility_window*window
);
extern int gui_window_client_accessibility_read(
	gui_window_client*client,uint32_t flags,uint32_t id,
		uint64_t window_generation,uint64_t generation,
	struct window_accessibility_node*nodes,size_t node_capacity,char*text,
	size_t text_capacity,gui_window_accessibility_read*result
);
extern int gui_window_client_accessibility_action(
	gui_window_client*client,uint32_t id,uint64_t window_generation,
		uint64_t generation,uint64_t node_id,
	gui_accessibility_action action,int64_t value,uint64_t cookie
);

/*
 * Restate a pen stroke as the given event types, for a handler that only knows
 * pointer or touch input. Returns false for anything that is not a pen stroke.
 */
static inline bool gui_window_event_stylus_input(
	const struct window_event*event,uint32_t down,uint32_t motion,uint32_t up,
	uint32_t cancel,struct window_event*translated
){
	if(!event||!translated||!WINDOW_EVENT_IS_STYLUS(event->type))return false;
	*translated=*event;
	translated->type=event->type==WINDOW_EVENT_STYLUS_DOWN?down:
		event->type==WINDOW_EVENT_STYLUS_MOTION?motion:
		event->type==WINDOW_EVENT_STYLUS_UP?up:cancel;
	translated->input=(struct window_event_input){
		.timestamp_ms=event->stylus.timestamp_ms,
		.sequence=event->stylus.sequence,
		.local_x=event->stylus.local_x,
		.local_y=event->stylus.local_y,
		.global_x=event->stylus.global_x,
		.global_y=event->stylus.global_y,
		.region=event->stylus.region,
		.slot=event->stylus.slot,
		.source_kind=event->stylus.source_kind,
		/* A pen tip is the primary button. */
		.input_type=EV_KEY,
		.input_code=BTN_LEFT,
		.input_value=event->type==WINDOW_EVENT_STYLUS_DOWN,
		.target_frame=event->stylus.target_frame,
		.seat_serial=event->stylus.seat_serial,
	};
	return true;
}

#ifdef __cplusplus
}
#endif

#endif
