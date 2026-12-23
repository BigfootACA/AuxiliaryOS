/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_USER_POINTER_TEST_MODEL_H
#define AUXILIARYOS_USER_POINTER_TEST_MODEL_H

#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

struct window_event;

#define POINTER_TEST_POINTS 4096U
#define POINTER_TEST_TEXT_MAX 96U

typedef struct pointer_test_point{
	int32_t x;
	int32_t y;
	bool down;
	bool break_before;
}pointer_test_point;

typedef struct pointer_test_trail{
	pointer_test_point points[POINTER_TEST_POINTS];
	size_t first;
	size_t count;
	bool known;
	bool source_known;
	uint32_t source_kind;
	uint16_t source_bus,source_vendor,source_product,source_version;
	int32_t x;
	int32_t y;
	bool down;
}pointer_test_trail;

extern void pointer_test_trail_init(pointer_test_trail*trail);
extern void pointer_test_trail_reset(pointer_test_trail*trail);
extern bool pointer_test_trail_source(
	pointer_test_trail*trail,bool known,uint32_t kind,uint16_t bus,
	uint16_t vendor,uint16_t product,uint16_t version
);
extern const char*pointer_test_identity_note(void);
/* Adds an input point; the oldest point is dropped when the ring is full. */
extern void pointer_test_trail_add(
	pointer_test_trail*trail,int32_t x,int32_t y,bool down
);
extern void pointer_test_trail_add_start(
	pointer_test_trail*trail,int32_t x,int32_t y,bool down,bool start
);
/* Decode one window input event and return a point the caller should add. */
extern bool pointer_test_trail_event(
	pointer_test_trail*trail,const struct window_event*event,
	bool*source_changed,int32_t*x,int32_t*y,bool*down,bool*start
);
/* Index zero is the oldest kept point. */
extern const pointer_test_point*pointer_test_trail_at(
	const pointer_test_trail*trail,size_t index
);
/* The DEV,STAT,X,Y line shown over the trail. */
extern void pointer_test_status(
	const pointer_test_trail*trail,char*text,size_t length
);

#endif
