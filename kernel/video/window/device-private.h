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
#include<kernel/ipc/ipcbus.h>
#include<kernel/mm/shmem.h>
#include<kernel/task/sync.h>
#include<kernel/task/task-api.h>
#include<kernel/interaction/input/input.h>
#include<kernel/task/workqueue.h>
#include<kernel/video/color.h>
#include<kernel/video/seat.h>
#include<kernel/video/window.h>
#include<kernel/interaction/display/display-frame.h>
#include<kernel/interaction/display/gfx2d.h>
#include<kernel/interaction/display/display-endpoint.h>

#define WINDOW_EVENT_QUEUE_SIZE 128U
/* Where an output's windows are served: WINDOW_BUS_PREFIX and its index. */
#define WINDOW_BUS_PREFIX "/kernel/window/"
#define WINDOW_BUS_PATH_MAX 32U
/* How many methods an output serves; see device-bus.c. */
#define WINDOW_BUS_METHOD_MAX 72U

typedef struct window_device window_device;
typedef struct window_client window_client;
typedef struct window_staging window_staging;
typedef struct window_request window_request;
typedef struct window_method window_method;
typedef void(*window_endpoint_read_hook)(window_device*windowdev,void*data);

#ifdef CONFIG_FULL_SELFTEST
typedef void(*window_client_test_hook)(window_client*client);
extern void window_client_set_schedule_test_hook(window_client_test_hook hook);
/* Called ahead of each input queued for a client, with no lock held. */
extern void window_client_set_input_test_hook(window_client_test_hook hook);
#endif

typedef struct window_clipboard_store window_clipboard_store;
typedef struct window_clipboard_store_stage window_clipboard_store_stage;

struct window_clipboard_store{
	void*data;
	size_t length;
	bool metadata_reserved;
};

struct window_clipboard_store_stage{
	void*data;
	size_t length;
	bool reserved;
	bool metadata_reserved;
};

struct window_device{
	mutex lock;
	mutex endpoint_lifetime_lock;
	mutex clipboard_lock;
	mutex clipboard_update_lock;
	mutex eink_lock;
	mutex clipboard_operation_lock;
	spinlock clients_lock;
	device*display;
	window_compositor*compositor;
	window_seat*seat;
	window_client*clients;
	window_client*retired;
	delayed_work retired_reap_work;
	window_client*manager;
	uint64_t manager_epoch;
	/*
	 * The birth of the window the manager locked the output behind, 0 when it
	 * is not locked. It outlives that window and the manager: only a manager
	 * unlocks. Under clients_lock.
	 */
	uint64_t lock_birth;
	window_client*accessibility_owner;
	window_client*clipboard_owner;
	window_clipboard_store clipboard_store;
	uint64_t clipboard_generation;
	uint32_t clipboard_format;
	uint32_t clipboard_owner_window_id;
	int32_t clipboard_owner_pid;
	uint64_t manager_generation;
	/* Private gesture ownership has its own lifetime, unlike scene revision. */
	uint64_t gesture_generation;
	uint64_t accessibility_generation;
	uint64_t next_window_birth;
	uint64_t endpoint_id;
	uint64_t attachment_id;
	unsigned endpoint_role;
	unsigned endpoint_scanout;
	char connector_key[192];
	unsigned input_users;
	unsigned index;
	/*
	 * Taken when the output object is created and never reused, so a reused
	 * index is told apart. Unlike the display generation, a mode change or a
	 * rotation keeps it.
	 */
	uint64_t serial;
	size_t client_count;
	uint32_t next_client_id;
	uint64_t next_ui_attachment;
	char path[WINDOW_BUS_PATH_MAX];
	ipcbus_kchannel*events;
	ipcbus_kproperty*input_modes;
	ipcbus_kproperty*engines;
	ipcbus_kproperty*display_endpoint_id;
	ipcbus_kproperty*capabilities;
	ipcbus_kproperty*eink;
	ipcbus_kproperty*waveform;
	ipcbus_kproperty*power;
	ipcbus_kproperty*temperature;
	bool eink_capable;
	bool eink_pending;
	bool eink_pending_full;
	uint32_t eink_partial_count;
	uint32_t eink_partial_limit;
	uint32_t eink_refresh_hz;
	uint32_t eink_update_ms;
	uint32_t eink_waveform;
	uint32_t eink_power_profile;
	int32_t eink_temperature_millidegrees;
	bool eink_temperature_supported;
	uint64_t eink_generation;
	uint64_t eink_pending_generation;
	uint64_t eink_pending_frame;
	uint64_t eink_pending_cookie;
	uint64_t eink_pending_bus;
	uint32_t eink_pending_client_id;
	uint64_t eink_last_complete_ms;
	ipcbus_kmethod*methods[WINDOW_BUS_METHOD_MAX];
	size_t method_count;
	/* Self-test hook for fixing endpoint-read and teardown ordering. */
	window_endpoint_read_hook endpoint_read_hook;
	void*endpoint_read_hook_data;
	/* what each method is handed: this output and its entry in the table; see device-bus.c */
	void*method_bindings;
	bool registered;
	bool unregistering;
	bool teardown_complete;
#ifdef CONFIG_SELFTEST
	/* The hotplug fixture can hold event work while testing queue limits. */
	bool test_events_paused;
#endif
};

