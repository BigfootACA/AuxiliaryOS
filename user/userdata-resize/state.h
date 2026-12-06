/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef USERDATA_RESIZE_STATE_H
#define USERDATA_RESIZE_STATE_H

#include <stdbool.h>
#include <stdint.h>

enum userdata_resize_stage {
	USERDATA_OLD,
	USERDATA_GPT_GROWN,
	USERDATA_FS_RESIZED,
	USERDATA_VERIFIED,
};

enum userdata_resize_action {
	USERDATA_DETACH_DM,
	USERDATA_GROW_GPT,
	USERDATA_RECORD_GPT_GROWN,
	USERDATA_REBIND_DM,
	USERDATA_SET_DM_LENGTH,
	USERDATA_RESIZE_FS,
	USERDATA_CHECK_FS,
	USERDATA_SHRINK_GPT,
	USERDATA_VERIFY,
	USERDATA_DONE,
};

enum userdata_resize_mapping {
	USERDATA_DM_ATTACHED,
	USERDATA_DM_DETACHED, /* This run owns the retained key and detach lease. */
	USERDATA_DM_ABSENT,   /* Rebuild the mapping before continuing recovery. */
};

/* All sizes use the same units. The checked observations come from both
 * GPT copies, the live mapping and the selected clean F2FS checkpoint.
 */
struct userdata_resize_record {
	uint64_t old_size, new_size, old_checkpoint, resized_checkpoint;
	enum userdata_resize_stage stage;
};

struct userdata_resize_observation {
	uint64_t gpt_size, dm_size, fs_size, checkpoint;
	bool gpt_coherent, fs_clean, identity_matches;
	enum userdata_resize_mapping mapping;
};

/* Returns EUCLEAN for ambiguous state, leaving action untouched. The
 * caller must record GPT_GROWN before extending dm, FS_RESIZED after
 * filesystem verification, and VERIFIED after the final read-only mount.
 */
int userdata_resize_next(const struct userdata_resize_record *record,
	const struct userdata_resize_observation *observed,
	enum userdata_resize_action *action);

#endif
