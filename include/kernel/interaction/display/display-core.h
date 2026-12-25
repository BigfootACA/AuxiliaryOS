/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_INTERACTION_DISPLAY_CORE_H
#define _KERNEL_INTERACTION_DISPLAY_CORE_H

#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<limits.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/atomic.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/task/workqueue.h>
#include<kernel/core/driver.h>
#include<kernel/soc/dma.h>
#include<kernel/video/area.h>
#include<kernel/video/color.h>
#include<kernel/video/screen.h>

typedef struct boot_screen boot_screen;
#if \
	defined(HAVE_color_format)&&\
	defined(HAVE_size_t)&&\
	defined(HAVE_uint32_t)&&\
	defined(HAVE_uintn_t)
struct boot_screen{
	uintn_t phys_base;
	size_t phys_len;
	color_format format;
	uint32_t width;
	uint32_t height;
	size_t stride;
};
#endif

typedef struct display_mode display_mode;
typedef struct display_safe_area display_safe_area;
typedef struct display_layer display_layer;
typedef struct display_layer_state display_layer_state;
typedef struct display_layer_info display_layer_info;
typedef struct display_layer_geometry display_layer_geometry;
typedef struct display_layer_view display_layer_view;
typedef struct display_layer_visibility display_layer_visibility;
typedef struct display_device display_device;
enum display_sink_type{
	DISPLAY_SINK_UNSPECIFIED,
	DISPLAY_SINK_EXTERNAL,
	DISPLAY_SINK_TELEVISION,
};
struct display_endpoint;
struct display_refresh_modes;
struct display_frame_clock;
struct display_present_queue;
struct display_frame_state;
struct gfx_bo;
struct gfx2d_queue;
struct display_present;
typedef struct display_ops display_ops;
struct display_handoff_ops;
typedef struct display_driver display_driver;
typedef struct display_client display_client;
struct display_client_pending;
typedef struct backlight_device backlight_device;
typedef struct display_commit display_commit;
struct display_commit{
	uint64_t cookie;
	uint64_t generation;
	bool valid,deferred;
};
typedef void(*display_layer_storage_changed_fn)(
	display_layer*layer,const void*owner
);

#define DISPLAY_LAYER_ID_AUTO UINT32_MAX

#if \
	defined(HAVE_color_format)&&\
	defined(HAVE_size_t)&&\
	defined(HAVE_uint32_t)
#define DISPLAY_MODE_PREFERRED BIT(0)
struct display_mode{
	uint32_t id;
	uint32_t refresh_millihz;
	size_t width;
	size_t height;
	size_t stride;
	size_t buffer_length;
	color_format format;
	uint32_t flags;
};
#define HAVE_display_mode
#endif

#if defined(HAVE_uint32_t)
/* Source is a crop in the layer buffer; destination keeps its layer origin. */
struct display_layer_geometry{
	uint32_t source_x,source_y;
	uint32_t source_width,source_height;
	uint32_t destination_width,destination_height;
};
#define HAVE_display_layer_geometry
#endif
#define DISPLAY_SAFE_AREA_CUTOUT_MAX 4U
#define DISPLAY_SAFE_AREA_CORNER_COUNT 4U

enum display_clip_kind{
	DISPLAY_CLIP_UNKNOWN=0,
	DISPLAY_CLIP_RECT=1,
	DISPLAY_CLIP_CIRCLE=2,
};

struct display_clip{
	enum display_clip_kind kind;
	/* RECT uses x/y/width/height; CIRCLE uses cx/cy/radius. */
	uint32_t x;
	uint32_t y;
	uint32_t width;
	uint32_t height;
	uint32_t cx;
	uint32_t cy;
	uint32_t radius;
};

/* A non-display rectangle in the panel's native pixel coordinates. */
typedef struct display_cutout{
	uint32_t x;
	uint32_t y;
	uint32_t width;
	uint32_t height;
}display_cutout;

struct display_safe_area{
	struct display_clip clip;
	/* Set when optional geometry was malformed or cannot be trusted. */
	bool invalid;
	uint32_t cutout_count;
	struct display_cutout cutouts[DISPLAY_SAFE_AREA_CUTOUT_MAX];
	/* Top-left, top-right, bottom-right and bottom-left radii in pixels. */
	uint32_t corner_radius[DISPLAY_SAFE_AREA_CORNER_COUNT];
};

