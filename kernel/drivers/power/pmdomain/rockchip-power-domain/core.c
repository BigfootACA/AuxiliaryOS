#include "rockchip-power-domain.h"

#define RK_PD(_name,_pwr,_status,_req,_idle,_ack,_wake) { \
	.name=(_name), \
	.pwr_mask=(_pwr), \
	.status_mask=(_status), \
	.req_mask=(_req), \
	.idle_mask=(_idle), \
	.ack_mask=(_ack), \
	.active_wakeup=(_wake), \
}

#define RK_PD_M(_name,_pwr,_status,_req,_idle,_ack,_wake) { \
	.name=(_name), \
	.pwr_mask=(_pwr), \
	.pwr_w_mask=(_pwr)<<16, \
	.status_mask=(_status), \
	.req_mask=(_req), \
	.req_w_mask=(_req)<<16, \
	.idle_mask=(_idle), \
	.ack_mask=(_ack), \
	.active_wakeup=(_wake), \
}

#define RK_PD_M_G(_name,_pwr,_status,_req,_idle,_ack,_gate,_wake) { \
	.name=(_name), \
	.pwr_mask=(_pwr), \
	.pwr_w_mask=(_pwr)<<16, \
	.status_mask=(_status), \
	.req_mask=(_req), \
	.req_w_mask=(_req)<<16, \
	.idle_mask=(_idle), \
	.ack_mask=(_ack), \
	.clk_ungate_mask=(_gate), \
	.active_wakeup=(_wake), \
}

#define RK_PD_M_OR(_name,_poff,_pwr,_status,_moff,_mem,_repair,_roff,_req,_idle,_ack,_wake,_reg) { \
	.name=(_name), \
	.pwr_offset=(_poff), \
	.pwr_mask=(_pwr), \
	.pwr_w_mask=(_pwr)<<16, \
	.status_mask=(_status), \
	.mem_offset=(_moff), \
	.mem_status_mask=(_mem), \
	.repair_mask=(_repair), \
	.req_offset=(_roff), \
	.req_mask=(_req), \
	.req_w_mask=(_req)<<16, \
	.idle_mask=(_idle), \
	.ack_mask=(_ack), \
	.active_wakeup=(_wake), \
	.need_regulator=(_reg), \
}

#define RK_PD_M_OR_G(_name,_poff,_pwr,_status,_mem,_repair,_roff,_req,_idle,_ack,_gate,_wake) { \
	.name=(_name), \
	.pwr_offset=(_poff), \
	.pwr_mask=(_pwr), \
	.pwr_w_mask=(_pwr)<<16, \
	.status_mask=(_status), \
	.mem_status_mask=(_mem), \
	.repair_mask=(_repair), \
	.req_offset=(_roff), \
	.req_mask=(_req), \
	.req_w_mask=(_req)<<16, \
	.idle_mask=(_idle), \
	.ack_mask=(_ack), \
	.clk_ungate_mask=(_gate), \
	.active_wakeup=(_wake), \
}

#define PX30_PD(_name,_pwr,_status,_req,_wake) \
	RK_PD_M(_name,_pwr,_status,_req,(_req)<<16,_req,_wake)
#define RK3036_PD(_name,_req,_ack,_idle,_wake) { \
	.name=(_name), \
	.req_mask=(_req), \
	.req_w_mask=(_req)<<16, \
	.ack_mask=(_ack), \
	.idle_mask=(_idle), \
	.active_wakeup=(_wake), \
}
#define RK3288_PD(_name,_pwr,_status,_req,_wake) \
	RK_PD(_name,_pwr,_status,_req,_req,(_req)<<16,_wake)
#define RK3328_PD(_name,_pwr,_status,_req,_wake) \
	RK_PD_M(_name,_pwr,_pwr,_req,(_req)<<10,_req,_wake)
#define RK3368_PD(_name,_pwr,_status,_req,_wake) \
	RK_PD(_name,_pwr,_status,_req,(_req)<<16,_req,_wake)
#define RK3399_PD(_name,_pwr,_status,_req,_wake) \
	RK_PD(_name,_pwr,_status,_req,_req,_req,_wake)
