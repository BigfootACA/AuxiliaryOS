/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _UAPI_LINUX_CAN_RAW_H
#define _UAPI_LINUX_CAN_RAW_H

#include<linux/can.h>

#define SOL_CAN_RAW (SOL_CAN_BASE+CAN_RAW)
#define CAN_RAW_FILTER 1
#define CAN_RAW_ERR_FILTER 2
#define CAN_RAW_LOOPBACK 3
#define CAN_RAW_RECV_OWN_MSGS 4
#define CAN_RAW_FD_FRAMES 5
#define CAN_RAW_JOIN_FILTERS 6
#define CAN_RAW_FILTER_MAX 512

#endif
