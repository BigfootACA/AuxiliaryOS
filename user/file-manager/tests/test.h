/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_FILE_MANAGER_TEST_H
#define AUXILIARYOS_FILE_MANAGER_TEST_H

#include<stdbool.h>

extern unsigned file_manager_test_failures;
extern void file_manager_test_check(bool condition,const char*message);
extern void file_manager_path_selftest(void);
extern void file_manager_model_selftest(void);
extern void file_manager_controller_selftest(void);
extern void file_manager_posix_selftest(void);
extern void file_manager_window_selftest(void);
extern void file_manager_chooser_selftest(void);
extern void file_manager_listing_selftest(void);
extern void file_manager_transfer_selftest(void);
extern void file_manager_view_selftest(void);

#endif