#define RK3528_PD(_name,_pwr,_req) \
	RK_PD_M(_name,_pwr,_pwr,_req,_req,_req,false)
#define RK3562_PD(_name,_pwr,_req,_gate,_mem,_wake) \
	RK_PD_M_G(_name,_pwr,_pwr,_req,_req,_req,_gate,_wake)
#define RK3568_PD(_name,_pwr,_req) \
	RK_PD_M(_name,_pwr,_pwr,_req,_req,_req,false)
#define RK3576_PD(_name,_poff,_pwr,_status,_repair,_roff,_req,_idle,_gate,_wake) \
	RK_PD_M_OR_G( \
		_name,_poff,_pwr,_status,_repair,_repair,_roff,_req, \
		_idle,_idle,_gate,_wake \
	)
#define RK3588_PD(_name,_poff,_pwr,_status,_moff,_mem,_repair,_roff,_req,_idle,_wake,_reg) \
	RK_PD_M_OR( \
		_name,_poff,_pwr,_status,_moff,_mem,_repair,_roff,_req, \
		_idle,_idle,_wake,_reg \
	)
#define RV1126_PD(_name,_pwr,_req,_idle,_wake) \
	RK_PD_M(_name,_pwr,_pwr,_req,_idle,_idle,_wake)
#define RV1126B_PD(_name,_pwr,_req,_wake) \
	RK_PD_M_G(_name,_pwr,_pwr,_req,_req,_req,_req,_wake)

const rk_pd_info px30_domains[16]={
	[5]=PX30_PD("usb",BIT(5),BIT(5),BIT(10),false),
	[7]=PX30_PD("sdcard",BIT(8),BIT(8),BIT(9),false),
	[9]=PX30_PD("gmac",BIT(10),BIT(10),BIT(6),false),
	[10]=PX30_PD("mmc_nand",BIT(11),BIT(11),BIT(5),false),
	[11]=PX30_PD("vpu",BIT(12),BIT(12),BIT(14),false),
	[12]=PX30_PD("vo",BIT(13),BIT(13),BIT(7),false),
	[13]=PX30_PD("vi",BIT(14),BIT(14),BIT(8),false),
	[14]=PX30_PD("gpu",BIT(15),BIT(15),BIT(2),false),
};

const rk_pd_info rk3036_domains[7]={
	[0]=RK3036_PD("msch",BIT(14),BIT(23),BIT(30),true),
	[1]=RK3036_PD("core",BIT(13),BIT(17),BIT(24),false),
	[2]=RK3036_PD("peri",BIT(12),BIT(18),BIT(25),false),
	[3]=RK3036_PD("vio",BIT(11),BIT(19),BIT(26),false),
	[4]=RK3036_PD("vpu",BIT(10),BIT(20),BIT(27),false),
	[5]=RK3036_PD("gpu",BIT(9),BIT(21),BIT(28),false),
	[6]=RK3036_PD("sys",BIT(8),BIT(22),BIT(29),false),
};

const rk_pd_info rk3066_domains[11]={
	[6]=RK_PD("video",BIT(8),BIT(8),BIT(4),BIT(23),BIT(28),false),
	[7]=RK_PD("vio",BIT(7),BIT(7),BIT(5),BIT(22),BIT(27),false),
	[8]=RK_PD("gpu",BIT(9),BIT(9),BIT(3),BIT(24),BIT(29),false),
	[9]=RK_PD("peri",BIT(6),BIT(6),BIT(2),BIT(25),BIT(30),false),
	[10]=RK_PD("cpu",0,BIT(5),BIT(1),BIT(26),BIT(31),false),
};

const rk_pd_info rk3128_domains[5]={
	[0]=RK3288_PD("core",BIT(0),BIT(0),BIT(4),false),
	[1]=RK3288_PD("vio",BIT(3),BIT(3),BIT(2),false),
	[2]=RK3288_PD("video",BIT(2),BIT(2),BIT(1),false),
	[3]=RK3288_PD("gpu",BIT(1),BIT(1),BIT(3),false),
	[4]=RK3288_PD("msch",0,0,BIT(6),true),
};