/*
 * A window's pixels as its client draws them: a sealed memfd the client
 * maps through an SHM value, kept mapped here for as long as the window
 * shows it.
 */
struct window_staging{
	file*memfd;
	gfx_bo*bo;
	shmem_kmapping*mapping;
	void*buffer;
	size_t buffer_size;
	size_t map_size;
	size_t width;
	size_t height;
	size_t stride;
	color_format format;
};

/*
 * What a program opened on an output with Open: one window at a time, and
 * the roles it may hold. It belongs to the bus that opened it, and goes
 * with that bus.
 */
struct window_client{
	window_device*device;
	window_client*next;
	window_client*owner_next;
	struct task*owner_task;
	window*win;
	struct window_gfx2d*gfx;
	struct gfx2d_queue*gfx_queue;
	mutex control_lock;
	mutex frame_lock;
	spinlock event_lock;
	work_struct event_work;
	struct window_event events[WINDOW_EVENT_QUEUE_SIZE];
	unsigned event_tail;
	unsigned event_count;
	uint64_t next_serial;
	/* The seat's last word on the focus, and whether the last one sent to the client was that it has it. */
	struct window_event focus_event;
	bool focus_heard;
	uint64_t bus;
	task*ui_task;
	uint64_t ui_mm_id;
	uint64_t ui_instance;
	pid_t owner_tgid;
	pid_t owner_sid;
	uint64_t ui_attachment;
	uint64_t ui_revision;
	uint64_t ui_serial;
	uint64_t ui_due_ns;
	uint64_t ui_budget_ns;
	uint64_t ui_monitor_budget_ns;
#ifdef CONFIG_FULL_SELFTEST
	int ui_test_property_error;
	int event_test_send_error;
	unsigned event_test_sends_failed;
	void(*close_test_check)(window_client*client);
#endif
	uint32_t ui_state;
	ipcbus_kproperty*ui_probe_property;
	char ui_probe_path[IPCBUS_PATH_MAX];
	bool ui_notify_pending;
	ipcbus_kmethod*owner_lease;
	char owner_lease_name[32];
	ipcbus_kwatch*watch;
	int32_t owner_pid;
	uid_t owner_uid;
	gid_t owner_gid;
	uint8_t owner_role;
	/* The opener was a full root admin, as the kernel stamped its call. */
	bool owner_full_admin;
	uint64_t birth;
	uint32_t role;
	uint32_t id;
	uint32_t window_id;
	unsigned users;
	window_staging staging;
	/*
	 * The buffers a resize replaced, kept mapped until the client says it
	 * draws into the new one, with its next Damage or Present.
	 */
	window_staging retired_staging;
	ipcbus_kproperty*activity_property;
	ipcbus_kproperty*frame_clock_property;
	display_frame_listener frame_listener;
	enum window_activity_state activity;
	uint64_t activity_revision,activity_ack;
	uint64_t frame_generation,frame_display_generation,frame_cookie;
	uint64_t frame_request_serial;
	bool frame_pending,frame_listening;
	uint8_t*activity_history;
	bool uncached;
	char title[WINDOW_TITLE_MAX];
	char application[WINDOW_APPLICATION_ID_MAX];
	window_gesture_exclusion gesture_exclusions[WINDOW_GESTURE_EXCLUSION_MAX];
	size_t gesture_exclusion_count;
	window_gesture_exclusion gesture_exclusion_effective[WINDOW_GESTURE_EXCLUSION_MAX];
	size_t gesture_exclusion_effective_count;
	uint64_t gesture_exclusion_revision;
	uint64_t gesture_exclusion_epoch;
	uint64_t navigation_revision;
	uint32_t capabilities;
	/* When the close request the owner has not answered yet was sent, or 0. */
	uint64_t close_requested;
	uint64_t navigation_epoch;
	uint64_t back_gesture;
	uint64_t back_revision;
	uint32_t back_edge;
	bool navigation_immersive;
	bool navigation_handle_visible;
	bool navigation_back_handler;
	bool back_pending;
	bool event_overflow;
	bool event_frame_lost;
	bool event_lost;
	bool listed;
	bool owner_listed;
	bool has_window;
	uint64_t ime_generation;
	bool manager;
	/* Synthetic seat input is not delivered while this is set. */
	bool secure_input;
	/* The lock kept a clipboard change from the client. Under clipboard_update_lock. */
	bool clipboard_held;
	bool accessibility_owner;
	struct window_accessibility_node*accessibility_nodes;
	char*accessibility_text;
	size_t accessibility_node_count;
	size_t accessibility_text_length;
	uint64_t accessibility_snapshot_generation;
	bool closing;
	bool closed;
};

