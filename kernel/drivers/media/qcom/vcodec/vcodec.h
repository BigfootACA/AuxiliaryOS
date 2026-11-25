/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QCOM_VCODEC_H
#define QCOM_VCODEC_H

#include<stddef.h>
#include<stdint.h>

struct vcodec_platform{
	uint64_t reg,size;
	const char*firmware;
	/* HFI stores the command length in bytes in its first word. */
	int(*image_version)(void*buf,size_t size,uint32_t header_id,uint32_t packet_id);
};

/* Firmware names borrowed from the FDT are valid only while it is retained. */
extern int vcodec_of_parse(void*tree,int node,struct vcodec_platform*out);
extern int venus_hfi_image_version(void*buf,size_t size,uint32_t header_id,uint32_t packet_id);
extern int iris_hfi_gen2_image_version(void*buf,size_t size,uint32_t header_id,uint32_t packet_id);

#endif
