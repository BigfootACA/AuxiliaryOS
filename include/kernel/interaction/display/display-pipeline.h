/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_INTERACTION_DISPLAY_PIPELINE_H
#define _KERNEL_INTERACTION_DISPLAY_PIPELINE_H

#include<kernel/interaction/display/display-core.h>
#include<kernel/core/atomic.h>

#define DISPLAY_PIPELINE_LEGACY_ROUTE_BITS 32U
#define DISPLAY_PIPELINE_MAX_PLANES 8
#define DISPLAY_RATE_DEFAULT_TIMEOUT_NS 100000000ULL

#define DISPLAY_TIMING_PHSYNC BIT(0)
#define DISPLAY_TIMING_NHSYNC BIT(1)
#define DISPLAY_TIMING_PVSYNC BIT(2)
#define DISPLAY_TIMING_NVSYNC BIT(3)
#define DISPLAY_TIMING_INTERLACE BIT(4)
#define DISPLAY_TIMING_PREFERRED BIT(5)

typedef struct display_pipeline display_pipeline;
typedef struct display_timing display_timing;
typedef struct display_plane display_plane;
typedef struct display_crtc display_crtc;
typedef struct display_encoder display_encoder;
typedef struct display_connector display_connector;
typedef struct display_bridge display_bridge;
typedef struct display_output display_output;
typedef struct display_pipeline_route display_pipeline_route;
typedef struct display_plane_ops display_plane_ops;
typedef struct display_crtc_ops display_crtc_ops;
typedef struct display_crtc_handoff_ops display_crtc_handoff_ops;
struct display_handoff_frame;
struct mm_pinned_region;
typedef struct display_encoder_ops display_encoder_ops;
typedef struct display_connector_ops display_connector_ops;
typedef struct display_bridge_ops display_bridge_ops;
typedef struct display_output_info display_output_info;
typedef enum display_rate_safe_boundary display_rate_safe_boundary;
typedef struct display_rate_transaction display_rate_transaction;
typedef struct display_rate_ops display_rate_ops;
typedef enum display_rate_transaction_state display_rate_transaction_state;

typedef enum display_connector_type{
	DISPLAY_CONNECTOR_UNKNOWN,
	DISPLAY_CONNECTOR_VGA,
	DISPLAY_CONNECTOR_DVII,
	DISPLAY_CONNECTOR_DVID,
	DISPLAY_CONNECTOR_HDMIA,
	DISPLAY_CONNECTOR_HDMIB,
	DISPLAY_CONNECTOR_DISPLAYPORT,
	DISPLAY_CONNECTOR_EDP,
	DISPLAY_CONNECTOR_DSI,
}display_connector_type;

typedef enum display_connector_status{
	DISPLAY_CONNECTOR_STATUS_UNKNOWN,
	DISPLAY_CONNECTOR_STATUS_CONNECTED,
	DISPLAY_CONNECTOR_STATUS_DISCONNECTED,
}display_connector_status;

typedef enum display_encoder_type{
	DISPLAY_ENCODER_NONE,
	DISPLAY_ENCODER_DAC,
	DISPLAY_ENCODER_TMDS,
	DISPLAY_ENCODER_DSI,
	DISPLAY_ENCODER_DP,
}display_encoder_type;

typedef enum display_plane_type{
	DISPLAY_PLANE_PRIMARY,
	DISPLAY_PLANE_OVERLAY,
	DISPLAY_PLANE_CURSOR,
}display_plane_type;

struct display_timing{
	uint32_t id;
	uint32_t clock_khz;
	uint32_t hdisplay;
	uint32_t hsync_start;
	uint32_t hsync_end;
	uint32_t htotal;
	uint32_t vdisplay;
	uint32_t vsync_start;
	uint32_t vsync_end;
	uint32_t vtotal;
	uint32_t flags;
};

