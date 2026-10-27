/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/* Copyright (c) 2018-2021 The Linux Foundation. All rights reserved.
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */
#include<defines.h>
#include"transport.h"

static const struct ath12k_ce_target target[]={
	{0,2,32,2048,0},{1,1,32,2048,0},{2,1,32,2048,0},
	{3,2,32,2048,0},{4,2,256,256,8},{5,1,32,2048,0},
	{6,3,32,16384,0},{7,4,0,0,8},{8,3,32,16384,0},
};

static const struct ath12k_ce_service services[]={
	{0x104,2,3},{0x104,1,2},{0x102,2,3},{0x102,1,2},
	{0x101,2,3},{0x101,1,2},{0x103,2,3},{0x103,1,2},
	{0x100,2,3},{0x100,1,2},{1,2,0},{1,1,2},
	{0x300,2,4},{0x300,1,1},{0,0,0},
};

static const struct ath12k_ce_host host[]={
	{16,0,2048,0},{0,512,2048,0},{0,64,2048,0},
	{32,0,2048,0},{2048,0,256,8},{0,0,0,0},
	{0,0,0,8},{0,0,2048,8},{0,0,0,8},
};

const struct ath12k_ce_config ath12k_ce_wcn7850={
	.source_base=0x1b80000,.destination_base=0x1b81000,.stride=0x2000,
	.num_host=ARRAY_SIZE(host),.num_target=ARRAY_SIZE(target),.num_services=ARRAY_SIZE(services)-1,
	.target=target,.services=services,.host=host,
};
