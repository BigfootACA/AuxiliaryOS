/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_TESTS_DRIVERS_PCI_SELFTEST_H
#define KERNEL_TESTS_DRIVERS_PCI_SELFTEST_H

int pci_rrs_selftest(void);
int pci_link_selftest(void);
int pci_late_endpoints_selftest(void);

#endif