struct display_plane_ops{
	int(*check)(
		display_plane*plane,display_crtc*crtc,
		const display_timing*timing,const display_layer_view*layers,
		size_t layer_count
	);
	int(*commit)(
		display_plane*plane,display_crtc*crtc,
		const display_timing*timing,const display_layer_view*layers,
		size_t layer_count
	);
	void(*disable)(display_plane*plane,display_crtc*crtc);
	/* Success confirms that hardware no longer references the plane buffers. */
	int (*disable_checked)(display_plane *plane, display_crtc *crtc);
	/* commit synchronizes every scanout address that it programs. */
	bool syncs_scanout;
	/* The device that scans this plane's buffers out; NULL: the output's. */
	device*(*dma_device)(display_plane*plane);
};

struct display_crtc_ops{
	int(*mode_valid)(display_crtc*crtc,const display_timing*timing);
	int(*atomic_enable)(display_crtc*crtc,const display_timing*timing);
	void(*atomic_disable)(display_crtc*crtc);
	/* Failure leaves ownership with the caller so stop can be retried. */
	int (*atomic_disable_checked)(display_crtc *crtc);
	int(*atomic_flush)(display_crtc*crtc);
	int(*atomic_wait)(display_crtc*crtc);
	/* Optional native scanout of a retained framebuffer at machine handoff. */
	const display_crtc_handoff_ops*handoff;
};

/* Mirrors display_handoff_ops for the CRTC that drives an output. */
struct display_crtc_handoff_ops{
	bool(*supported)(display_crtc*crtc,const display_timing*timing);
	int(*prepare)(
		display_crtc*crtc,const display_timing*timing,
		const struct display_handoff_frame*frame,void**prepared
	);
	int(*drain)(display_crtc*crtc,void*prepared);
	int(*rollback)(display_crtc*crtc,void*prepared);
	void(*release)(display_crtc*crtc,void*prepared);
	int(*commit)(display_crtc*crtc,void*prepared);
	/* Optional, as display_handoff_ops reserve and unreserve. */
	int(*reserve)(display_crtc*crtc,struct mm_pinned_region*memory);
	int(*unreserve)(display_crtc*crtc,struct mm_pinned_region*memory);
};

struct display_encoder_ops{
	int(*mode_valid)(display_encoder*encoder,const display_timing*timing);
	int(*atomic_enable)(display_encoder*encoder,const display_timing*timing);
	void(*atomic_disable)(display_encoder*encoder);
};

struct display_connector_ops{
	display_connector_status(*detect)(display_connector*connector);
	int(*get_modes)(
		display_connector*connector,display_timing*timings,size_t capacity
	);
	int(*mode_valid)(display_connector*connector,const display_timing*timing);
	int(*get_refresh_modes)(display_connector*connector,struct display_refresh_modes*modes);
};

struct display_bridge_ops{
	int(*attach)(display_bridge*bridge,display_encoder*encoder);
	int(*mode_valid)(display_bridge*bridge,const display_timing*timing);
	int(*atomic_pre_enable)(
		display_bridge*bridge,const display_timing*timing
	);
	int(*atomic_enable)(display_bridge*bridge,const display_timing*timing);
	int(*atomic_post_flush)(display_bridge*bridge);
	int(*panel_brightness)(display_bridge*bridge,unsigned*level,unsigned*maximum,bool write);
	int(*panel_power)(display_bridge*bridge,bool on);
	void(*atomic_disable)(display_bridge*bridge);
	void(*atomic_post_disable)(display_bridge*bridge);
};

struct display_plane{
	display_pipeline*pipeline;
	device*dev;
	const char*name;
	const display_plane_ops*ops;
	display_plane_type type;
	/* Legacy routes for the first 32 CRTCs; new code uses display_pipeline_route_add(). */
	uint32_t possible_crtcs;
	unsigned max_layers;
	void*private;
};

struct display_crtc{
	display_pipeline*pipeline;
	device*dev;
	const char*name;
	const display_crtc_ops*ops;
	display_plane*primary;
	/* Legacy routes for the first 32 encoders; new code uses display_pipeline_route_add(). */
	uint32_t possible_encoders;
	unsigned index;
	unsigned channel;
	uint64_t vblank_count;
	bool enabled;
	void*private;
};

