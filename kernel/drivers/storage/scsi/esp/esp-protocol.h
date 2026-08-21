/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_SCSI_ESP_PROTOCOL_H
#define _KERNEL_SCSI_ESP_PROTOCOL_H

#include<defines.h>
#include<stdint.h>
#include<kernel/task/sync.h>

#define ESP_TCLOW       0x00U
#define ESP_TCMED       0x01U
#define ESP_FDATA       0x02U
#define ESP_CMD         0x03U
#define ESP_STATUS      0x04U
#define ESP_BUSID       0x04U
#define ESP_INTRPT      0x05U
#define ESP_SSTEP       0x06U
#define ESP_FFLAGS      0x07U
#define ESP_CFG1        0x08U
#define ESP_CFG2        0x0bU
#define ESP_CFG3        0x0cU
#define ESP_CFG4        0x0dU
#define ESP_TCHI        0x0eU

#define ESP_CMD_NULL    0x00U
#define ESP_CMD_FLUSH   0x01U
#define ESP_CMD_RC      0x02U
#define ESP_CMD_RS      0x03U
#define ESP_CMD_TI      0x10U
#define ESP_CMD_ICCSEQ  0x11U
#define ESP_CMD_MOK     0x12U
#define ESP_CMD_SMSG    0x20U
#define ESP_CMD_RMSG    0x28U
#define ESP_CMD_SELA    0x42U
#define ESP_CMD_SELAS   0x43U
#define ESP_CMD_ESEL    0x44U

#define ESP_STAT_PIO    0x01U
#define ESP_STAT_PCD    0x02U
#define ESP_STAT_PMSG   0x04U
#define ESP_STAT_TDONE  0x08U
#define ESP_STAT_TCNT   0x10U
#define ESP_STAT_INTR   0x80U
#define ESP_STAT_PMASK  0x07U

#define ESP_PHASE_DATA_OUT (0U)
#define ESP_PHASE_DATA_IN  ESP_STAT_PIO
#define ESP_PHASE_COMMAND  ESP_STAT_PCD
#define ESP_PHASE_STATUS   (ESP_STAT_PCD|ESP_STAT_PIO)
#define ESP_PHASE_MSG_OUT  (ESP_STAT_PMSG|ESP_STAT_PCD)
#define ESP_PHASE_MSG_IN   (ESP_STAT_PMSG|ESP_STAT_PCD|ESP_STAT_PIO)

#define ESP_INTR_S       0x01U
#define ESP_INTR_SATN    0x02U
#define ESP_INTR_FDONE   0x08U
#define ESP_INTR_BSERV   0x10U
#define ESP_INTR_DC      0x20U
#define ESP_INTR_IC      0x40U
#define ESP_INTR_SR      0x80U

#define ESP_FF_FBYTES    0x1fU

#define ESP_MSG_COMMAND_COMPLETE 0x00U

#define ESP_CONFIG1_ID       0x07U
#define ESP_CONFIG1_PENABLE  0x10U
#define ESP_CONFIG1_SRRDISAB 0x40U
#define ESP_CONFIG2_REGPARITY 0x02U
#define ESP_CONFIG2_SCSI2ENAB 0x08U
#define ESP_CONFIG2_FENAB    0x40U
#define ESP_CONFIG4_RADE     0x04U
#define ESP_CONFIG4_RAE      0x08U

#define ESP_BUS_ID 7U
#define ESP_FIFO_SIZE 16U
#define ESP_POLL_TIMEOUT_MS 5000U

typedef struct esp_pio_host esp_pio_host;

struct esp_pio_host{
	void*base;
	mutex command_lock;
	bool online;
};

#endif
