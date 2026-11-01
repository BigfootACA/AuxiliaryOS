/* SPDX-License-Identifier: LGPL-3.0-or-later */

static volatile unsigned int init_count, fini_count;
static void(*observer)(int);

void dep_set_observer(void(*fn)(int)){
	observer=fn;
}

static void dep_array_init(void)__attribute__((constructor));
static void dep_array_init(void){
	init_count++;
}

static void dep_array_fini(void)__attribute__((destructor));
static void dep_array_fini(void){
	fini_count++;
	if(observer)observer(6);
}

int dep_value(void){
	return 41;
}

int dep_init_count(void){
	return (int)init_count;
}

int dep_fini_count(void){
	return (int)fini_count;
}
