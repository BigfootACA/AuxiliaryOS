/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _KERNEL_BLUETOOTH_BTUSB_H
#define _KERNEL_BLUETOOTH_BTUSB_H
#include<kernel/bluetooth/hci_uart.h>
#include<kernel/usb/usb.h>
#include<kernel/firmware/firmware.h>
extern int btusb_recv_stream(struct hci_dev*hdev,struct h4_recv*state,uint8_t type,const uint8_t*data,size_t len);
extern struct hci_dev*btusb_hdev(usb_interface*interface);
extern int btusb_qca_check_patch(const uint8_t*data,size_t len,uint32_t rom,uint32_t version,unsigned header,unsigned offset);
extern int btusb_qca_send_firmware(struct hci_dev*hdev,const firmware*fw,unsigned header);
#endif