extern void window_client_update_effective(
	window_client*client,const window_info*info
);

/*
 * One call on an output: its arguments, the client they name, and the
 * answer being written, which the dispatcher sends with the descriptors it
 * shares.
 */
struct window_request{
	ipcbus_kcall*call;
	ipcbus_view args;
	window_device*device;
	window_client*client;
	ipcbus_writer reply;
	file*files[2];
	size_t file_count;
	bool replying;
	/* Serve the client only while its window holds the keyboard. */
	bool foreground_only;
};

typedef int(*window_method_fn)(window_request*request);

extern int window_method_bo_create(window_request*request);
extern int window_method_bo_import(window_request*request);
extern int window_method_bo_release(window_request*request);
extern int window_method_gfx2d_submit(window_request*request);
extern int window_method_gfx2d_check(window_request*request);
extern int window_method_gfx2d_info(window_request*request);
extern int window_method_gfx2d_wait(window_request*request);
extern void window_gfx2d_close(window_client*client);
/* Get a transient queue reference without taking another client's lock. */
extern gfx2d_queue*window_gfx2d_queue_ref(window_client*client);
#ifdef CONFIG_FULL_SELFTEST
typedef void(*window_gfx2d_queue_ref_test_hook)(
	window_client*client,gfx2d_queue*queue,void*data
);
extern void window_gfx2d_set_queue_ref_test_hook(
	window_gfx2d_queue_ref_test_hook hook,void*data
);
extern void window_gfx2d_set_queue_fence_test_hook(
	window_gfx2d_queue_ref_test_hook hook,void*data
);
extern void window_gfx2d_queue_fence_test_hook(
	window_client*client,gfx2d_queue*queue
);
#endif
extern void window_gfx2d_cancel(window_client*client);
extern int window_gfx2d_bo_ref(window_client*client,uint32_t id,gfx_bo**result);
extern int window_gfx2d_register(window_device*windowdev);
extern void window_gfx2d_unregister(window_device*windowdev);

/*
 * NO_CLIENT: no client is named; NO_LOCK: the client's control lock is not
 * taken; OWNER: system UI identity is checked before dispatch.
 */