/* A complete output geometry read, including dimensions as input sees them. */
typedef struct display_geometry_snapshot{
	display_mode mode;
	screen_info scanout;
	display_safe_area safe_area;
	size_t logical_width,logical_height;
	uint32_t rotation,width_mm,height_mm;
}display_geometry_snapshot;

#if \
	defined(HAVE_bool)&&\
	defined(HAVE_int32_t)&&\
	defined(HAVE_int64_t)&&\
	defined(HAVE_uint8_t)&&\
	defined(HAVE_display_layer_geometry)
struct display_layer_state{
	int64_t x;
	int64_t y;
	int32_t z;
	uint8_t opacity;
	bool visible;
	bool opaque;
	bool overlay;
	/*
	 * Radius of the layer's rounded bottom corners. The layer stays opaque:
	 * the compositor keeps its copy and culling fast paths for everything
	 * above the corner strip and blends only those last rows, so rounding a
	 * window costs a few hundred pixels rather than the whole frame.
	 */
	uint32_t corner_radius;
	/* Every pixel of the buffer is solid_argb, straight alpha: the GPU need not read it. */
	bool solid;
	uint32_t solid_argb;
	display_layer_geometry geometry;
};
#define HAVE_display_layer_state
#endif

#if \
	defined(HAVE_display_layer_state)&&\
	defined(HAVE_display_layer_geometry)&&\
	defined(HAVE_color_format)&&\
	defined(HAVE_size_t)&&\
	defined(HAVE_uint32_t)&&\
	defined(HAVE_uint64_t)
struct display_layer_info{
	uint32_t id;
	display_layer_state state;
	size_t buffer_size;
	size_t width;
	size_t height;
	size_t stride;
	color_format format;
	display_layer_geometry geometry;
	uint64_t generation;
	uint64_t frame;
};
struct display_layer_view{
	display_layer_info info;
	const void*buffer;
	struct gfx_bo*bo;
};
struct display_layer_visibility{
	display_layer*layer;
	bool visible;
};
#define HAVE_display_layer_info
#define HAVE_display_layer_view
#define HAVE_display_layer_visibility
#endif

#if \
	defined(HAVE_device)&&\
	defined(HAVE_display_mode)&&\
	defined(HAVE_display_layer_view)&&\
	defined(HAVE_area)
struct display_ops{
	int(*set_mode)(device*dev,const display_mode*mode);
	int(*compose)(
		device*dev,const display_layer_view*layers,
		size_t layer_count,const area*dirty
	);
	int(*flush)(device*dev,const area*dirty);
	int(*get_refresh_modes)(device*dev,struct display_refresh_modes*modes);
	/* Validate without retaining the source or changing hardware. */
	int(*present_check)(device*dev,const struct gfx_bo*bo);
	/* Set retained once a submission may have reached scanout; failed retained submissions stay owned until stop. */
	int(*present)(device*dev,struct gfx_bo*bo,const area*dirty,
		struct display_frame_state*state,bool*retained);
	/* Success guarantees all source reads stopped, including failed commits. */
	int(*present_stop)(device*dev);
	const struct display_handoff_ops*handoff;
};
#define HAVE_display_ops
#endif

#if defined(HAVE_driver)&&defined(HAVE_display_ops)
struct display_driver{
	driver driver;
	const display_ops*ops;
};
#define HAVE_display_driver
#endif

#if defined(HAVE_device)&&defined(HAVE_bool)
#define DISPLAY_NOTIFY_COMMIT_DONE          0x1U
#define DISPLAY_NOTIFY_FIRMWARE_RETIRED     0x2U
#define DISPLAY_NOTIFY_ENDPOINT_REVOKED     0x4U
#define DISPLAY_NOTIFY_MODE_CHANGED         0x8U
/* The logical size or rotation changed: clients lay the output out again. */
#define DISPLAY_NOTIFY_GEOMETRY_CHANGED     0x10U
#define DISPLAY_NOTIFY_READY                0x20U
/* A layer has its first frame, which a display_layer_info read from now on counts. */
#define DISPLAY_NOTIFY_FIRST_FRAME          0x40U
struct display_client{
	int(*added)(device*dev);
	int(*removed)(device*dev);
	/* Firmware handoff retirement, ready output, or revocation/mode change. */
	void(*notify)(device*dev,uint32_t event);
	void(*commit_done)(device*dev,uint64_t cookie,uint64_t generation,int status);
	display_client*next;
	display_client*previous;
	struct display_client_pending*pending;
	bool registered;
	unsigned active;
};
#define HAVE_display_client
#endif