const rk_pd_info rk3188_domains[11]={
	[6]=RK_PD("video",BIT(8),BIT(8),BIT(4),BIT(23),BIT(28),false),
	[7]=RK_PD("vio",BIT(7),BIT(7),BIT(5),BIT(22),BIT(27),false),
	[8]=RK_PD("gpu",BIT(9),BIT(9),BIT(3),BIT(24),BIT(29),false),
	[9]=RK_PD("peri",BIT(6),BIT(6),BIT(2),BIT(25),BIT(30),false),
	[10]=RK_PD("cpu",BIT(5),BIT(5),BIT(1),BIT(26),BIT(31),false),
};

const rk_pd_info rk3228_domains[11]={
	[0]=RK3036_PD("core",BIT(0),BIT(0),BIT(16),true),
	[1]=RK3036_PD("msch",BIT(1),BIT(1),BIT(17),true),
	[2]=RK3036_PD("bus",BIT(2),BIT(2),BIT(18),true),
	[3]=RK3036_PD("sys",BIT(3),BIT(3),BIT(19),true),
	[4]=RK3036_PD("vio",BIT(4),BIT(4),BIT(20),false),
	[5]=RK3036_PD("vop",BIT(5),BIT(5),BIT(21),false),
	[6]=RK3036_PD("vpu",BIT(6),BIT(6),BIT(22),false),
	[7]=RK3036_PD("vdec",BIT(7),BIT(7),BIT(23),false),
	[8]=RK3036_PD("gpu",BIT(8),BIT(8),BIT(24),false),
	[9]=RK3036_PD("peri",BIT(9),BIT(9),BIT(25),true),
	[10]=RK3036_PD("gmac",BIT(10),BIT(10),BIT(26),false),
};

const rk_pd_info rk3288_domains[14]={
	[9]=RK3288_PD("vio",BIT(7),BIT(7),BIT(4),false),
	[11]=RK3288_PD("hevc",BIT(14),BIT(10),BIT(9),false),
	[12]=RK3288_PD("video",BIT(8),BIT(8),BIT(3),false),
	[13]=RK3288_PD("gpu",BIT(9),BIT(9),BIT(2),false),
};

const rk_pd_info rk3328_domains[10]={
	[0]=RK3328_PD("core",0,BIT(0),BIT(0),false),
	[1]=RK3328_PD("gpu",0,BIT(1),BIT(1),false),
	[2]=RK3328_PD("bus",0,BIT(2),BIT(2),true),
	[3]=RK3328_PD("msch",0,BIT(3),BIT(3),true),
	[4]=RK3328_PD("peri",0,BIT(4),BIT(4),true),
	[5]=RK3328_PD("video",0,BIT(5),BIT(5),false),
	[6]=RK3328_PD("hevc",0,BIT(6),BIT(6),false),
	[8]=RK3328_PD("vpu",0,BIT(9),BIT(9),false),
	[9]=RK3328_PD("vio",0,BIT(8),BIT(8),false),
};

const rk_pd_info rk3366_domains[12]={
	[5]=RK3368_PD("peri",BIT(10),BIT(10),BIT(6),true),
	[6]=RK3368_PD("vio",BIT(14),BIT(14),BIT(8),false),
	[7]=RK3368_PD("video",BIT(13),BIT(13),BIT(7),false),
	[8]=RK3368_PD("vdec",BIT(11),BIT(11),BIT(7),false),
	[9]=RK3368_PD("wifibt",BIT(8),BIT(8),BIT(9),false),
	[10]=RK3368_PD("vpu",BIT(12),BIT(12),BIT(7),false),
	[11]=RK3368_PD("gpu",BIT(15),BIT(15),BIT(2),false),
};

const rk_pd_info rk3368_domains[17]={
	[11]=RK3368_PD("peri",BIT(13),BIT(12),BIT(6),true),
	[12]=RK3368_PD("vio",BIT(15),BIT(14),BIT(8),false),
	[14]=RK3368_PD("video",BIT(14),BIT(13),BIT(7),false),
	[15]=RK3368_PD("gpu_0",BIT(16),BIT(15),BIT(2),false),
	[16]=RK3368_PD("gpu_1",BIT(17),BIT(16),BIT(2),false),
};