#define WINDOW_METHOD_NO_CLIENT 0x1U
#define WINDOW_METHOD_NO_LOCK   0x2U
#define WINDOW_METHOD_OWNER     0x4U
#define WINDOW_METHOD_WM        0x8U
#define WINDOW_METHOD_ASSISTIVE 0x10U
#define WINDOW_METHOD_BOOTLOGO  0x20U
#define WINDOW_METHOD_MANAGER   (WINDOW_METHOD_OWNER|WINDOW_METHOD_WM)
#define WINDOW_METHOD_FOREGROUND 0x40U
#define WINDOW_METHOD_WORKSPACE 0x80U

struct window_method{
	const char*name;
	window_method_fn fn;
	unsigned flags;
};

/* ------------------------------------------------------------ arguments */
/*
 * An argument of the request: 0 with *value set, ENOENT when it is left
 * out, EINVAL when it is of another type or out of range.
 */
extern bool window_arg_null(const window_request*request,const char*key);
extern int window_arg_uint(const window_request*request,const char*key,uint64_t maximum,uint64_t*value);
extern int window_arg_int(const window_request*request,const char*key,int64_t*value);
extern int window_arg_bool(const window_request*request,const char*key,bool*value);
extern int window_arg_string(const window_request*request,const char*key,char*text,size_t capacity);
extern int window_arg_u32(const window_request*request,const char*key,uint32_t*value);
/* A blob argument, read in place: valid while the call runs. */
extern int window_arg_blob(const window_request*request,const char*key,const void**data,size_t*length);
/* An SHM argument, mapped for the call: release with window_arg_shm_release. */
extern int window_arg_shm(
	const window_request*request,const char*key,bool writable,
	shmem_kmapping**mapping,void**address,size_t*size
);
extern int window_arg_shm_limited(
	const window_request*request,const char*key,bool writable,size_t maximum,
	shmem_kmapping**mapping,void**address,size_t*size
);
extern void window_arg_shm_release(shmem_kmapping*mapping);
/* An argument that must be there: as window_arg_*, but ENOENT reads as EINVAL. */
extern int window_arg_require(int result);
extern void window_reply_key(window_request*request,const char*key);

/* -------------------------------------------------------------- answers */
/* The answer is a map these add to; a method that writes none answers nothing. */
extern void window_reply_uint(window_request*request,const char*key,uint64_t value);
extern void window_reply_int(window_request*request,const char*key,int64_t value);
extern void window_reply_bool(window_request*request,const char*key,bool value);
extern void window_reply_string(window_request*request,const char*key,const char*value);
extern void window_reply_null(window_request*request,const char*key);
extern void window_reply_blob(window_request*request,const char*key,const void*data,size_t length);
extern void window_reply_ui_probe(window_request*request,window_client*client);
extern void window_reply_ui_probe_direct(window_request*request,window_client*client);
extern void window_reply_array_begin(window_request*request,const char*key);
extern void window_reply_array_uint(window_request*request,uint64_t value);
extern void window_reply_array_end(window_request*request);
extern void window_reply_map_begin(window_request*request,const char*key);
extern void window_reply_map_uint(window_request*request,const char*key,uint64_t value);
extern void window_reply_map_string(window_request*request,const char*key,const char*value);
extern void window_reply_map_end(window_request*request);
/* Share a file as an SHM value of the answer: ENOSPC once two are shared. */
extern int window_reply_shm(window_request*request,const char*key,file*memfd,uint64_t size,bool writable);