struct display_encoder{
	display_pipeline*pipeline;
	device*dev;
	const char*name;
	const display_encoder_ops*ops;
	display_encoder_type type;
	/* Legacy routes for the first 32 CRTCs; new code uses display_pipeline_route_add(). */
	uint32_t possible_crtcs;
	unsigned index;
	bool enabled;
	void*private;
};

struct display_connector{
	display_pipeline*pipeline;
	device*dev;
	const char*name;
	const display_connector_ops*ops;
	display_connector_type type;
	display_connector_status status;
	bool tv_sink;
	bool require_modes;
	display_encoder*encoder;
	display_bridge*bridge;
	unsigned index;
	/* Physical size of the attached sink in millimetres, 0 when unknown. */
	uint32_t width_mm;
	uint32_t height_mm;
	display_safe_area safe_area;
	/* Clockwise rotation of the sink's picture, from its panel description. */
	uint32_t rotation;
	/* The DT node of the panel the sink is, when known; panel.fdt is NULL otherwise. */
	of_node panel;
	/* The plane mirrors the scanout onto the panel, horizontally and vertically. */
	bool mirror_x;
	bool mirror_y;
	void*private;
};

enum display_rate_transaction_state{
	DISPLAY_RATE_TRANSACTION_EMPTY,
	DISPLAY_RATE_TRANSACTION_PREPARED,
	DISPLAY_RATE_TRANSACTION_NO_CHANGE,
	DISPLAY_RATE_TRANSACTION_COMMITTED,
	DISPLAY_RATE_TRANSACTION_FAILED,
	DISPLAY_RATE_TRANSACTION_ABORTED,
};

enum display_rate_safe_boundary{
	DISPLAY_RATE_BOUNDARY_TE,
	DISPLAY_RATE_BOUNDARY_VBLANK,
};

struct display_rate_transaction{
	display_output*output;
	uint64_t generation;
	uint64_t rate_id;
	uint64_t owner_bus,owner_epoch;
	uint32_t previous_rate_millihz,target_rate_millihz;
	display_rate_safe_boundary boundary;
	int error,rollback_error;
	void*private;
	uint64_t deadline_ns,timeout_ns;
	display_rate_transaction_state state;
	bool prepared,committed,rolled_back,no_change,rollback_attempted;
	/* A live transaction pins the output against unregister/deinit. */
	bool held_reference,released,started;
	/* Set while an owned backend operation is completing outside the lock. */
	void *owner;
	volatile bool *cancel_requested;
	bool operation_pending,discarded;
};

struct display_rate_ops{
	/* Check capabilities without changing clocks, links or panel state. */
	int(*check)(display_output*output,uint32_t current_rate_millihz,
		uint32_t target_rate_millihz);
	/* Prepare resources while the output commit lock is held. */
	int(*prepare)(display_output*output,display_rate_transaction*transaction);
	/* Start a non-blocking latch operation at transaction->boundary. */
	int(*commit_at_boundary)(display_output*output,
		display_rate_transaction*transaction);
	/* Wait until deadline_ns; this callback must return by that deadline. */
	int(*wait)(display_output*output,display_rate_transaction*transaction,
		uint64_t deadline_ns);
	/* Cancel a started latch operation before rollback; it is bounded too. */
	int(*cancel)(display_output*output,display_rate_transaction*transaction,
		uint64_t deadline_ns);
	/* Restore the previous rate before deadline_ns after a failed transaction. */
	int(*rollback)(display_output*output,display_rate_transaction*transaction,
		uint64_t deadline_ns);
	/* Release resources that never started a latch. */
	void(*discard)(display_output*output,display_rate_transaction*transaction);
	void(*release)(display_output*output,display_rate_transaction*transaction);
	/* Optional selftest barriers; hardware backends leave these NULL. */
	void(*collect_window)(display_output*output,
		display_rate_transaction*transaction);
	void(*abort_window)(display_output*output,
		display_rate_transaction*transaction);
	void(*request_ready)(display_output*output,
		display_rate_transaction*transaction);
	void(*notify_window)(display_output*output);
};

