#include"qcom-tcsr.h"

static const char*const names[]={
	"tcsr_pcie_0_clkref_en","tcsr_ufs_clkref_en",
	"tcsr_usb2_clkref_en","tcsr_usb3_clkref_en",
};

static const uint32_t mainline_offsets[]={0x15044,0x15054,0x1505c,0x1504c};
static const uint32_t downstream_offsets[]={0,0x10,0x18,0x08};

const qcom_tcsr_variant qcom_tcsr_kaanapali={
	.names=names,.offsets=mainline_offsets,.count=4,
	.last_reg=0x1505c,.first_parentless=true,
};

const qcom_tcsr_variant qcom_tcsr_canoe={
	.names=names,.offsets=downstream_offsets,.count=4,
	.last_reg=0x18,.first_parentless=true,
};
