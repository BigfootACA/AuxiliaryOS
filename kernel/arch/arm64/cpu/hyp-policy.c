/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include<arch/arm64/hyp.h>

uint64_t arm64_hyp_host_flags(uint64_t mmfr4,uint64_t mmfr1){
	uint64_t e2h0=(mmfr4>>24)&15,vh=(mmfr1>>8)&15;

	/* E2H0 0b1110/0b1111 means E2H is RES1 and VHE is implemented. */
	if(e2h0==0xe||e2h0==0xf)return ARM64_HYP_HOST_E2H0|ARM64_HYP_HOST_VHE;
	return vh==1?ARM64_HYP_HOST_VHE:0;
}
