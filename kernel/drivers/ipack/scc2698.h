/*
 * SCC2698 register layout and bit definitions used by IPOCTAL.
 */
#ifndef _KERNEL_IPACK_SCC2698_H
#define _KERNEL_IPACK_SCC2698_H

#include<defines.h>

#define IPOCTAL_BLOCK_SIZE             0x20U
#define IPOCTAL_CHANNEL_SIZE           0x10U
#define IPOCTAL_MR                     0x01U
#define IPOCTAL_SR                     0x03U
#define IPOCTAL_CSR                    0x03U
#define IPOCTAL_RHR                    0x07U
#define IPOCTAL_CR                     0x05U
#define IPOCTAL_THR                    0x07U
#define IPOCTAL_BLOCK_ISR              0x0BU
#define IPOCTAL_BLOCK_IMR              0x0BU

#define IPOCTAL_MR1_8_BITS             0x03U
#define IPOCTAL_MR1_ERROR_CHAR         0x00U
#define IPOCTAL_MR1_RX_READY           0x00U
#define IPOCTAL_MR2_1_STOP             0x07U
#define IPOCTAL_CSR_9600               0xBBU

#define IPOCTAL_CR_ENABLE_RX           0x01U
#define IPOCTAL_CR_DISABLE_RX          0x02U
#define IPOCTAL_CR_ENABLE_TX           0x04U
#define IPOCTAL_CR_DISABLE_TX          0x08U
#define IPOCTAL_CR_RESET_MR            0x10U
#define IPOCTAL_CR_RESET_RX            0x20U
#define IPOCTAL_CR_RESET_TX            0x30U
#define IPOCTAL_CR_RESET_ERROR         0x40U
#define IPOCTAL_CR_RESET_BREAK         0x50U

#define IPOCTAL_SR_RX_READY            0x01U
#define IPOCTAL_SR_TX_READY            0x04U
#define IPOCTAL_SR_TX_EMPTY            0x08U
#define IPOCTAL_SR_ERROR               0xF0U

#define IPOCTAL_IMR_TX_A               0x01U
#define IPOCTAL_IMR_RX_A               0x02U
#define IPOCTAL_IMR_BREAK_A            0x04U
#define IPOCTAL_IMR_TX_B               0x10U
#define IPOCTAL_IMR_RX_B               0x20U
#define IPOCTAL_IMR_BREAK_B            0x40U

#define IPOCTAL_ISR_TX_A               IPOCTAL_IMR_TX_A
#define IPOCTAL_ISR_RX_A               IPOCTAL_IMR_RX_A
#define IPOCTAL_ISR_BREAK_A            IPOCTAL_IMR_BREAK_A
#define IPOCTAL_ISR_TX_B               IPOCTAL_IMR_TX_B
#define IPOCTAL_ISR_RX_B               IPOCTAL_IMR_RX_B
#define IPOCTAL_ISR_BREAK_B            IPOCTAL_IMR_BREAK_B

#define IPOCTAL_INT_ACK0               0x00U
#define IPOCTAL_INT_ACK1               0x02U
#define IPOCTAL_RX_ERROR               BIT(8)

#endif