struct display_bridge{
	display_pipeline*pipeline;
	device*dev;
	const char*name;
	const display_bridge_ops*ops;
	display_bridge*next;
	display_encoder*encoder;
	void*private;
};

struct display_pipeline_route{
	display_plane*plane;
	display_crtc*crtc;
	display_encoder*encoder;
};

struct display_output_info{
	device*dev;
	const char*name;
	display_timing timing;
	display_mode mode;
	size_t index;
	size_t mode_count;
	size_t current_mode;
	unsigned crtc_index;
	unsigned encoder_index;
	unsigned connector_index;
	display_connector_type connector_type;
	display_connector_status connector_status;
	uint64_t generation;
	bool registered;
	bool active;
	bool hardware_composed;
};

struct display_pipeline{
	device*dev;
	const char*name;
	spinlock lock;
	display_plane**planes;
	display_crtc**crtcs;
	display_encoder**encoders;
	display_connector**connectors;
	display_bridge**bridges;
	display_output**outputs;
	display_pipeline_route*routes;
	size_t plane_count;
	size_t crtc_count;
	size_t encoder_count;
	size_t connector_count;
	size_t bridge_count;
	size_t output_count;
	size_t registry_capacity;
	size_t route_count;
	size_t route_capacity;
	uint64_t output_generation;
	bool initialized;
	void*private;
};

struct display_output{
	display_device display;
	display_pipeline*pipeline;
	device*dev;
	/* The device the scanout comes from: the plane's when it translates. */
	device*dma_dev;
	display_plane*plane;
	display_crtc*crtc;
	display_encoder*encoder;
	display_connector*connector;
	display_timing*timings;
	display_mode*modes;
	size_t mode_count;
	size_t current_mode;
	void*scanout;
	dma_addr_t scanout_dma;
	size_t scanout_size;
	mutex commit_lock;
	/* Serializes config/lifecycle changes with present_check without waiting on atomic_wait. */
	mutex present_check_lock;
	int stop_error;
	size_t composition_layers,software_layers;
	bool composition_logged;
	atomic_t references;
	size_t index;
	uint64_t generation;
	bool registered;
	bool unregistering;
	bool link_updating;
	bool active;
	bool hardware_composed;
	uint32_t rate_millihz;
	const display_rate_ops*rate_ops;
	void*rate_private;
	struct display_refresh_modes*rate_modes;
	/* Private owner for one asynchronous rate transaction. */
	void *rate_operation;
	uint64_t rate_id_next,rate_id;
	uint64_t rate_owner_bus,rate_owner_epoch;
	uint32_t requested_rate_millihz;
	int rate_error;
	bool rate_request_pending;
	bool rate_owner_cancel;
	char rate_status[8];
	/* Teardown handoff is pending before recovery callbacks claim the lock. */
	volatile bool rate_recovery_pending;
	bool route_owned;
	bool owns_modes;
};