/* --------------------------------------------------------------- clients */
extern int window_client_create(
	window_device*windowdev,uint64_t bus,int32_t pid,int32_t tgid,uid_t uid,gid_t gid,
	uint8_t role,ipcbus_kcall*call,window_client**result
);
/* Stamp a client with who opened it, from the call that did: window_client_create does this, and the self tests that open none. */
extern void window_client_set_owner(
	window_client*client,int32_t pid,int32_t tgid,uid_t uid,gid_t gid,uint8_t role,const ipcbus_kcall*call
);
/* A client of windowdev made from nothing, as window_client_create and the self tests make one. */
extern void window_client_init(window_client*client,window_device*windowdev);
extern bool window_client_owner_alive(const window_client*client);
extern bool window_client_called_by(const window_client*client,const ipcbus_kcall*call);
/* Tie a client to the bus making the call: once that bus closes, so does the client. */
extern int window_client_watch(window_client*client,ipcbus_kcall*call);
/* Ends a client: its window, its roles, its buffers; it is freed once nobody holds it. */
extern void window_client_close(window_client*client);
extern void window_client_close_held(window_client*client);
extern void window_client_close_owned(window_client*client);
/* A client of windowdev by id that bus owns, held: release with window_client_put. */
extern window_client*window_client_find(window_device*windowdev,uint32_t id,uint64_t bus);
extern bool window_device_bus_owned(window_device*windowdev,uint64_t bus);
extern bool window_client_get_locked(window_client*client);
extern void window_client_put(window_client*client);
extern void window_client_queue_event(
	window_client*client,uint32_t type,uint32_t flags,uint64_t cookie,uint64_t frame
);
extern void window_client_queue_event_data(window_client*client,const struct window_event*event);
extern int window_device_input_modes_read(
	ipcbus_writer*w,const ipcbus_kread*read,void*priv
);
extern int window_device_input_modes_write(
	ipcbus_writer*w,window_device*windowdev
);
extern int window_reply_input_modes(window_request*request);
extern bool window_event_back_cancel(const struct window_event*event);
extern bool window_client_queue_event_data_taken(
	window_client*client,const struct window_event*event,bool*overflowed
);
extern bool window_client_queue_event_data_checked(
	window_client*client,const struct window_event*event
);
extern struct window_event window_device_translate_input(const window_seat_event*source);
extern bool window_manager_is_owner_locked(window_client*client);
/* Whether the output is locked and the client is not the lock screen; under clients_lock. */
extern bool window_client_behind_lock_locked(const window_client*client);
extern int window_client_set_locked(window_client*client,bool locked);
extern void window_device_ime_revoke_client(window_client*client);
extern void window_device_gesture_owner_changed(
	window_device*windowdev,const window_seat_gesture_owner*owner
);
extern int window_client_queue_input_event(window_client*client,const struct window_event*event);
extern bool window_client_queue_input_event_armed(
	window_client*client,const struct window_event*event,bool reset,bool*probe_armed
);
extern void window_client_ui_notify(window_client*client);
extern void window_client_ui_cancel(window_client*client);
extern void window_client_ui_revoke(window_client*client);
extern int window_client_ui_checkpoint(window_request*request);
extern int window_method_ui_probe(window_request*request);
extern int window_client_ui_probe_read(
	ipcbus_writer*w,const ipcbus_kread*read,void*private
);
extern int window_client_ui_enable(window_client*client,bool enable);
extern bool window_client_ui_expired(const window_client*client,uint64_t now_ns);
extern void window_client_drop_input_events(window_client*client);
extern void window_client_settle_focus(window_client*client);
extern bool window_client_queue_event_data_checked(
	window_client*client,const struct window_event*event
);
extern void window_device_gesture_owner_changed(
	window_device*windowdev,const window_seat_gesture_owner*owner
);
extern void window_client_bind_surface(window_client*client,uint32_t id);
extern void window_client_unbind_surface(window_client*client);
extern int window_client_queue_configure(window_client*client,uint64_t cookie,uint32_t flags);
extern int window_client_destroy_surface(window_client*client,bool event);
extern int window_client_activity_create(window_client*client);
extern int window_client_activity_update(window_client*client,bool visible,bool focused);
extern int window_client_activity_finish(window_client*client);
extern int window_method_activity_ack(window_request*request);
extern int window_method_request_frame(window_request*request);
#if defined(CONFIG_FULL_SELFTEST) && CONFIG_FULL_SELFTEST
extern void window_client_frame_test_init(window_client*client);
extern void window_client_set_frame_request_test_hook(void(*hook)(window_client*client));
extern void window_client_set_activity_finish_test_error(int error);
extern void window_device_reap_retired_test(window_device*windowdev);
#endif
extern int window_method_cancel_frame(window_request*request);
extern void window_device_manager_activity_ack(window_client*client,uint64_t revision,bool reset);
extern int window_client_fill_info(window_client*client,window_info*info,uint32_t*desktop_id);
extern int window_client_window_info_retry(window*win,window_info*result);
extern int window_client_create_retry(
	window_desktop*desktop,const window_config*config,window**result,unsigned retry_limit
);
/* A buffer for a window: a sealed memfd of at least minimum_map bytes, mapped here. */
extern int window_staging_alloc(
	size_t width,size_t height,color_format format,size_t minimum_map,bool uncached,window_staging*result
);
extern void window_staging_free(window_staging*staging);
extern int window_client_upload(window_client*client,const area*dirty);
/* The client draws into its current buffer: one a resize replaced can go. */
extern void window_client_staging_settled(window_client*client);

