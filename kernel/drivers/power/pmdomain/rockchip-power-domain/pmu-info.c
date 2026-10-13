#include "rockchip-power-domain.h"

extern const rk_pd_info px30_domains[16];
extern const rk_pd_info rk3036_domains[7];
extern const rk_pd_info rk3066_domains[11];
extern const rk_pd_info rk3128_domains[5];
extern const rk_pd_info rk3188_domains[11];
extern const rk_pd_info rk3228_domains[11];
extern const rk_pd_info rk3288_domains[14];
extern const rk_pd_info rk3328_domains[10];
extern const rk_pd_info rk3366_domains[12];
extern const rk_pd_info rk3368_domains[17];
extern const rk_pd_info rk3399_domains[36];
extern const rk_pd_info rk3528_domains[9];
extern const rk_pd_info rk3562_domains[17];
extern const rk_pd_info rk3568_domains[17];
extern const rk_pd_info rk3576_domains[19];
extern const rk_pd_info rk3588_domains[RK_PD_MAX_DOMAINS];
extern const rk_pd_info rv1126_domains[19];
extern const rk_pd_info rv1126b_domains[3];

const rk_pmu_info px30_pmu_info={
	.domains=px30_domains,
	.domain_count=ARRAY_SIZE(px30_domains),
	.pwr_offset=0x18,
	.status_offset=0x20,
	.req_offset=0x64,
	.idle_offset=0x6c,
	.ack_offset=0x6c,
};

const rk_pmu_info rk3036_pmu_info={
	.domains=rk3036_domains,
	.domain_count=ARRAY_SIZE(rk3036_domains),
	.req_offset=0x148,
	.idle_offset=0x14c,
	.ack_offset=0x14c,
};

const rk_pmu_info rk3066_pmu_info={
	.domains=rk3066_domains,
	.domain_count=ARRAY_SIZE(rk3066_domains),
	.pwr_offset=0x08,
	.status_offset=0x0c,
	.req_offset=0x38,
	.idle_offset=0x0c,
	.ack_offset=0x0c,
};

const rk_pmu_info rk3128_pmu_info={
	.domains=rk3128_domains,
	.domain_count=ARRAY_SIZE(rk3128_domains),
	.pwr_offset=0x04,
	.status_offset=0x08,
	.req_offset=0x0c,
	.idle_offset=0x10,
	.ack_offset=0x10,
};

const rk_pmu_info rk3188_pmu_info={
	.domains=rk3188_domains,
	.domain_count=ARRAY_SIZE(rk3188_domains),
	.pwr_offset=0x08,
	.status_offset=0x0c,
	.req_offset=0x38,
	.idle_offset=0x0c,
	.ack_offset=0x0c,
};

const rk_pmu_info rk3228_pmu_info={
	.domains=rk3228_domains,
	.domain_count=ARRAY_SIZE(rk3228_domains),
	.req_offset=0x40c,
	.idle_offset=0x488,
	.ack_offset=0x488,
};

const rk_pmu_info rk3288_pmu_info={
	.domains=rk3288_domains,
	.domain_count=ARRAY_SIZE(rk3288_domains),
	.pwr_offset=0x08,
	.status_offset=0x0c,
	.req_offset=0x10,
	.idle_offset=0x14,
	.ack_offset=0x14,
	.core_pwrcnt_offset=0x34,
	.gpu_pwrcnt_offset=0x3c,
	.core_transition_time=24,
	.gpu_transition_time=24,
};

const rk_pmu_info rk3328_pmu_info={
	.domains=rk3328_domains,
	.domain_count=ARRAY_SIZE(rk3328_domains),
	.req_offset=0x414,
	.idle_offset=0x484,
	.ack_offset=0x484,
};

