/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_INCLUDE_INSTALL_BLOCK_TARGET_H
#define AUXILIARYOS_INCLUDE_INSTALL_BLOCK_TARGET_H

#include<stdint.h>

#define INSTALL_BLOCK_QUERY_VERSION 2U
#define INSTALL_BLOCK_QUERY 0x81081281U
#define INSTALL_BLOCK_CLAIM 0x40181282U
#define INSTALL_BLOCK_RELEASE 0x00001283U
#define INSTALL_BLOCK_SSZGET 0x1268U
#define INSTALL_BLOCK_TXN_BEGIN 0x81081282U
#define INSTALL_BLOCK_TXN_END 0x81081283U
#define INSTALL_BLOCK_TARGET_HAS_PARENT 0x00000001U
#define INSTALL_BLOCK_TARGET_READ_ONLY  0x00000002U
#define INSTALL_BLOCK_TARGET_DISCARD_ZEROES 0x00000004U
#define INSTALL_BLOCK_LABEL_MAX 128U
#define INSTALL_BLOCK_PARENT_MAX 64U

typedef struct install_block_target_info{
	uint32_t version;
	uint32_t scheme;
	uint32_t number;
	uint32_t flags;
	uint64_t capacity_bytes;
	uint64_t start_lba;
	uint64_t size_lba;
	uint8_t type_guid[16];
	uint8_t unique_guid[16];
	char label[INSTALL_BLOCK_LABEL_MAX];
	char parent[INSTALL_BLOCK_PARENT_MAX];
}install_block_target_info;

typedef struct install_block_claim{
	uint64_t offset;
	uint64_t length;
}install_block_claim;

typedef struct install_block_transaction{
	uint32_t version;
	uint32_t flags;
	uint64_t start_bytes;
	uint64_t length_bytes;
}install_block_transaction;

#endif