/* ---------------------------------------------------------- formats, colors */
extern int window_format_from_value(uint32_t value,color_format*format);
extern uint32_t window_format_value(color_format format);
extern color window_color_from_argb(uint32_t value);
extern uint32_t window_color_argb(color value);

/* --------------------------------------------------------------- methods */
extern int window_method_caps(window_request*request);
extern uint32_t window_form_factor_from_output(const of_node*node);
extern int window_method_panel_brightness(window_request*request);
extern int window_method_panel_power(window_request*request);
extern int window_method_create(window_request*request);
extern int window_method_buffer(window_request*request);
extern int window_method_destroy(window_request*request);
extern int window_method_info(window_request*request);
extern int window_method_move(window_request*request);
extern int window_method_resize(window_request*request);
extern int window_method_set_border(window_request*request);
extern int window_method_set_visible(window_request*request);
extern int window_method_set_secure_input(window_request*request);
extern int window_method_set_opacity(window_request*request);
extern int window_method_set_solid(window_request*request);
extern int window_method_restack(window_request*request);
extern int window_method_damage(window_request*request);
extern int window_method_present(window_request*request);
extern int window_method_cancel_present(window_request*request);
extern int window_method_select_waveform(window_request*request);
extern int window_method_set_power_profile(window_request*request);
extern int window_eink_register(window_device*windowdev);
extern void window_eink_unregister(window_device*windowdev);
extern int window_eink_present_begin(window_device*windowdev,bool*full,uint64_t cookie,uint64_t bus,uint32_t client_id,uint64_t frame,uint64_t*generation);
extern void window_eink_present_abort(
	window_device*windowdev,uint64_t cookie,uint64_t generation
);
extern void window_eink_present_submitted(
	window_device*windowdev,uint64_t cookie,uint64_t generation,uint64_t frame
);
extern bool window_eink_commit_done(
	window_device*windowdev,struct window_event*event,
	uint64_t cookie,uint64_t generation,int status
);
extern void window_eink_cancel_client(window_device*windowdev,window_client*client);
extern int window_method_set_title(window_request*request);
extern int window_method_set_keyboard_focusable(window_request*request);
extern int window_method_set_gesture_exclusion(window_request*request);
extern int window_method_set_navigation(window_request*request);
extern int window_method_complete_back(window_request*request);
extern int window_method_keep_open(window_request*request);
extern uint64_t window_ui_now_ns(void);
extern bool window_role_authorized(uint32_t role,const task*caller);
extern int window_method_desktop_create(window_request*request);
extern int window_method_desktop_destroy(window_request*request);
extern int window_method_desktop_get(window_request*request);
extern int window_method_desktop_activate(window_request*request);
extern int window_method_set_desktop(window_request*request);
extern int window_method_blit2d_fill(window_request*request);
extern int window_method_blit2d_status(window_request*request);
extern int window_method_boot_logo(window_request*request);
extern int window_method_manager_claim(window_request*request);
extern int window_method_manager_release(window_request*request);
extern int window_method_manager_status(window_request*request);
extern int window_method_manager_gesture_regions(window_request*request);
extern int window_method_manager_resolve_gesture(window_request*request);
extern int window_method_manager_back(window_request*request);
extern int window_method_manager_window(window_request*request);
extern int window_method_manager_action(window_request*request);
extern int window_manager_input_action(window_request*request,const char*action,uint32_t id);
extern int window_method_manager_touchpad(window_request*request);
extern int window_method_manager_snapshot(window_request*request);
extern int window_method_manager_capture(window_request*request);
extern int window_method_validate_window(window_request*request);
extern int window_method_clipboard_set(window_request*request);
extern int window_method_clipboard_query(window_request*request);
extern int window_method_clipboard_read(window_request*request);
extern int window_method_accessibility_set(window_request*request);
extern int window_method_accessibility_claim(window_request*request);
extern int window_method_accessibility_release(window_request*request);
extern int window_method_accessibility_status(window_request*request);
extern int window_method_accessibility_window(window_request*request);
extern int window_method_accessibility_read(window_request*request);
extern int window_method_accessibility_action(window_request*request);
extern int window_method_ui_checkpoint(window_request*request);

