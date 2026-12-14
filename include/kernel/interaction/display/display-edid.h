/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_INTERACTION_DISPLAY_EDID_H
#define KERNEL_INTERACTION_DISPLAY_EDID_H

#include<kernel/interaction/display/display-endpoint.h>
#include<kernel/interaction/display/display-pipeline.h>

#define DISPLAY_EDID_BLOCK_SIZE 128U
#define DISPLAY_EDID_MAX_SIZE (256U*DISPLAY_EDID_BLOCK_SIZE)

typedef enum display_edid_source{
	DISPLAY_EDID_DISCOVERED,
	DISPLAY_EDID_OVERRIDE,
}display_edid_source;

typedef enum display_edid_policy{
	DISPLAY_EDID_POLICY_DONT_OVERRIDE=BIT(0),
	DISPLAY_EDID_POLICY_HOT_PLUG=BIT(1),
}display_edid_policy;

typedef struct display_edid_blob display_edid_blob;
typedef struct display_edid_refresh_range{
	uint32_t min_millihz;
	uint32_t max_millihz;
	bool valid;
}display_edid_refresh_range;
typedef struct display_edid_snapshot{
	const uint8_t*discovered;
	const uint8_t*replacement;
	const uint8_t*active;
	size_t discovered_size;
	size_t replacement_size;
	size_t active_size;
	uint64_t generation;
	uint32_t policy;
	bool override_present;
	display_edid_refresh_range range;
	display_edid_blob*discovered_ref;
	display_edid_blob*override_ref;
}display_edid_snapshot;

extern bool display_edid_valid(const void*data,size_t size);
/* Read the base-block monitor range limits, when the descriptor is present. */
extern int display_edid_get_refresh_range(const void*data,size_t size,
	display_edid_refresh_range*range);
/*
 * Append the display timings described by one checksummed EDID block.
 * base requires the EDID base header. count is both the initial array size
 * and the resulting size. Unknown extension blocks contribute no modes.
 */
extern int display_edid_append_timings(
	const uint8_t block[DISPLAY_EDID_BLOCK_SIZE],bool base,
	display_timing*timings,size_t capacity,size_t*count
);
/* True when one checksummed EDID block carries a DisplayID TV declaration. */
extern bool display_edid_is_television(
	const uint8_t block[DISPLAY_EDID_BLOCK_SIZE]
);
extern unsigned display_edid_mode_vic(const display_timing*mode);
/* Parse a complete EDID payload and report both written and required modes. */
extern int display_edid_timings(
	const void*data,size_t size,display_timing*timings,size_t capacity,
	size_t*written,size_t*total
);
/* Convert valid timings to BGRA scanout modes, dropping inaccessible sizes. */
extern int display_edid_build_modes(
	const display_timing*timings,size_t count,size_t maximum_buffer,
	display_mode*modes,size_t capacity,size_t*written,size_t*total
);
/* NULL/0 removes the named source. Override policy may exist without replacement bytes. */
extern int display_endpoint_edid_update(display_endpoint*endpoint,display_edid_source source,const void*data,size_t size,uint32_t policy);
extern int display_endpoint_edid_get(display_endpoint*endpoint,display_edid_snapshot*snapshot);
extern void display_edid_snapshot_put(display_edid_snapshot*snapshot);

#endif