#if defined(HAVE_screen)&&defined(HAVE_device)&&defined(HAVE_display_mode)
struct display_device{
	screen screen;
	int(*panel_brightness)(display_device*display,unsigned*level,unsigned*maximum,bool write);
	int(*panel_power)(display_device*display,bool on);
	struct display_endpoint*endpoint;
	struct display_frame_clock*frame_clock;
	struct display_present_queue*present_queue;
	/* Three retained scanout buffers used by the native fenced compositor. */
#define DISPLAY_FENCED_SLOTS 3U
	struct gfx2d_queue*fenced_gfx_queue;
	struct gfx_bo*fenced_bo[DISPLAY_FENCED_SLOTS];
	struct display_present*fenced_present[DISPLAY_FENCED_SLOTS];
	void*fenced_snapshot_hold[DISPLAY_FENCED_SLOTS];
	area fenced_dirty[DISPLAY_FENCED_SLOTS];
	bool fenced_dirty_valid[DISPLAY_FENCED_SLOTS];
	unsigned fenced_slot;
	uint64_t fenced_generation;
	size_t fenced_width,fenced_height,fenced_stride;
	color_format fenced_format;
	spinlock layer_lock;
	spinlock commit_lock;
	mutex overlay_lock;
	atomic_t screen_references;
	atomic_t references;
	device*dev;
	/* The device clients allocate scanout memory with; NULL: dev. */
	device*dma_dev;
	const display_mode*modes;
	display_layer*layers;
	size_t mode_count;
	size_t current_mode;
	size_t layer_count;
	uint64_t next_layer_sequence;
	uint32_t next_layer_id;
	/* The DT node of the output's panel, so devices on it (a touchscreen) find it. */
	of_node panel;
	/*
	 * The plane mirrors the scanout onto the panel: the scanout pixel shown at
	 * panel point (x, y) is (W-1-x, y) or (x, H-1-y), W and H the scanout size.
	 */
	bool mirror_x;
	bool mirror_y;
	/* Physical size of the output in millimetres, 0 when unknown. */
	uint32_t width_mm;
	uint32_t height_mm;
	enum display_sink_type sink_type;
	struct display_safe_area safe_area;
	/* Clockwise degrees (0, 90, 180, 270) that composed layers turn onto the scanout. */
	uint16_t rotation;
	/* The rotation the output's description asks for. */
	uint16_t rotation_default;
	/* A system setting replacing it: degrees + 1, 0 when unset. */
	uint16_t rotation_setting;
	/*
	 * Rotation and scanout size packed into one word, written under screen.lock,
	 * so a reader holding no lock still sees a turn and a size that belong together.
	 */
	uint64_t geometry;
	bool registered;
	bool unregistering;
	struct display_client_pending*clients_pending;
	work_struct client_work;
	/* a frame whose drawing failed is drawn again, whether or not anything else changes */
	work_struct fenced_redraw_work;
	/* owed: not drawn yet, the screen being busy; stopped: the display goes away */
	bool fenced_redraw_owed,fenced_redraw_stopped;
	uint64_t client_retry_generation;
	bool client_work_stopping;
	bool layers_managed;
	/* Written by display_compose_hold_locked() and display_compose_drop_locked(), layer_lock held. */
	bool composing;
	/* Counts what may let a refused compose go through; waiters sleep on compose_wait for it to change. */
	uint64_t compose_events;
	wait_queue compose_wait;
	bool overlay_refreshing;
	/* A console owner such as a full-screen capture keeps every console writer off the output. */
	const void*console_owner;
	/* Overlays such as the cursor stay off: the primary screen's owner draws the whole picture for now. */
	bool overlays_held;
	display_commit commit;
	/* Logical picture of a rotated output, allocated while it is rotated. */
	struct display_rotated*rotated;
	/*
	 * Set by the core before it calls the driver's flush: the frame being
	 * flushed was composed into screen's buffer, not by the driver's compose,
	 * so the driver must scan that buffer out. A rotated output always is.
	 */
	bool scanout_frame;
	/* Exclusive scanout claimant, protected by screen.lock. */
	const void*scanout_owner;
	char scanout_name[64];
	char connector_key[192];
	unsigned endpoint_role;
	unsigned endpoint_scanout;
};
#define HAVE_display_device

