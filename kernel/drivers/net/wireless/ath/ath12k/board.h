/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#ifndef ATH12K_BOARD_H
#define ATH12K_BOARD_H
#include<kernel/pci/pci.h>
#include<kernel/core/of.h>
#include"hw.h"

/* Linux core.c BOARD_NAME_SIZE. */
#define ATH12K_BOARD_NAME_SIZE 200

struct ath12k_board_id{
	uint16_t vendor,device,subvendor,subdevice;
	uint32_t chip,board;
	char variant[33];
};

struct ath12k_board_data{
	const firmware*fw;
	const uint8_t*data;
	size_t size;
	/* The file, and the board-2.bin entry name, the data came from. */
	char source[256];
};

/* What a board-2.bin lookup tries after the full board name. */
enum ath12k_board_chain{
	/* Linux: without the variant, then board.bin (regdb: "bus=pci", regdb.bin). */
	ATH12K_BOARD_LINUX,
	/* Only the name with the variant: a board that names its own data. */
	ATH12K_BOARD_VARIANT,
};

extern int ath12k_board_name(const struct ath12k_board_id*id,char*name,size_t size,bool variant);
extern int ath12k_board_parse(const void*data,size_t size,const char*name,unsigned type,
	const uint8_t**out,size_t*length);
extern int ath12k_board_smbios(const void*data,size_t size,char*variant,size_t capacity);
extern int ath12k_board_identity(pci_dev*pdev,struct ath12k_board_id*id);
extern int ath12k_firmware_request(const firmware**fw,device*dev,const struct ath12k_hw_params*hw,const char*name);
extern int ath12k_board_variant_dt(of_node*node,char*variant,size_t capacity);
extern int ath12k_board_fetch(struct ath12k_board_data*bd,device*dev,
	const struct ath12k_hw_params*hw,const struct ath12k_board_id*id,bool regdb);
extern int ath12k_board_fetch_chain(struct ath12k_board_data*bd,device*dev,
	const struct ath12k_hw_params*hw,const struct ath12k_board_id*id,bool regdb,
	enum ath12k_board_chain chain);
#endif