const rk_pd_info rk3399_domains[36]={
	[8]=RK3399_PD("tcpd0",BIT(8),BIT(8),0,false),
	[9]=RK3399_PD("tcpd1",BIT(9),BIT(9),0,false),
	[10]=RK3399_PD("cci",BIT(10),BIT(10),0,true),
	[11]=RK3399_PD("cci0",0,0,BIT(15),true),
	[12]=RK3399_PD("cci1",0,0,BIT(16),true),
	[13]=RK3399_PD("perilp",BIT(11),BIT(11),BIT(1),true),
	[14]=RK3399_PD("perihp",BIT(12),BIT(12),BIT(2),true),
	[15]=RK3399_PD("vio",BIT(14),BIT(14),BIT(17),false),
	[16]=RK3399_PD("vo",BIT(20),BIT(20),0,false),
	[17]=RK3399_PD("vopb",0,0,BIT(7),false),
	[18]=RK3399_PD("vopl",0,0,BIT(8),false),
	[19]=RK3399_PD("isp0",BIT(22),BIT(22),BIT(9),false),
	[20]=RK3399_PD("isp1",BIT(23),BIT(23),BIT(10),false),
	[21]=RK3399_PD("hdcp",BIT(24),BIT(24),BIT(11),false),
	[22]=RK3399_PD("gmac",BIT(25),BIT(25),BIT(23),true),
	[23]=RK3399_PD("emmc",BIT(26),BIT(26),BIT(24),true),
	[24]=RK3399_PD("usb3",BIT(27),BIT(27),BIT(12),true),
	[25]=RK3399_PD("edp",BIT(28),BIT(28),BIT(22),false),
	[26]=RK3399_PD("gic",BIT(29),BIT(29),BIT(27),true),
	[27]=RK3399_PD("sd",BIT(30),BIT(30),BIT(28),true),
	[28]=RK3399_PD("sdioaudio",BIT(31),BIT(31),BIT(29),true),
	[30]=RK3399_PD("center",BIT(13),BIT(13),BIT(14),true),
	[31]=RK3399_PD("vcodec",BIT(16),BIT(16),BIT(3),false),
	[32]=RK3399_PD("vdu",BIT(17),BIT(17),BIT(4),false),
	[33]=RK3399_PD("rga",BIT(18),BIT(18),BIT(5),false),
	[34]=RK3399_PD("iep",BIT(19),BIT(19),BIT(6),false),
	[35]=RK3399_PD("gpu",BIT(15),BIT(15),BIT(0),false),
};

const rk_pd_info rk3528_domains[9]={
	[4]=RK3528_PD("gpu",BIT(0),BIT(4)),
	[5]=RK3528_PD("vdec",0,BIT(5)),
	[6]=RK3528_PD("venc",0,BIT(6)),
	[7]=RK3528_PD("vo",0,BIT(7)),
	[8]=RK3528_PD("vpu",0,BIT(8)),
};

const rk_pd_info rk3562_domains[17]={
	[7]=RK3562_PD("npu",BIT(1),BIT(2),BIT(2),0,false),
	[8]=RK3562_PD("gpu",BIT(0),BIT(1),BIT(1),0,false),
	[10]=RK3562_PD("vepu",BIT(3),BIT(7),BIT(7)|BIT(3),0,false),
	[11]=RK3562_PD("vdpu",BIT(2),BIT(6),BIT(6),0,false),
	[12]=RK3562_PD("vi",BIT(5),BIT(3),BIT(3),0,false),
	[13]=RK3562_PD("vo",BIT(6),BIT(4),BIT(4),16,false),
	[14]=RK3562_PD("rga",BIT(4),BIT(5),BIT(5)|BIT(4),0,false),
	[15]=RK3562_PD("php",BIT(7),BIT(8),BIT(8),0,false),
};

const rk_pd_info rk3568_domains[17]={
	[6]=RK3568_PD("npu",BIT(1),BIT(2)),
	[7]=RK3568_PD("gpu",BIT(0),BIT(1)),
	[8]=RK3568_PD("vi",BIT(6),BIT(3)),
	[9]=RK3568_PD("vo",BIT(7),BIT(4)),
	[10]=RK3568_PD("rga",BIT(5),BIT(5)),
	[11]=RK3568_PD("vpu",BIT(2),BIT(6)),
	[13]=RK3568_PD("vdec",BIT(4),BIT(8)),
	[14]=RK3568_PD("venc",BIT(3),BIT(7)),
	[15]=RK3568_PD("pipe",BIT(8),BIT(11)),
};

