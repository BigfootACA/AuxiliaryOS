// SPDX-License-Identifier: LGPL-3.0-or-later
#ifndef WM_TEST_PROVIDER_H
#define WM_TEST_PROVIDER_H
#include<ipcbus.h>
extern int wm_test_provider_register(int bus,const char*run,ipcbus_method_cb inject,void*userdata);
#endif
