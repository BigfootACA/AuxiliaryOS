/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef SETTINGS_USB_GADGET_H
#define SETTINGS_USB_GADGET_H
#include<ipcbus.h>

enum gadget_property{GADGET_LINK,GADGET_COMPOSITION,GADGET_SWITCH,GADGET_LUNS,GADGET_PROPERTIES};
typedef struct settings_gadget{
	int bus,subscription;
	bool dirty;
	struct{uint8_t*data;size_t length;}properties[GADGET_PROPERTIES];
	int64_t trial;
}settings_gadget;

extern void settings_gadget_close(settings_gadget*g);
/* Reads the state again after usbd announced a change; true when it differs. */
extern bool settings_gadget_refresh(settings_gadget*g);
extern ipcbus_view settings_gadget_property(settings_gadget*g,enum gadget_property property);
extern int settings_gadget_image(int fd,bool read_only);
/* A new descriptor with the wanted access to the very file the chooser returned. */
extern int settings_gadget_open(const char*path,int chosen,bool read_only);
extern int settings_gadget_add(settings_gadget*g,int fd,bool read_only,bool removable);
extern int settings_gadget_lun(settings_gadget*g,bool eject,unsigned lun);
extern int settings_gadget_test(settings_gadget*g,const char*composition);
extern bool settings_gadget_can_confirm(settings_gadget*g);
extern int settings_gadget_confirm(settings_gadget*g);
#endif
