/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
#ifndef _LINUX_MII_H
#define _LINUX_MII_H
#include<stdint.h>

#define MII_BMCR        0x00
#define MII_BMSR        0x01
#define MII_PHYSID1     0x02
#define MII_PHYSID2     0x03
#define MII_ADVERTISE   0x04
#define MII_LPA         0x05
#define MII_EXPANSION   0x06
#define MII_CTRL1000    0x09
#define MII_STAT1000    0x0a
#define MII_MMD_CTRL    0x0d
#define MII_MMD_DATA    0x0e
#define MII_ESTATUS     0x0f

#define BMCR_RESV       0x003f
#define BMCR_SPEED1000  0x0040
#define BMCR_CTST       0x0080
#define BMCR_FULLDPLX   0x0100
#define BMCR_ANRESTART  0x0200
#define BMCR_ISOLATE    0x0400
#define BMCR_PDOWN      0x0800
#define BMCR_ANENABLE   0x1000
#define BMCR_SPEED100   0x2000
#define BMCR_LOOPBACK   0x4000
#define BMCR_RESET      0x8000

#define BMSR_ERCAP        0x0001
#define BMSR_JCD          0x0002
#define BMSR_LSTATUS      0x0004
#define BMSR_ANEGCAPABLE  0x0008
#define BMSR_RFAULT       0x0010
#define BMSR_ANEGCOMPLETE 0x0020
#define BMSR_ESTATEN      0x0100
#define BMSR_10HALF       0x0800
#define BMSR_10FULL       0x1000
#define BMSR_100HALF      0x2000
#define BMSR_100FULL      0x4000

#define ADVERTISE_CSMA       0x0001
#define ADVERTISE_10HALF     0x0020
#define ADVERTISE_10FULL     0x0040
#define ADVERTISE_100HALF    0x0080
#define ADVERTISE_100FULL    0x0100
#define ADVERTISE_100BASE4   0x0200
#define ADVERTISE_PAUSE_CAP  0x0400
#define ADVERTISE_PAUSE_ASYM 0x0800
#define ADVERTISE_ALL \
	(ADVERTISE_10HALF|ADVERTISE_10FULL|ADVERTISE_100HALF|ADVERTISE_100FULL)

#define LPA_10HALF       0x0020
#define LPA_10FULL       0x0040
#define LPA_100HALF      0x0080
#define LPA_100FULL      0x0100
#define LPA_PAUSE_CAP    0x0400
#define LPA_PAUSE_ASYM   0x0800

#define ADVERTISE_1000HALF 0x0100
#define ADVERTISE_1000FULL 0x0200
#define LPA_1000HALF       0x0400
#define LPA_1000FULL       0x0800

#define ESTATUS_1000_THALF 0x1000
#define ESTATUS_1000_TFULL 0x2000

#define MII_MMD_CTRL_DEVAD_MASK 0x001f
#define MII_MMD_CTRL_ADDR       0x0000
#define MII_MMD_CTRL_NOINCR     0x4000

struct mii_ioctl_data{
	uint16_t phy_id;
	uint16_t reg_num;
	uint16_t val_in;
	uint16_t val_out;
};
#endif