/* ------------------------------------------------------------------ bus */
/* An output's methods and Events channel, made as it comes and destroyed before it goes. */
extern int window_bus_register(window_device*windowdev);
extern void window_bus_unregister(window_device*windowdev);
extern int window_bus_init(void);
extern void window_bus_outputs_changed(void);

/* --------------------------------------------------------------- manager */
extern int window_device_manager_snapshot_event(
	window_client*client,uint32_t type,struct window_event*event
);
extern void window_device_manager_emit(window_device*windowdev,struct window_event*event);
extern void window_device_publish_event(window_device*windowdev,uint32_t type);
extern void window_device_publish_event_data(window_device*windowdev,const struct window_event*event);
extern void window_device_manager_notify(window_client*client,uint32_t type);
extern void window_device_manager_scene_changed(window_device*windowdev);
extern void window_device_manager_first_frame(window_device*windowdev);
extern void window_device_manager_keyboards_changed(void);
extern void window_device_manager_input_capabilities_changed(void);
extern int window_client_resize(window_client*client,uint32_t width,uint32_t height,uint64_t cookie);

/* ---------------------------------------------------------- accessibility */
extern void window_device_accessibility_release_owner(window_client*client);
extern void window_device_accessibility_locked(window_device*windowdev);
extern void window_device_accessibility_destroy(window_client*client,bool notify);

/* -------------------------------------------------------------- clipboard */
#define WINDOW_CLIPBOARD_STORE_QUOTA (16U*1024U*1024U)
#define WINDOW_CLIPBOARD_METADATA_MAX 64U

typedef struct window_clipboard_state{
	uint64_t generation;
	size_t length;
	/* what a read copied */
	size_t copied;
	uint32_t format;
	uint32_t owner_window_id;
	int32_t owner_pid;
	bool owned;
}window_clipboard_state;

extern void window_clipboard_store_init(window_clipboard_store*store);
extern int window_clipboard_store_prepare(
	const void*source,size_t length,window_clipboard_store_stage*stage
);
extern int window_clipboard_store_begin(
	size_t length,window_clipboard_store_stage*stage
);
extern int window_clipboard_store_copy(
	window_clipboard_store_stage*stage,const void*source
);
extern void window_clipboard_store_commit(
	window_clipboard_store*store,window_clipboard_store_stage*stage,
	window_clipboard_store_stage*old
);
extern void window_clipboard_store_stage_discard(window_clipboard_store_stage*stage);
extern void window_clipboard_store_destroy(window_clipboard_store*store);
extern size_t window_clipboard_store_used(void);
extern size_t window_clipboard_store_metadata_used(void);
#ifdef CONFIG_SELFTEST
typedef void(*window_clipboard_store_test_barrier)(void*source,size_t length);
extern void window_clipboard_store_test_set_barrier(window_clipboard_store_test_barrier barrier);
extern void window_clipboard_store_test_fail_next_alloc(void);
#endif

extern int window_device_clipboard_query(window_device*windowdev,window_clipboard_state*state);
/*
 * Up to capacity bytes of the selection into text, the state with them, a
 * failure too: ENODATA with nothing selected, EAGAIN for another generation
 * than one not 0, ENOSPC for too little room unless truncate.
 */
