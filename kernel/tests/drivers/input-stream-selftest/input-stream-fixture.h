/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_TEST_INPUT_STREAM_FIXTURE_H
#define KERNEL_TEST_INPUT_STREAM_FIXTURE_H

#include<kernel/interaction/input/input-stream.h>
#include<kernel/tests/selftest.h>

typedef struct input_stream_fixture{
	input_dev dev;
	input_handler grabber;
	input_endpoint*endpoint;
	input_subscription*subscriptions[3];
	input_record record;
	input_stream_state state;
	input_event_data events[32];
	unsigned wakes[3];
	unsigned output_calls;
	unsigned output_type;
	unsigned output_code;
	int output_value;
	bool registered;
	bool handler_registered;
	bool hold_output;
	completion output_entered;
	completion output_release;
}input_stream_fixture;

extern bool input_stream_test_check(bool condition,const char*description);
extern int input_stream_fixture_create(input_stream_fixture*fixture);
extern void input_stream_fixture_destroy(input_stream_fixture*fixture);
extern void input_stream_fixture_reset(input_stream_fixture*fixture);
extern void input_stream_test_wait_and_lifetime(input_stream_fixture*fixture);

#endif