const rk_pd_info rk3576_domains[19]={
	[0]=RK3576_PD("npu",0,BIT(0),BIT(0),0,0,0,0,0,false),
	[1]=RK3576_PD("nputop",4,BIT(6),0,BIT(22),0,0x18,0x18,0x18,false),
	[2]=RK3576_PD("npu0",4,BIT(7),0,BIT(23),0,BIT(1),BIT(1),0x1a,false),
	[3]=RK3576_PD("npu1",4,BIT(8),0,BIT(24),0,BIT(2),BIT(2),0x1c,false),
	[4]=RK3576_PD("gpu",4,BIT(9),0,BIT(25),0,BIT(0),BIT(0),BIT(0),false),
	[5]=RK3576_PD("nvm",0,BIT(6),0,BIT(6),4,BIT(2),BIT(18),BIT(2),false),
	[6]=RK3576_PD("sdgmac",0,BIT(7),0,BIT(7),4,BIT(1),BIT(17),0x6,false),
	[7]=RK3576_PD("usb",4,BIT(0),0,BIT(16),0,BIT(10),BIT(10),0x6400,true),
	[8]=RK3576_PD("php",0,BIT(9),0,BIT(9),0,BIT(15),BIT(15),BIT(15),false),
	[9]=RK3576_PD("subphp",0,BIT(10),0,BIT(10),0,0,0,0,false),
	[10]=RK3576_PD("audio",0,BIT(8),0,BIT(8),4,BIT(0),BIT(16),BIT(0),false),
	[11]=RK3576_PD("vepu0",4,BIT(2),0,BIT(18),0,BIT(7),BIT(7),0x280,false),
	[12]=RK3576_PD("vepu1",4,BIT(3),0,BIT(19),0,BIT(8),BIT(8),BIT(8),false),
	[13]=RK3576_PD("vpu",4,BIT(5),0,BIT(21),0,BIT(5),BIT(5),BIT(5),false),
	[14]=RK3576_PD("vdec",4,BIT(4),0,BIT(20),0,BIT(6),BIT(6),BIT(6),false),
	[15]=RK3576_PD("vi",4,BIT(1),0,BIT(17),0,BIT(9),BIT(9),BIT(9),false),
	[16]=RK3576_PD("vo0",0,BIT(15),0,BIT(15),0,BIT(11),BIT(11),0x6800,false),
	[17]=RK3576_PD("vo1",0,BIT(14),0,BIT(14),0,BIT(12),BIT(12),0x7000,false),
	[18]=RK3576_PD("vop",0,BIT(11),0,BIT(11),0,0x6000,0x6000,0x6000,false),
};