extern const display_ops display_pipeline_ops;
extern const display_timing display_default_timings[];
extern const size_t display_default_timing_count;
extern int display_pipeline_init(
	display_pipeline*pipeline,device*dev,const char*name
);
extern int display_pipeline_deinit(display_pipeline*pipeline);
extern int display_plane_register(
	display_pipeline*pipeline,display_plane*plane
);
extern int display_plane_unregister(display_plane*plane);
extern int display_crtc_register(display_pipeline*pipeline,display_crtc*crtc);
extern int display_crtc_unregister(display_crtc*crtc);
extern int display_encoder_register(
	display_pipeline*pipeline,display_encoder*encoder
);
extern int display_encoder_unregister(display_encoder*encoder);
extern int display_connector_register(
	display_pipeline*pipeline,display_connector*connector
);
extern int display_connector_unregister(display_connector*connector);
extern int display_bridge_register(
	display_pipeline*pipeline,display_bridge*bridge
);
extern int display_bridge_unregister(display_bridge*bridge);
extern int display_pipeline_route_add(
	display_plane*plane,display_crtc*crtc,display_encoder*encoder
);
extern int display_pipeline_route_remove(
	display_plane*plane,display_crtc*crtc,display_encoder*encoder
);
extern bool display_pipeline_route_valid(
	display_plane*plane,display_crtc*crtc,display_encoder*encoder
);
/* Attach a downstream bridge to an already registered display output. */
extern int display_bridge_attach_output(
	display_output*output,display_bridge*bridge
);
/* Detach a bridge previously attached with display_bridge_attach_output(). */
extern int display_bridge_detach_output(
	display_output*output,display_bridge*bridge
);
extern display_crtc*display_crtc_find_encoder(
	display_pipeline*pipeline,unsigned encoder_index
);
extern display_plane*display_plane_find_crtc(
	display_pipeline*pipeline,unsigned crtc_index
);
extern void display_crtc_handle_vblank(display_crtc*crtc);
extern void display_crtc_handle_te(display_crtc*crtc);
extern void display_crtc_handle_frame_done(display_crtc*crtc);
extern uint64_t display_crtc_vblank_count(const display_crtc*crtc);
/* Stop old scanout before changing link constraints under commit_lock. */
extern int display_output_update_link(display_output *output,
				      int (*update)(void *private), void *private);
/* Rebuild modes and clients from the current connector after stopping scanout. */
extern int display_output_refresh_link(display_output *output,
				      int (*update)(void *private), void *private);
extern int display_output_rate_get(display_output *output,uint32_t*rate_millihz,
		uint64_t*generation);
/* Install the validated sink/controller/link intersection for this output. */
extern int display_output_rate_set_capabilities(display_output *output,
		const struct display_refresh_modes *modes);
extern int display_output_rate_begin(display_output *output,uint64_t generation,
		uint32_t target_rate_millihz,display_rate_safe_boundary boundary,
		display_rate_transaction*transaction);
extern int display_output_rate_commit(display_output *output,
		display_rate_transaction*transaction);
extern int display_output_rate_abort(display_output *output,
		display_rate_transaction*transaction);
extern int display_pipeline_request_rate(device *dev,uint64_t owner_bus,
	uint64_t owner_epoch,uint64_t generation,uint32_t target_rate_millihz,
	display_rate_safe_boundary boundary,uint64_t *rate_id,
	uint64_t *accepted_generation);
extern int display_pipeline_rate_state(device *dev,uint64_t *rate_id,
	uint32_t *requested_rate_millihz,const char **status,int *error);
extern void display_pipeline_rate_abort_owner(device *dev,uint64_t owner_bus,
	uint64_t owner_epoch);
extern int display_bridge_attach(
	display_encoder*encoder,display_bridge*bridge
);
extern int display_output_register(display_output*output);
extern int display_output_unregister(display_output*output);
extern size_t display_pipeline_output_count(display_pipeline*pipeline);
extern uint64_t display_pipeline_output_generation(display_pipeline*pipeline);
/* The caller must release a successful lookup with display_output_put(). */
extern display_output*display_pipeline_output_get(
	display_pipeline*pipeline,size_t index
);
extern void display_output_put(display_output*output);
extern int display_output_get_info(
	display_output*output,display_output_info*info
);
extern int display_output_mode_get(
	display_output*output,size_t index,
	display_timing*timing,display_mode*mode
);
extern int display_output_detect(
	display_output*output,display_connector_status*status
);
extern int display_output_init(
	display_output*output,device*dev,display_pipeline*pipeline,
	display_plane*plane,display_crtc*crtc,display_encoder*encoder,
	display_connector*connector,const display_timing*timings,size_t timing_count
);
extern int display_output_deinit(display_output*output);
extern int display_output_disable(display_output*output);
/* Requires checked CRTC and plane stops before releasing link resources. */
extern int display_output_quiesce_checked(display_output *output);
extern int display_output_set_timing(display_output*output,size_t index);

#endif
