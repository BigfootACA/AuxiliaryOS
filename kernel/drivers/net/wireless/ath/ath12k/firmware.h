/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#ifndef ATH12K_FIRMWARE_H
#define ATH12K_FIRMWARE_H
#include"hw.h"

enum ath12k_fw_layout{ATH12K_FW_AUTO,ATH12K_FW_LINUX,ATH12K_FW_CNSS};
enum ath12k_fw_kind{ATH12K_FW_AMSS,ATH12K_FW_M3,ATH12K_FW_AUX,ATH12K_FW_QDSS,ATH12K_FW_REGDB,ATH12K_FW_BDF};

struct ath12k_fw{
	device*dev;
	const struct ath12k_hw_params*hw;
	const char*cnss_dir;
	enum ath12k_fw_layout layout;
	unsigned major;
	bool missing_reported;
};

extern int ath12k_fw_name(enum ath12k_fw_layout layout,enum ath12k_fw_kind kind,unsigned major,
	uint32_t chip,uint32_t board,char*name,size_t size);
extern int ath12k_fw_load(struct ath12k_fw*fw,enum ath12k_fw_kind kind,uint32_t chip,uint32_t board,
	const firmware**out);
#endif