const rk_pmu_info rk3366_pmu_info={
	.domains=rk3366_domains,
	.domain_count=ARRAY_SIZE(rk3366_domains),
	.pwr_offset=0x0c,
	.status_offset=0x10,
	.req_offset=0x3c,
	.idle_offset=0x40,
	.ack_offset=0x40,
	.core_pwrcnt_offset=0x48,
	.gpu_pwrcnt_offset=0x50,
	.core_transition_time=24,
	.gpu_transition_time=24,
};

const rk_pmu_info rk3368_pmu_info={
	.domains=rk3368_domains,
	.domain_count=ARRAY_SIZE(rk3368_domains),
	.pwr_offset=0x0c,
	.status_offset=0x10,
	.req_offset=0x3c,
	.idle_offset=0x40,
	.ack_offset=0x40,
	.core_pwrcnt_offset=0x48,
	.gpu_pwrcnt_offset=0x50,
	.core_transition_time=24,
	.gpu_transition_time=24,
};

const rk_pmu_info rk3399_pmu_info={
	.domains=rk3399_domains,
	.domain_count=ARRAY_SIZE(rk3399_domains),
	.pwr_offset=0x14,
	.status_offset=0x18,
	.req_offset=0x60,
	.idle_offset=0x64,
	.ack_offset=0x68,
};

const rk_pmu_info rk3528_pmu_info={
	.domains=rk3528_domains,
	.domain_count=ARRAY_SIZE(rk3528_domains),
	.pwr_offset=0x1210,
	.status_offset=0x1230,
	.req_offset=0x1110,
	.idle_offset=0x1128,
	.ack_offset=0x1120,
};

const rk_pmu_info rk3562_pmu_info={
	.domains=rk3562_domains,
	.domain_count=ARRAY_SIZE(rk3562_domains),
	.pwr_offset=0x210,
	.status_offset=0x230,
	.req_offset=0x110,
	.idle_offset=0x128,
	.ack_offset=0x120,
	.clk_ungate_offset=0x140,
};

const rk_pmu_info rk3568_pmu_info={
	.domains=rk3568_domains,
	.domain_count=ARRAY_SIZE(rk3568_domains),
	.pwr_offset=0xa0,
	.status_offset=0x98,
	.req_offset=0x50,
	.idle_offset=0x68,
	.ack_offset=0x60,
};

const rk_pmu_info rk3576_pmu_info={
	.domains=rk3576_domains,
	.domain_count=ARRAY_SIZE(rk3576_domains),
	.pwr_offset=0x210,
	.status_offset=0x230,
	.chain_status_offset=0x248,
	.mem_status_offset=0x250,
	.mem_pwr_offset=0x300,
	.req_offset=0x110,
	.idle_offset=0x128,
	.ack_offset=0x120,
	.repair_status_offset=0x570,
	.clk_ungate_offset=0x140,
};

const rk_pmu_info rk3588_pmu_info={
	.domains=rk3588_domains,
	.domain_count=ARRAY_SIZE(rk3588_domains),
	.pwr_offset=0x14c,
	.status_offset=0x180,
	.req_offset=0x10c,
	.idle_offset=0x120,
	.ack_offset=0x118,
	.mem_pwr_offset=0x1a0,
	.chain_status_offset=0x1f0,
	.mem_status_offset=0x1f8,
	.repair_status_offset=0x290,
};

const rk_pmu_info rv1126_pmu_info={
	.domains=rv1126_domains,
	.domain_count=ARRAY_SIZE(rv1126_domains),
	.pwr_offset=0x110,
	.status_offset=0x108,
	.req_offset=0xc0,
	.idle_offset=0xd8,
	.ack_offset=0xd0,
};

const rk_pmu_info rv1126b_pmu_info={
	.domains=rv1126b_domains,
	.domain_count=ARRAY_SIZE(rv1126b_domains),
	.pwr_offset=0x210,
	.status_offset=0x230,
	.req_offset=0x110,
	.idle_offset=0x128,
	.ack_offset=0x120,
	.clk_ungate_offset=0x140,
};