extern int window_device_clipboard_read_text(
	window_device*windowdev,uint64_t generation,void*text,size_t capacity,bool truncate,
	window_clipboard_state*state
);
extern void window_device_clipboard_init(window_device*windowdev);
extern void window_device_clipboard_destroy(window_device*windowdev);
extern void window_device_clipboard_release_owner(window_client*client);
extern void window_device_clipboard_lock_begin(window_device*windowdev);
extern void window_device_clipboard_lock_end(window_device*windowdev);
extern int window_device_clipboard_set_text(window_client*client,const void*text,size_t length);

/* --------------------------------------------------------- outputs, input */
extern void window_device_seat_event(window_seat*seat,const window_seat_event*event,void*data);
extern void window_input_event_data(input_dev*device,const input_event_data*event,void*data);
extern int window_device_registry_reserve(unsigned*index);
extern void window_device_registry_release(unsigned index);
extern int window_device_registry_publish(window_device*windowdev);
extern void window_device_registry_disable(window_device*windowdev);
extern void window_device_registry_remove(window_device*windowdev);
extern window_device*window_device_find(device*display);
extern window_device*window_device_acquire_display(device*display);
extern window_device*window_device_acquire_display_any(device*display);
extern bool window_device_registry_is_registered(window_device*windowdev);
extern window_device*window_device_acquire_output(unsigned index);
extern window_device*window_device_acquire_first_output(void);
extern window_device*window_device_acquire_next_output(size_t*cursor);
extern bool window_device_identity_valid(window_device *windowdev);
extern window_device*window_device_acquire_adjacent_output(unsigned index,bool next);
extern void window_device_release_output(window_device*windowdev);
extern void window_device_revoke(window_device*windowdev);
extern int window_input_add_output(window_device*windowdev);
extern void window_input_retarget_outputs(void);
/* Show WINDOW_LOCK_* on the LEDs of every keyboard; may sleep, so never under a spinlock. */
extern void window_input_set_leds(uint32_t locks);
extern void window_input_remove_output(window_device*windowdev);
extern void window_input_focus_changed(window_device*windowdev,bool focused);
/*
 * A client binding of a direct source to the output {index, serial}:
 * ENODEV for an unknown input or index, ESTALE when the index names an
 * output with another serial, EINVAL for a source that is not direct.
 */
extern int window_input_bind_direct(input_dev*device,unsigned index,uint64_t serial);
/* Ends a client binding; ENOENT when there is none. */
extern int window_input_unbind_direct(input_dev*device);

/* What decides a direct source's target (docs/design/panel-input-binding.md 3.1). */
enum window_input_bind_kind{
	WINDOW_INPUT_BIND_NONE,
	WINDOW_INPUT_BIND_INVALID,
	WINDOW_INPUT_BIND_PANEL,
	WINDOW_INPUT_BIND_CLIENT,
};

/* Selftest hooks of the direct input routing. */
typedef void(*window_input_observer)(input_dev*device,unsigned output_index,uint64_t serial,
	const input_event_data*event,bool synthetic);
typedef struct window_input_binding_info{
	uint8_t kind;
	unsigned target_index;
	uint64_t target_serial;
	unsigned current_index;
	uint64_t current_serial;
	unsigned down;
	bool grabbed;
	uint64_t dropped_grab_edges;
}window_input_binding_info;
extern void window_input_test_set_observer(window_input_observer observer);
/* Called by the worker after each direct event it delivers, to act in the middle of a delivery. */
typedef void(*window_input_delivery_hook)(input_dev*device,const input_event_data*event);
extern void window_input_test_set_delivery_hook(window_input_delivery_hook hook);
/* Holds the worker, so resets and grab edges wait, until released. */
extern void window_input_test_hold(bool held);
/* No frame queued, no reset pending and the worker not delivering. */
extern bool window_input_test_idle(void);
extern int window_input_test_binding(input_dev*device,window_input_binding_info*info);
extern uint64_t window_input_test_publishes(void);

#endif
