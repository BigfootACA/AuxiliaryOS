/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_LIBWIM_WIM_H
#define AUXILIARYOS_LIBWIM_WIM_H

#include<stdbool.h>
#include<sys/types.h>

#define WIM_MOUNTPOINT_MAX 1024

typedef struct wim_apply_request{
	const char*source;
	unsigned image;
	const char*target;
	const char*ref; /* Optional absolute glob for split WIM parts. */
	bool check;
	bool strict_acls;
	bool repair_links;
}wim_apply_request;

typedef struct wim_apply_result{
	bool applied;
	bool mounted;
	dev_t target_device;
	char mountpoint[WIM_MOUNTPOINT_MAX];
	bool child_reaped;
	int status; /* Raw waitpid status, valid only when child_reaped is true. */
	char diagnostic[512]; /* NUL-terminated prefix of imagex stderr. */
}wim_apply_result;

void wim_apply_request_init(wim_apply_request*request);
/*
 * Operations require effective UID 0 and return positive errno values.
 * Zero-initialize result before first use. Apply resets prior state except
 * when it already owns a mount. A live mount must be released before retry.
 * Apply waits for the system imagex and retains only diagnostics on failure.
 * Keep result private to one install and serialize calls in one mount
 * namespace. Keep the target and mountpoint paths stable until unmount.
 */
int wim_apply(const wim_apply_request*request,wim_apply_result*result);
int wim_mount_output(
	wim_apply_result*result,const char*source,const char*mountpoint,
	const char*filesystem,unsigned long flags,const char*options
);
/* Release the recorded mount. On failure the result can be used to retry. */
int wim_unmount_output(wim_apply_result*result);

#endif
