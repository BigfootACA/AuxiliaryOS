/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef QCOM_CAMSS_H
#define QCOM_CAMSS_H
#include<kernel/core/of.h>

enum camss_block_type{
	CAMSS_CSIPHY,
	CAMSS_CSID,
	CAMSS_VFE,
};

struct camss_block{
	enum camss_block_type type;
	unsigned id;
	bool lite;
	uint64_t base,size;
	unsigned irq_index;
};

/* id is the Linux subdevice index, with lite blocks after the full blocks. */
extern int camss_read_block(of_node*node,enum camss_block_type type,unsigned id,struct camss_block*out);
#endif
