/* SPDX-License-Identifier: LGPL-3.0-or-later */

extern int dep_value(void);
extern int dep_init_count(void);
extern void dep_set_observer(void(*fn)(int));

static void(*observer)(int);
static volatile unsigned int legacy_init_count, array_init_count;
static volatile int init_events[3], init_event_count;

static void note_init(int event){
	if(init_event_count<3)init_events[init_event_count++]=event;
}

void plugin_legacy_init(void){
	legacy_init_count++;
	note_init(1);
}

static void plugin_array_init_one(void)__attribute__((constructor));
static void plugin_array_init_one(void){
	array_init_count++;
	note_init(2);
}

static void plugin_array_init_two(void)__attribute__((constructor));
static void plugin_array_init_two(void){
	array_init_count++;
	note_init(3);
}

static void plugin_array_fini_one(void)__attribute__((destructor));
static void plugin_array_fini_one(void){
	if(observer)observer(4);
}

static void plugin_array_fini_two(void)__attribute__((destructor));
static void plugin_array_fini_two(void){
	if(observer)observer(3);
}

void plugin_legacy_fini(void){
	if(observer)observer(5);
}

void plugin_observe(void(*fn)(int)){
	observer=fn;
	dep_set_observer(fn);
}

int plugin_init_order(void){
	return legacy_init_count==1&&array_init_count==2&&
		init_event_count==3&&init_events[0]==1&&init_events[1]==2&&
		init_events[2]==3&&dep_init_count()==1;
}

int plugin_value(void){
	return dep_value()+1;
}

int plugin_value_alias(void)__attribute__((alias("plugin_value")));

int plugin_dep_inits(void){
	return dep_init_count();
}