extern display_device*display_from_device(device*dev);
/* Keep a display object alive while an unregister is in progress. */
extern bool display_device_get(display_device*display);
extern void display_device_put(display_device*display);
extern int display_mode_required_size(const display_mode*mode,size_t*required);
extern int display_device_init(
	display_device*display,device*dev,void*buffer,size_t buffer_length,
	const display_mode*modes,size_t mode_count,size_t current_mode
);
extern int display_device_init_private(
	display_device*display,device*dev,void*buffer,size_t buffer_length,
	const display_mode*modes,size_t mode_count,size_t current_mode
);
extern int display_device_unregister(display_device*display);
/*
 * Record the physical size, 0 marking an unknown dimension. Set it before
 * display_device_init(), which keeps it and publishes the device with it.
 */
extern void display_device_set_physical_size(display_device*display,uint32_t width_mm,uint32_t height_mm);
/*
 * Turn the composed layer picture clockwise by 0, 90, 180 or 270 degrees onto
 * the scanout. Layers, their damage and input use the logical size, which
 * swaps width and height for 90 and 270. Set it before display_device_init(),
 * which keeps it, or later to change it.
 */
extern int display_device_set_rotation(display_device*display,uint32_t degrees);
/* A system setting's rotation for the output, used instead of its description's until cleared. */
extern int display_set_rotation_override(device*dev,bool enabled,uint32_t degrees);
extern int display_get_rotation(device*dev,uint32_t*degrees);
/* The DT node of the output's panel; ENOENT when the driver did not name one. */
extern int display_get_panel(device*dev,of_node*panel);
/* How the plane mirrors the scanout onto the panel (see display_device). */
extern int display_get_scanout_mirror(device*dev,bool*mirror_x,bool*mirror_y);
/* The output's own generation, which each new mode or rotation advances. */
extern int display_get_generation(device*dev,uint64_t*generation);
/* Width and height of the output as layers and input see them. */
extern int display_get_logical_size(device*dev,size_t*width,size_t*height);
/* Capture mode, scanout, logical size, safe area, rotation and generation together. */
extern int display_get_geometry_snapshot(device*dev,display_geometry_snapshot*snapshot);
/* Map an area of the logical picture to the scanout; false when it misses the output. */
extern bool display_area_to_scanout(const display_device*display,const area*logical,area*scanout);
/* Selftests only: called inside display_area_to_scanout() once it has read the geometry. */
extern void display_area_set_test_hook(void(*hook)(const display_device*display,void*priv),void*priv);
/* Physical size in millimetres; ENODATA when the output does not report it. */
extern int display_get_physical_size(device*dev,uint32_t*width_mm,uint32_t*height_mm);
/* Panel geometry the shell keeps content clear of; zero when the sink has
 * no cutout or rounded corner. */
extern void display_device_set_safe_area(display_device*display,const display_safe_area*area);
extern int display_get_safe_area(device*dev,display_safe_area*area);
/* Capture the active mode, screen generation and safe area under one lock. */
extern int display_get_output_snapshot(
	device*dev,display_safe_area*area,display_mode*mode,screen_info*info,
	uint32_t*width_mm,uint32_t*height_mm
);
extern int display_get_safe_area_snapshot(
	device*dev,display_safe_area*area,uint32_t*width,uint32_t*height
);
extern void display_safe_area_clear(display_safe_area*area);
extern void display_safe_area_invalidate(display_safe_area*area);
extern bool display_safe_area_empty(const display_safe_area*area);
/* Parse the generic panel-node cutouts and rounded-corners properties. */
extern int display_safe_area_parse(of_node*node,display_safe_area*area);
/* Validate geometry against the active native mode and clear invalid geometry. */
extern int display_safe_area_validate(
	display_safe_area*area,uint32_t width,uint32_t height
);
/* True when a native output pixel is in the panel's visible mask. */
extern bool display_safe_area_pixel_allowed(
	const display_safe_area*area,uint32_t width,uint32_t height,
	uint32_t x,uint32_t y
);
/* Clear pixels outside the panel mask after composition. */
extern int display_safe_area_mask(
	const display_safe_area*area,screen*output,const struct area*dirty
);
extern int display_safe_area_mask_snapshot(
	const display_safe_area*area,screen*output,const struct area*dirty,
	uint32_t width,uint32_t height
);
/* Largest safe axis-aligned allocation rectangle for ordinary surfaces. */
extern int display_safe_area_content_rect(
	const display_safe_area*area,uint32_t width,uint32_t height,struct area*rect
);
/* Pixel density of the current mode along each axis, rounded to whole dots per inch. */
extern int display_get_dpi(device*dev,uint32_t*dpi_x,uint32_t*dpi_y);
/* Remove firmware framebuffers before a native driver takes over the scanout hardware. */
extern int display_remove_firmware_framebuffers(device*native);
/*
 * Release the boot clock protection of firmware display consumers before a
 * cold takeover reprograms the shared display clocks. The framebuffers stay
 * registered until the native output completes a frame or fails.
 */
