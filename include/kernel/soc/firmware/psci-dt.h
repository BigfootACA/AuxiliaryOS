/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_SOC_FIRMWARE_PSCI_DT_H
#define KERNEL_SOC_FIRMWARE_PSCI_DT_H

/* SYSTEM_RESET has a standard function ID starting with PSCI 0.2. */
#define PSCI_RESET_DT_MATCHES(match) \
	match("arm,psci-0.2",psci_0_2) \
	match("arm,psci-1.0",psci_1_0) \
	match("arm,psci-1.1",psci_1_0)

#endif
