/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
#ifndef _UAPI_LINUX_PCI_REGS_H
#define _UAPI_LINUX_PCI_REGS_H

/* Linux conventional and extended configuration-space limits. */
#define PCI_CFG_SPACE_SIZE             256
#define PCI_CFG_SPACE_EXP_SIZE         4096

/* Conventional PCI configuration header. */
#define PCI_VENDOR_ID                  0x00
#define PCI_DEVICE_ID                  0x02
#define PCI_COMMAND                    0x04
#define PCI_STATUS                     0x06
#define PCI_STATUS_CAP_LIST            0x0010
#define PCI_CLASS_REVISION             0x08
#define PCI_REVISION_ID                0x08
#define PCI_CLASS_PROG                 0x09
#define PCI_CLASS_DEVICE               0x0a
#define PCI_HEADER_TYPE                0x0e
#define PCI_HEADER_TYPE_NORMAL         0
#define PCI_HEADER_TYPE_BRIDGE         1
#define PCI_HEADER_TYPE_CARDBUS        2
#define PCI_HEADER_TYPE_MASK           0x7f
#define PCI_BASE_ADDRESS_0             0x10
#define PCI_BASE_ADDRESS_1             0x14
#define PCI_BASE_ADDRESS_2             0x18
#define PCI_BASE_ADDRESS_3             0x1c
#define PCI_BASE_ADDRESS_4             0x20
#define PCI_BASE_ADDRESS_5             0x24
#define PCI_BASE_ADDRESS_SPACE_IO      0x01
#define PCI_BASE_ADDRESS_MEM_TYPE_64   0x04
#define PCI_BASE_ADDRESS_MEM_PREFETCH  0x08
#define PCI_PRIMARY_BUS                0x18
#define PCI_SECONDARY_BUS              0x19
#define PCI_SUBORDINATE_BUS            0x1a
#define PCI_SUBSYSTEM_VENDOR_ID        0x2c
#define PCI_SUBSYSTEM_ID               0x2e
#define PCI_CAPABILITY_LIST            0x34
#define PCI_INTERRUPT_LINE             0x3c
#define PCI_INTERRUPT_PIN              0x3d

/* Conventional capability IDs and headers. */
#define PCI_CAP_LIST_ID                0
#define PCI_CAP_LIST_NEXT              1
#define PCI_CAP_ID_PM                  0x01
#define PCI_CAP_ID_AGP                 0x02
#define PCI_CAP_ID_VPD                 0x03
#define PCI_CAP_ID_SLOTID              0x04
#define PCI_CAP_ID_MSI                 0x05
#define PCI_CAP_ID_PCIX                0x07
#define PCI_CAP_ID_HT                  0x08
#define PCI_CAP_ID_VNDR                0x09
#define PCI_CAP_ID_EXP                 0x10
#define PCI_CAP_ID_MSIX                0x11
#define PCI_CAP_ID_SATA                0x12
#define PCI_CAP_ID_AF                  0x13
#define PCI_CAP_ID_EA                  0x14

/* PCI Express capability registers used by lspci and pcilmr. */
#define PCI_EXP_FLAGS                  0x02
#define PCI_EXP_FLAGS_TYPE             0x00f0
#define PCI_EXP_TYPE_ENDPOINT          0x0
#define PCI_EXP_TYPE_LEG_END           0x1
#define PCI_EXP_TYPE_ROOT_PORT         0x4
#define PCI_EXP_TYPE_UPSTREAM          0x5
#define PCI_EXP_TYPE_DOWNSTREAM        0x6
#define PCI_EXP_TYPE_PCI_BRIDGE        0x7
#define PCI_EXP_TYPE_PCIE_BRIDGE       0x8
#define PCI_EXP_TYPE_RC_END            0x9
#define PCI_EXP_TYPE_RC_EC             0xa
#define PCI_EXP_LNKCAP                 0x0c
#define PCI_EXP_LNKCAP_SLS             0x0000000f
#define PCI_EXP_LNKCAP_MLW             0x000003f0
#define PCI_EXP_LNKSTA                 0x12
#define PCI_EXP_LNKSTA_CLS             0x000f
#define PCI_EXP_LNKSTA_NLW             0x03f0
#define PCI_EXP_LNKCAP2                0x2c
#define PCI_EXP_LNKCTL2                0x30

/* Extended capability header and selected IDs. */
#define PCI_EXT_CAP_ID(header)          ((header)&0x0000ffff)
#define PCI_EXT_CAP_VER(header)         (((header)>>16)&0xf)
#define PCI_EXT_CAP_NEXT(header)        (((header)>>20)&0xffc)
#define PCI_EXT_CAP_ID_ERR              0x01
#define PCI_EXT_CAP_ID_VC               0x02
#define PCI_EXT_CAP_ID_DSN              0x03
#define PCI_EXT_CAP_ID_PWR              0x04
#define PCI_EXT_CAP_ID_VNDR             0x0b
#define PCI_EXT_CAP_ID_ACS              0x0d
#define PCI_EXT_CAP_ID_ARI              0x0e
#define PCI_EXT_CAP_ID_ATS              0x0f
#define PCI_EXT_CAP_ID_SRIOV            0x10
#define PCI_EXT_CAP_ID_REBAR            0x15
#define PCI_EXT_CAP_ID_LTR              0x18
#define PCI_EXT_CAP_ID_DPC              0x1d
#define PCI_EXT_CAP_ID_L1SS             0x1e
#define PCI_EXT_CAP_ID_PTM              0x1f
#define PCI_EXT_CAP_ID_DVSEC            0x23
#define PCI_EXT_CAP_ID_DLF              0x25
#define PCI_EXT_CAP_ID_PL_16GT          0x26
#define PCI_EXT_CAP_ID_LMR              0x27
#define PCI_EXT_CAP_ID_PL_32GT          0x2a
#define PCI_EXT_CAP_ID_DOE              0x2e
#define PCI_EXT_CAP_ID_IDE              0x30
#define PCI_EXT_CAP_ID_PL_64GT          0x31

#endif