extern void display_firmware_framebuffers_release_boot_handoff(void);
/* True once a native driver has retired the firmware framebuffers; none may probe again. */
extern bool display_firmware_framebuffers_retired(void);
#ifdef CONFIG_FULL_SELFTEST
extern void display_firmware_framebuffers_test_reset(void);
#endif
/* Acquire the current logical output screen. Call display_put_screen() when done. */
extern screen*display_get_screen(device*dev);
extern void display_put_screen(screen*scr);
/* True while no visible application layer covers the kernel console. */
extern bool display_console_available(device*dev);
/* Take the console output exclusively; fails with EBUSY while another owner holds it. */
extern int display_console_claim(device*dev,const void*owner);
/* Give the console output back; the owner token must match the claim. */
extern int display_console_release(device*dev,const void*owner);
/* The current claim owner, or NULL when the console output is unclaimed. */
extern const void*display_console_claim_owner(device*dev);
extern size_t display_mode_count(device*dev);
extern int display_mode_get(device*dev,size_t index,display_mode*mode);
extern int display_mode_current(device*dev,size_t*index,display_mode*mode);
extern int display_mode_set(device*dev,size_t index);
extern int display_refresh(device*dev);
/* Requests a refresh that may return EAGAIN instead of waiting for a frame. */
extern int display_try_refresh(device*dev);
extern bool display_flush_is_nonblocking(device*dev);
extern int display_refresh_area(device*dev,const area*dirty);
/* Keep overlays such as the cursor off the screen while a boot splash draws it, then show them from the next present. */
extern int display_hold_overlays(device *dev, bool held);
/* Compose every visible layer, overlays included, into a buffer of the output's current size; ESTALE if it changed. */
extern int display_capture(
	device*dev,void*buffer,size_t buffer_size,
	size_t width,size_t height,size_t stride,color_format format
);
extern bool display_has_hardware_layers(device*dev);
extern device*display_dma_device(device*dev);
/* One backend draws and reads live scanout pixels at a time. */
extern int display_scanout_claim(device*dev,const void*owner,const char*name);
extern void display_scanout_release(device*dev,const void*owner);
extern int display_scanout_get(device*dev,const void**owner,char*name,size_t size);
extern int display_layer_create(
	device*dev,display_layer**layer,uint32_t id,void*buffer,
	size_t buffer_length,size_t width,size_t height,size_t stride,
	color_format format
);
extern int display_layer_create_with_state(
	device*dev,display_layer**layer,uint32_t id,void*buffer,
	size_t buffer_length,size_t width,size_t height,size_t stride,
	color_format format,const display_layer_state*state
);
extern int display_layer_create_bo(device*dev,display_layer**layer,uint32_t id,
	struct gfx_bo*bo,const display_layer_state*state);
/*
 * Declares every pixel of the layer's buffer to be argb, NULL takes that back. generation is one the caller read of
 * the layer: ESTALE if its buffer was replaced since. A new buffer ends the declaration, and who writes into the
 * buffer has to end it first.
 */
extern int display_layer_set_solid(display_layer*layer,uint64_t generation,const uint32_t*argb);
extern void display_layer_end_solid(display_layer*layer);
extern int display_layer_set_bo(display_layer*layer,struct gfx_bo*bo);
extern int display_layer_swap_bo(display_layer*layer,struct gfx_bo*bo,const area*dirty);
extern int display_layer_create_owned_with_state(
	device*dev,display_layer**layer,uint32_t id,void*buffer,
	size_t buffer_length,size_t width,size_t height,size_t stride,
	color_format format,const display_layer_state*state,const void*owner
);
extern int display_layer_create_owned_primary(
	device*dev,display_layer**layer,uint32_t id,void*fallback,
	size_t fallback_length,size_t width,size_t height,size_t stride,
	color_format format,const display_layer_state*state,const void*owner,
	display_layer_storage_changed_fn storage_changed
);
extern int display_layer_destroy(display_layer*layer);
extern int display_layer_destroy_owned(display_layer*layer,const void*owner);
extern size_t display_layer_count(device*dev);
/*
 * A compose answered EBUSY waits for the output instead of polling it: read
 * the epoch before trying, and wait for it to move. It moves whenever
 * changing, flushing or composing ends (the only way they end), and on every
 * hardware event the driver signals: a frame pulse, a frame done, a present
 * retiring. That last one is how a refusal by the driver itself, with no
 * flag of ours held, is retried when the hardware is done.
 * Returns 0 once it moved, ETIMEDOUT when timeout_ms passed first.
 */
