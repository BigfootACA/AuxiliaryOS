/* SPDX-License-Identifier: LGPL-3.0-or-later */

static volatile unsigned int init_count, fini_count;
static void(*observer)(int);

void shared_dep_set_observer(void(*fn)(int)){
	observer=fn;
}

static void shared_dep_init(void)__attribute__((constructor));
static void shared_dep_init(void){
	init_count++;
}

static void shared_dep_fini(void)__attribute__((destructor));
static void shared_dep_fini(void){
	fini_count++;
	if(observer)observer(6);
}

int shared_dep_value(void){
	return 31;
}

int shared_dep_init_count(void){
	return (int)init_count;
}

int shared_dep_fini_count(void){
	return (int)fini_count;
}
