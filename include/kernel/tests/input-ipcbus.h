/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef _KERNEL_TESTS_INPUT_IPCBUS_H
#define _KERNEL_TESTS_INPUT_IPCBUS_H

/*
 * Tests only. Makes the input IPCBUS driver refuse to start the destruction of
 * the session or object at path: queues times on the destroy queue, and tasks
 * times in a task of its own. Others' destructions are never refused, so a
 * concurrent one cannot spend what a test armed. A NULL path disarms.
 */
extern void input_ipcbus_test_refuse_destroy(const char*path,unsigned queues,unsigned tasks);
/* Tests only: how many destructions nothing could run are waiting to be tried again. */
extern unsigned input_ipcbus_test_stranded(void);

#endif