const rk_pd_info rk3588_domains[RK_PD_MAX_DOMAINS]={
	[8]=RK3588_PD("npu",0,BIT(1),BIT(1),0,0,0,0,0,0,false,true),
	[9]=RK3588_PD("nputop",0,BIT(3),0,0,BIT(11),BIT(2),0,BIT(1),BIT(1),false,false),
	[10]=RK3588_PD("npu1",0,BIT(4),0,0,BIT(12),BIT(3),0,BIT(2),BIT(2),false,false),
	[11]=RK3588_PD("npu2",0,BIT(5),0,0,BIT(13),BIT(4),0,BIT(3),BIT(3),false,false),
	[12]=RK3588_PD("gpu",0,BIT(0),0,0,0,BIT(1),0,BIT(0),BIT(0),false,true),
	[13]=RK3588_PD("vcodec",0,BIT(2),BIT(2),0,0,0,0,0,0,false,true),
	[14]=RK3588_PD("rkvdec0",0,BIT(8),0,0,BIT(16),BIT(7),0,BIT(6),BIT(6),false,false),
	[15]=RK3588_PD("rkvdec1",0,BIT(9),0,0,BIT(17),BIT(8),0,BIT(7),BIT(7),false,false),
	[16]=RK3588_PD("venc0",0,BIT(6),0,0,BIT(14),BIT(5),0,BIT(4),BIT(4),false,false),
	[17]=RK3588_PD("venc1",0,BIT(7),0,0,BIT(15),BIT(6),0,BIT(5),BIT(5),false,false),
	[21]=RK3588_PD("vdpu",0,BIT(10),0,0,BIT(18),BIT(9),0,BIT(8),BIT(8),false,false),
	[22]=RK3588_PD("rga30",0,BIT(11),0,0,BIT(19),BIT(10),0,0,0,false,false),
	[23]=RK3588_PD("av1",0,BIT(12),0,0,BIT(20),BIT(11),0,BIT(9),BIT(9),false,false),
	[24]=RK3588_PD("vop",4,BIT(1),0,0,BIT(25),BIT(16),0,BIT(13)|BIT(14),BIT(13)|BIT(14),false,false),
	[25]=RK3588_PD("vo0",4,BIT(2),0,0,BIT(26),BIT(17),0,BIT(15),BIT(15),false,false),
	[26]=RK3588_PD("vo1",4,BIT(3),0,0,BIT(27),BIT(18),4,BIT(0),BIT(16),false,false),
	[27]=RK3588_PD("vi",0,BIT(13),0,0,BIT(21),BIT(12),0,BIT(10),BIT(10),false,false),
	[28]=RK3588_PD("isp1",0,BIT(15),0,0,BIT(23),BIT(14),0,BIT(11),BIT(11),false,false),
	[29]=RK3588_PD("fec",0,BIT(14),0,0,BIT(22),BIT(13),0,0,0,false,false),
	[30]=RK3588_PD("rga31",4,BIT(0),0,0,BIT(24),BIT(15),0,BIT(12),BIT(12),false,false),
	[31]=RK3588_PD("usb",4,BIT(11),0,4,BIT(3),BIT(25),4,BIT(4),BIT(20),true,false),
	[32]=RK3588_PD("php",4,BIT(5),0,0,BIT(29),BIT(20),4,BIT(5),BIT(21),false,false),
	[33]=RK3588_PD("gmac",4,BIT(6),0,0,BIT(30),BIT(21),0,0,0,false,false),
	[34]=RK3588_PD("pcie",4,BIT(7),0,0,BIT(31),BIT(22),0,0,0,true,false),
	[35]=RK3588_PD("nvm",4,BIT(8),BIT(24),4,0,0,4,BIT(2),BIT(18),false,false),
	[36]=RK3588_PD("nvm0",4,BIT(9),0,4,BIT(1),BIT(23),0,0,0,false,false),
	[37]=RK3588_PD("sdio",4,BIT(10),0,4,BIT(2),BIT(24),4,BIT(3),BIT(19),false,false),
	[38]=RK3588_PD("audio",4,BIT(4),0,0,BIT(28),BIT(19),4,BIT(1),BIT(17),false,false),
	[40]=RK3588_PD("sdmmc",4,BIT(13),0,4,BIT(5),BIT(26),0,0,0,false,false),
};

const rk_pd_info rv1126_domains[19]={
	[8]=RV1126_PD("vepu",BIT(2),BIT(9),BIT(9),false),
	[9]=RV1126_PD("vi",BIT(4),BIT(6),BIT(6),false),
	[10]=RV1126_PD("vo",BIT(5),BIT(7),BIT(7),false),
	[11]=RV1126_PD("ispp",BIT(1),BIT(8),BIT(8),false),
	[12]=RV1126_PD("vdpu",BIT(3),BIT(10),BIT(10),false),
	[15]=RV1126_PD("nvm",BIT(7),BIT(11),BIT(11),false),
	[16]=RV1126_PD("sdio",BIT(8),BIT(13),BIT(13),false),
	[17]=RV1126_PD("usb",BIT(9),BIT(15),BIT(15),false),
};

const rk_pd_info rv1126b_domains[3]={
	[0]=RV1126B_PD("npu",BIT(0),BIT(8),false),
	[1]=RV1126B_PD("vdo",BIT(1),BIT(9),false),
	[2]=RV1126B_PD("aiisp",BIT(2),BIT(10),false),
};
