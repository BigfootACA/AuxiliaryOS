/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_DRIVERS_INTERACTION_DISPLAY_EDID_VIRTIO_H
#define KERNEL_DRIVERS_INTERACTION_DISPLAY_EDID_VIRTIO_H

#include<kernel/interaction/display/display-endpoint.h>

#define VIRTIO_GPU_EDID_MAX_SIZE 1024U

/* Returned transport bytes can include padding beyond the EDID's declared blocks. */
extern int vgpu_update_edid(display_endpoint*endpoint,const uint8_t*bytes,size_t size);

#endif
