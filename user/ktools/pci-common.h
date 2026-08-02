/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */
#ifndef KTOOLS_PCI_COMMON_H
#define KTOOLS_PCI_COMMON_H

#include"ktools.h"
#include<linux/pci.h>

#define KTOOL_PCI_CONFIG_SIZE PCI_CFG_SPACE_EXP_SIZE

typedef struct ktool_pci_device{
	uint16_t domain;
	uint8_t bus,devfn;
	int fd;
	size_t config_size;
	char path[64];
	uint8_t header[64];
}ktool_pci_device;

typedef struct ktool_pci_selector{
	bool domain_set,bus_set,slot_set,function_set;
	uint16_t domain;
	uint8_t bus,slot,function;
	bool vendor_set,device_set,class_set,prog_if_set;
	uint16_t vendor,device;
	uint16_t class_code,class_mask;
	uint8_t prog_if;
}ktool_pci_selector;

typedef int(*ktool_pci_callback)(const ktool_pci_device*,void*);

int ktool_pci_scan(bool write,ktool_pci_callback callback,void*data);
int ktool_pci_config_read(int fd,unsigned offset,void*data,size_t size);
int ktool_pci_config_write(int fd,unsigned offset,const void*data,size_t size);
uint32_t ktool_pci_get(const uint8_t*data,unsigned offset,unsigned size);
bool ktool_pci_parse_bdf(const char*text,ktool_pci_selector*selector);
bool ktool_pci_parse_id(const char*text,ktool_pci_selector*selector);
bool ktool_pci_match(
	const ktool_pci_device*device,const ktool_pci_selector*selector
);
void ktool_pci_address(const ktool_pci_device*device,char*out,size_t len);
unsigned ktool_pci_find_capability(int fd,uint8_t id);
unsigned ktool_pci_find_ext_capability(int fd,uint16_t id);

#endif
