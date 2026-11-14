/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_DRIVERS_NET_IPA_IPA_PRIVATE_H
#define KERNEL_DRIVERS_NET_IPA_IPA_PRIVATE_H
#ifdef CONFIG_FULL_SELFTEST
extern int ipa_test_enable_power(device *dev, uint32_t version, bool downstream, clk_hw **selected);
extern int ipa_test_smmu_range(device *dev, bool required, uint64_t *start, uint64_t *size);
extern int ipa_test_clock_profile(uint32_t version,const char**name,uint64_t*rate);
extern int ipa_test_configure(uint32_t version,void*registers,size_t size,
	uint32_t*hardware_version);
#endif
#endif
