/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef ANDROID_IMAGES_H
#define ANDROID_IMAGES_H
#include <stdint.h>
#include <stdio.h>
#include <install-partition.h>

/* Return zero or a positive errno. The caller serializes offline image edits. */
enum lp_action {
	LP_LIST, LP_ADD, LP_REMOVE, LP_RESIZE,
	LP_ADD_GROUP, LP_REMOVE_GROUP, LP_RESIZE_GROUP, LP_GET_SIZE
};
struct lp_request {
	enum lp_action action;
	unsigned int slot;
	const char *name, *group;
	uint64_t bytes;
	FILE *output;
	const install_partition_authorization *authorization;
	const uint8_t *deny_guids;
	size_t deny_guid_count;
	uint64_t *result_bytes; /* LP_GET_SIZE only */
};
int android_super(int fd, const struct lp_request *request);

enum avb_action { AVB_INFO, AVB_VERIFY, AVB_FLAGS };
/* key is the trusted avbtool-format public key required for AVB_VERIFY. */
int android_vbmeta(int fd, enum avb_action action, uint32_t flags,
		   const void *key, size_t key_size, FILE *output);

enum rollback_location_verdict {
	ROLLBACK_PASS,
	ROLLBACK_REJECT,
	ROLLBACK_UNKNOWN,
	ROLLBACK_UNPROTECTED
};

/*
 * A reader returns 0 on success, 1 or ENOENT when the value is unavailable,
 * or a positive/negative errno for a read error. The library reports
 * unavailable values as ROLLBACK_UNKNOWN and never treats them as a pass.
 */
typedef int (*rollback_read_fn)(void *context, uint32_t location,
				uint64_t *stored);

/*
 * Evaluate image indexes from the vbmeta image being installed against stored
 * device indexes. The library never writes a rollback index. A location is
 * rejected when image < stored, or when its stored value is unavailable
 * unless the manifest explicitly marks that location not rollback protected.
 */
struct rollback_request {
	const uint32_t *locations;
	const uint64_t *image_indexes;
	const uint8_t *unprotected;
	size_t count;
	uint64_t *stored_indexes;
	enum rollback_location_verdict *verdicts;
	rollback_read_fn read;
	void *context;
};

typedef int (*active_slot_read_fn)(void *context, unsigned int *slot);
typedef int (*vbmeta_read_fn)(void *context, unsigned int slot, uint32_t location,
			      uint64_t *stored);
typedef int (*vbmeta_verify_fn)(void *context, unsigned int slot);

/*
 * Read rollback indexes from the active slot's vbmeta. The caller injects the
 * bootctrl active-slot callback and block-device callback; this library never
 * parses GPT, calls a CLI, or writes rollback state. The verify callback must
 * authenticate the selected vbmeta before the read callback is used.
 */
struct rollback_source {
	active_slot_read_fn active_slot;
	vbmeta_read_fn vbmeta_read;
	vbmeta_verify_fn verify;
	void *context;
	void *vbmeta_context;
	struct vbmeta_slot *slot;
	void *vbmeta_snapshot;
	size_t vbmeta_snapshot_size;
	unsigned int vbmeta_snapshot_slot;
};
#ifdef CONFIG_SELFTEST
typedef void (*android_vbmeta_test_hook_fn)(struct rollback_source *source,
						    unsigned int slot);
extern android_vbmeta_test_hook_fn android_vbmeta_test_after_verify;
#endif
int android_rollback_read(struct rollback_source *source,
			  const struct rollback_request *request,
			  const char **source_name);

/*
 * Default active-slot source backed by libbootctrl and read-only block
 * devices. vbmeta must be a valid AVB image at the selected slot before any
 * rollback index is returned. The caller may inject vbmeta_read, otherwise the
 * default reader opens the slot's vbmeta block device read-only. In both cases
	 * vbmeta_context carries the caller's slot context.
 */
struct vbmeta_slot {
	int (*open)(void *context, unsigned int slot);
	const void *trusted_key;
	size_t trusted_key_size;
	void *context;
};
int android_rollback_source_init(struct rollback_source *source,
				 struct vbmeta_slot *slot,
				 vbmeta_read_fn read);

/* Fill each output with the vbmeta image index at the same location. */
int android_vbmeta_rollback(const char *path, uint32_t *locations,
			    uint64_t *indexes, size_t capacity, size_t *count);
int android_vbmeta_rollback_fd(int fd, uint32_t *locations, uint64_t *indexes,
			       size_t capacity, size_t *count);
int android_rollback(struct rollback_request *request);
#endif
