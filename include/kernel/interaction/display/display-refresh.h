/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_INTERACTION_DISPLAY_REFRESH_H
#define KERNEL_INTERACTION_DISPLAY_REFRESH_H

#include<kernel/interaction/display/display-pipeline.h>

#define DISPLAY_REFRESH_MAX_MODES 32U
#define DISPLAY_REFRESH_MAX_CAPABILITIES (DISPLAY_REFRESH_MAX_MODES*2U)
#define DISPLAY_REFRESH_COMMAND BIT(0)
#define DISPLAY_REFRESH_CPHY BIT(1)
#define DISPLAY_REFRESH_DSC BIT(2)

typedef enum display_refresh_source{
	DISPLAY_REFRESH_DRIVER,
	DISPLAY_REFRESH_DT,
	DISPLAY_REFRESH_EDID,
	DISPLAY_REFRESH_HANDOFF,
}display_refresh_source;

typedef enum display_refresh_update{
	DISPLAY_REFRESH_FIXED,
	DISPLAY_REFRESH_VFP,
	DISPLAY_REFRESH_HFP,
	DISPLAY_REFRESH_CLOCK,
	DISPLAY_REFRESH_SUSPEND,
	DISPLAY_REFRESH_CUSTOM,
	DISPLAY_REFRESH_UNKNOWN,
}display_refresh_update;

typedef enum display_refresh_capability_kind{
	DISPLAY_REFRESH_DISCRETE,
	DISPLAY_REFRESH_CONTINUOUS,
}display_refresh_capability_kind;

typedef struct display_refresh_bounds{
	uint32_t min_millihz,max_millihz;
	bool valid;
}display_refresh_bounds;

typedef struct display_refresh_capability{
	display_refresh_capability_kind kind;
	display_refresh_bounds bounds;
	/* Timing validation alone does not establish a transition implementation. */
	bool validated;
	bool transition_supported;
	bool allowed;
}display_refresh_capability;

typedef struct display_refresh_command{
	const uint8_t*data;
	size_t length;
	bool low_power;
}display_refresh_command;

typedef struct display_refresh_mode{
	display_timing timing;
	of_node node;
	uint64_t pixel_clock_hz;
	uint32_t refresh_millihz;
	uint32_t transfer_us;
	uint32_t flags;
	display_refresh_source source;
	display_refresh_command command,video_command;
}display_refresh_mode;

typedef struct display_refresh_modes{
	display_refresh_mode modes[DISPLAY_REFRESH_MAX_MODES];
	display_refresh_capability capabilities[DISPLAY_REFRESH_MAX_CAPABILITIES];
	uint32_t rates[DISPLAY_REFRESH_MAX_MODES];
	struct{
		uint32_t rate,vfront,vback,hfront;
		display_timing timing;
		uint64_t pixel_clock_hz;
	}custom[DISPLAY_REFRESH_MAX_MODES];
	size_t count,rate_count,capability_count;
	size_t custom_count;
	uint32_t link_count;
	display_refresh_bounds sink_bounds,controller_bounds,link_bounds,allowed_bounds;
	display_refresh_update update;
	/* Advertised by DT; does not authorize a hardware transition. */
	bool dynamic;
	bool vrr_capable;
}display_refresh_modes;

/* Node/command views borrow the immutable FDT for the inventory's lifetime. */
extern int display_refresh_parse(of_node*panel,display_refresh_modes*modes,
	int(*timing_valid)(const display_timing*timing,void*private),void*private);
extern int display_refresh_get(device*dev,display_refresh_modes*modes);
/* Continuous support requires all three bounds and a validated backend. */
extern int display_refresh_intersect(display_refresh_modes*modes,
	display_refresh_bounds sink,display_refresh_bounds controller,
	display_refresh_bounds link);
extern bool display_refresh_rate_supported(const display_refresh_modes*modes,uint32_t rate);

#endif
