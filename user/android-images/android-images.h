/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef ANDROID_IMAGES_H
#define ANDROID_IMAGES_H
#include <stdint.h>
#include <stdio.h>

/* Return zero or a positive errno. The caller serializes offline image edits. */
enum lp_action {
	LP_LIST, LP_ADD, LP_REMOVE, LP_RESIZE,
	LP_ADD_GROUP, LP_REMOVE_GROUP, LP_RESIZE_GROUP
};
struct lp_request {
	enum lp_action action;
	unsigned int slot;
	const char *name, *group;
	uint64_t bytes;
	FILE *output;
};
int android_super(int fd, const struct lp_request *request);

enum avb_action { AVB_INFO, AVB_VERIFY, AVB_FLAGS };
/* key is an optional trusted avbtool-format public key for AVB_VERIFY. */
int android_vbmeta(int fd, enum avb_action action, uint32_t flags,
		   const void *key, size_t key_size, FILE *output);
#endif