extern uint64_t display_compose_epoch(display_device*display);
extern int display_compose_wait(display_device*display,uint64_t epoch,unsigned timeout_ms);
extern void display_compose_event(display_device*display);
/* For who stops waiting for a busy output: all of it is drawn again once it has room, however long that takes. */
extern void display_redraw_later(display_device*display);
/*
 * Callers of a refused attempt that began at epoch: the attempt's own flags
 * move the epoch as well, so an unmoved epoch sleeps until something does,
 * and a moved one looks again once at once, then sleeps for at most a frame.
 * Returns when the caller should try again; looked counts the quick looks.
 */
extern void display_compose_wait_refused(display_device*display,uint64_t epoch,unsigned*looked,unsigned timeout_ms);
extern unsigned display_compose_retry_ms;
extern void display_compose_hold_locked(display_device*display);
extern void display_compose_drop_locked(display_device*display);
/* Installed on the output's screen and on every layer's: ends of changing or flushing are events. */
extern void display_output_idle(screen*scr);
extern void display_layer_idle(screen*scr);
/* Acquire a layer screen reference. Release it with display_put_screen(). */
extern screen*display_layer_get_screen(display_layer*layer);
extern screen*display_layer_get_owned_screen(
	display_layer*layer,const void*owner
);
extern int display_layer_get_info(display_layer*layer,display_layer_info*info);
extern int display_layer_geometry_normalize(
	display_layer_geometry*geometry,size_t width,size_t height
);
extern bool display_layer_geometry_is_identity(const display_layer_info*info);
extern bool display_layer_map_area(
	const display_device*display,const display_layer*layer,
	const area*source,area*dest
);
/* As display_layer_map_area(), then mapped to scanout coordinates for output damage. */
extern bool display_layer_map_scanout(
	const display_device*display,const display_layer*layer,
	const area*source,area*dest
);
extern int display_layer_set_state(
	display_layer*layer,const display_layer_state*state
);
extern int display_layer_set_position(display_layer*layer,int64_t x,int64_t y);
extern int display_layer_set_owned_position(
	display_layer*layer,int64_t x,int64_t y,const void*owner
);
extern int display_layers_set_visibility(
	const display_layer_visibility*updates,size_t count
);
extern int display_layers_set_owned_visibility(const display_layer_visibility*updates,size_t count,const void*owner);
extern int display_layer_set_owned_state(
	display_layer*layer,const display_layer_state*state,const void*owner
);
extern int display_layer_set_surface(
	display_layer*layer,void*buffer,size_t buffer_length,
	size_t width,size_t height,size_t stride,color_format format,bool preserve
);
extern int display_layer_set_owned_surface(
	display_layer*layer,void*buffer,size_t buffer_length,
	size_t width,size_t height,size_t stride,color_format format,bool preserve,
	const void*owner
);
extern int display_layer_refresh(display_layer*layer);
extern int display_layer_refresh_owned(display_layer*layer,const void*owner);
extern int display_layer_refresh_area(display_layer*layer,const area*dirty);
extern int display_layer_refresh_owned_area(
	display_layer*layer,const area*dirty,const void*owner
);
#if defined(HAVE_display_client)
extern int display_client_register(display_client*client);
/* EBUSY while added() or removed() is running on this client. */
extern int display_client_unregister(display_client*client);
extern void display_notify(device*dev,uint32_t event);
/* A window Present reserves one provider completion token on this output. */
extern int display_commit_begin(device*dev,uint64_t cookie,uint64_t generation);
extern bool display_commit_defer(device*dev);
extern bool display_commit_snapshot(device*dev,display_commit*commit);
extern bool display_commit_is_deferred(device*dev);
extern bool display_commit_take(device*dev,display_commit*commit);
extern bool display_commit_cancel(device*dev,uint64_t cookie,uint64_t generation);
extern void display_commit_complete(
	device*dev,const display_commit*commit,int status
);
#endif
extern int display_software_compose(
	screen*output,const display_layer_view*layers,
	size_t layer_count,const area*dirty
);
extern int display_software_blend(
	screen*output,const display_layer_view*layer,const area*dirty
);
extern int display_overlay_paint(display_layer*layer);
extern int display_overlay_move(display_layer*layer,int64_t x,int64_t y);
#endif

#endif
