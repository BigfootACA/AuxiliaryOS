/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"virtio.h"
#include<kernel/interaction/display/display-edid.h>
#include<errno.h>

int vgpu_update_edid(display_endpoint*endpoint,const uint8_t*bytes,size_t size){
	if(!endpoint||(!bytes&&size))return EINVAL;
	if(size>VIRTIO_GPU_EDID_MAX_SIZE)return EPROTO;
	if(size){
		if(size<DISPLAY_EDID_BLOCK_SIZE)return EPROTO;
		/* QEMU returns the entire 1024-byte transport payload, including unused trailing blocks. */
		size_t length=(size_t)(bytes[126]+1)*DISPLAY_EDID_BLOCK_SIZE;
		if(length>size)return EPROTO;
		size=length;
	}
	return display_endpoint_edid_update(endpoint,DISPLAY_EDID_DISCOVERED,size?bytes:NULL,size,0);
}
