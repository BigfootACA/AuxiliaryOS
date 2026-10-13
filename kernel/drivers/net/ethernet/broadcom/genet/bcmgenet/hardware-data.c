#include "bcmgenet-private.h"

static const bcmgenet_hw_params bcmgenet_hw_v1={
	.version=GENET_V1,
	.rdma_offset=0x2000,
	.tdma_offset=0x3000,
	.words_per_bd=2,
	.dma_ring_buf_size=0x0c,
	.dma_start_addr=0x10,
	.dma_end_addr=0x14,
	.dma_done_thresh=0x18,
	.dma_flow_period=0x1c,
	.dma_read_ptr=0x20,
	.dma_write_ptr=0x00,
	.dma_cons_index=0x04,
	.dma_prod_index=0x08,
	.dma_ctrl=0x00,
	.dma_burst=0x0c,
	.qtag_mask=0x1f,
};

static const bcmgenet_hw_params bcmgenet_hw_v2={
	.version=GENET_V2,
	.rdma_offset=0x3000,
	.tdma_offset=0x4000,
	.words_per_bd=2,
	.dma_ring_buf_size=0x0c,
	.dma_start_addr=0x10,
	.dma_end_addr=0x14,
	.dma_done_thresh=0x18,
	.dma_flow_period=0x1c,
	.dma_read_ptr=0x20,
	.dma_write_ptr=0x00,
	.dma_cons_index=0x04,
	.dma_prod_index=0x08,
	.dma_ctrl=0x04,
	.dma_burst=0x0c,
	.qtag_mask=0x1f,
};

static const bcmgenet_hw_params bcmgenet_hw_v3={
	.version=GENET_V3,
	.rdma_offset=0x10000,
	.tdma_offset=0x11000,
	.words_per_bd=2,
	.dma_ring_buf_size=0x0c,
	.dma_start_addr=0x10,
	.dma_end_addr=0x14,
	.dma_done_thresh=0x18,
	.dma_flow_period=0x1c,
	.dma_read_ptr=0x20,
	.dma_write_ptr=0x00,
	.dma_cons_index=0x04,
	.dma_prod_index=0x08,
	.dma_ctrl=0x04,
	.dma_burst=0x0c,
	.qtag_mask=0x3f,
};

static const bcmgenet_hw_params bcmgenet_hw_v4={
	.version=GENET_V4,
	.rdma_offset=0x2000,
	.tdma_offset=0x4000,
	.words_per_bd=3,
	.dma_ring_buf_size=0x10,
	.dma_start_addr=0x14,
	.dma_end_addr=0x1c,
	.dma_done_thresh=0x24,
	.dma_flow_period=0x28,
	.dma_read_ptr=0x2c,
	.dma_write_ptr=0x00,
	.dma_cons_index=0x08,
	.dma_prod_index=0x0c,
	.dma_ctrl=0x04,
	.dma_burst=0x0c,
	.qtag_mask=0x3f,
	.address_40bit=true,
};

static const bcmgenet_hw_params bcmgenet_hw_v5={
	.version=GENET_V5,
	.rdma_offset=0x2000,
	.tdma_offset=0x4000,
	.words_per_bd=3,
	.dma_ring_buf_size=0x10,
	.dma_start_addr=0x14,
	.dma_end_addr=0x1c,
	.dma_done_thresh=0x24,
	.dma_flow_period=0x28,
	.dma_read_ptr=0x2c,
	.dma_write_ptr=0x00,
	.dma_cons_index=0x08,
	.dma_prod_index=0x0c,
	.dma_ctrl=0x04,
	.dma_burst=0x0c,
	.qtag_mask=0x3f,
	.address_40bit=true,
};

const bcmgenet_plat_data bcmgenet_v1_data={&bcmgenet_hw_v1,0x10};
const bcmgenet_plat_data bcmgenet_v2_data={&bcmgenet_hw_v2,0x10};
const bcmgenet_plat_data bcmgenet_v3_data={&bcmgenet_hw_v3,0x10};
const bcmgenet_plat_data bcmgenet_v4_data={&bcmgenet_hw_v4,0x10};
const bcmgenet_plat_data bcmgenet_v5_data={&bcmgenet_hw_v5,0x10};
const bcmgenet_plat_data bcm2711_data={&bcmgenet_hw_v5,0x08};
const bcmgenet_plat_data bcm7712_data={&bcmgenet_hw_v5,0x10};
