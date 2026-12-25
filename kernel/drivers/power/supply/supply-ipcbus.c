// SPDX-License-Identifier: GPL-2.0-or-later
/* Typed power-supply properties on ipcbus. */

#define TAG "power-supply-ipcbus"
#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/core/system-state.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/ipc/ipcbus-collection.h>
#include<kernel/ipc/kobject-bus.h>
#include<kernel/power/power_supply.h>
#include<kernel/task/workqueue.h>
#include"supply-private.h"

#define PS_BUS_PATH "/kernel/power/supply"
#define PS_PATH_MAX 160U

struct ps_object{
	power_supply*psy;
	spinlock ref_lock;
	wait_queue refs_wait;
	unsigned refs;
	uint64_t sequence;
	work_struct changed_work;
	char path[PS_PATH_MAX];
	ipcbus_kproperty*info;
	ipcbus_kproperty*fields;
	ipcbus_kproperty*values;
	ipcbus_kproperty*sample_ns;
	ipcbus_kchannel*changed;
	bool pending;
	bool removed;
};

static mutex ps_lock=mutex_initiator("power-supply-ipcbus");
static spinlock ps_publish_lock=spinlock_initiator;
static ipcbus_collection ps_root;
static bool ps_root_ready;
static void(*ps_get_test_hook)(void*);
static void*ps_get_test_priv;

void power_supply_ipcbus_test_set_get_hook(void(*hook)(void*),void*priv){
	ps_get_test_hook=hook;
	ps_get_test_priv=priv;
}

#ifdef CONFIG_SELFTEST
/* Selftests: at PS_TEST_* , to order a last put against a removal. */
static void(*ps_ref_test_hook)(unsigned);

void power_supply_ipcbus_test_set_ref_hook(void(*hook)(unsigned stage)){
	__atomic_store_n(&ps_ref_test_hook,hook,__ATOMIC_RELEASE);
}
#endif

static void ps_ref_test(unsigned stage){
#ifdef CONFIG_SELFTEST
	void(*hook)(unsigned)=__atomic_load_n(&ps_ref_test_hook,__ATOMIC_ACQUIRE);
	if(hook)hook(stage);
#else
	(void)stage;
#endif
}

static struct ps_object*ps_get(power_supply*psy){
	struct ps_object*object;
	uintn_t flags;
	if(!psy)return NULL;
	flags=spinlock_lock_irqsave(&ps_publish_lock);
	object=__atomic_load_n(&psy->ipcbus,__ATOMIC_ACQUIRE);
	if(!object)goto out;
	if(ps_get_test_hook)ps_get_test_hook(ps_get_test_priv);
	spinlock_lock(&object->ref_lock);
	if(object->removed){
		spinlock_unlock(&object->ref_lock);
		object=NULL;
		goto out;
	}
	object->refs++;
	spinlock_unlock(&object->ref_lock);
out:
	spinlock_unlock_irqrestore(&ps_publish_lock,flags);
	return object;
}

/* Drivers report changes from their interrupts, which take ref_lock: interrupts stay off under it. */
static void ps_put(struct ps_object*object){
	bool free_object=false;
	uintn_t flags;
	if(!object)return;
	ps_ref_test(PS_TEST_PUT);
	flags=spinlock_lock_irqsave(&object->ref_lock);
	if(!--object->refs)free_object=true;
	else if(object->removed&&object->refs==1){
		/* Under the lock: once it is free the removal may see the count and free the object. */
		ps_ref_test(PS_TEST_WAKE);
		wait_queue_wake_all(&object->refs_wait);
	}
	spinlock_unlock_irqrestore(&object->ref_lock,flags);
	if(free_object)free(object);
}

static bool ps_has_property(power_supply*psy,enum power_supply_property property){
	for(size_t i=0;i<psy->desc->num_properties;i++)
		if(psy->desc->properties[i]==property)return true;
	return false;
}

static const char*ps_property_name(enum power_supply_property property){
	if((size_t)property>=power_supply_property_names_count)return NULL;
	return power_supply_property_names[property];
}

static const char*ps_text(const char*const*table,size_t count,int value){
	return value>=0&&(size_t)value<count&&table[value]?table[value]:"Unknown";
}

static bool ps_is_string(enum power_supply_property property){
	switch(property){
		case POWER_SUPPLY_PROP_MANUFACTURER:
		case POWER_SUPPLY_PROP_MODEL_NAME:
		case POWER_SUPPLY_PROP_SERIAL_NUMBER:
			return true;
		default:return false;
	}
}

static bool ps_is_bool(enum power_supply_property property){
	switch(property){
		case POWER_SUPPLY_PROP_PRESENT:
		case POWER_SUPPLY_PROP_ONLINE:
		case POWER_SUPPLY_PROP_INPUT_SUSPEND:
			return true;
		default:return false;
	}
}

static const char*const*ps_enum_table(
	enum power_supply_property property,size_t*count
){
	switch(property){
		case POWER_SUPPLY_PROP_STATUS:
			*count=power_supply_status_text_count;
			return power_supply_status_text;
		case POWER_SUPPLY_PROP_CHARGE_TYPE:
			*count=power_supply_charge_type_text_count;
			return power_supply_charge_type_text;
		case POWER_SUPPLY_PROP_HEALTH:
			*count=power_supply_health_text_count;
			return power_supply_health_text;
		case POWER_SUPPLY_PROP_TECHNOLOGY:
			*count=power_supply_technology_text_count;
			return power_supply_technology_text;
		case POWER_SUPPLY_PROP_CAPACITY_LEVEL:
			*count=power_supply_capacity_level_text_count;
			return power_supply_capacity_level_text;
		case POWER_SUPPLY_PROP_USB_TYPE:
			*count=power_supply_usb_type_text_count;
			return power_supply_usb_type_text;
		default:*count=0;return NULL;
	}
}

static const char*ps_unit(enum power_supply_property property){
	switch(property){
		case POWER_SUPPLY_PROP_VOLTAGE_MAX:
		case POWER_SUPPLY_PROP_VOLTAGE_MIN:
		case POWER_SUPPLY_PROP_VOLTAGE_MAX_DESIGN:
		case POWER_SUPPLY_PROP_VOLTAGE_MIN_DESIGN:
		case POWER_SUPPLY_PROP_VOLTAGE_OCV:
		case POWER_SUPPLY_PROP_VOLTAGE_NOW:
		case POWER_SUPPLY_PROP_VOLTAGE_AVG:
		case POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE:
		case POWER_SUPPLY_PROP_CONSTANT_CHARGE_VOLTAGE_MAX:
		case POWER_SUPPLY_PROP_INPUT_VOLTAGE_LIMIT:
			return "uv";
		case POWER_SUPPLY_PROP_CURRENT_MAX:
		case POWER_SUPPLY_PROP_CURRENT_NOW:
		case POWER_SUPPLY_PROP_CURRENT_AVG:
		case POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT:
		case POWER_SUPPLY_PROP_CONSTANT_CHARGE_CURRENT_MAX:
		case POWER_SUPPLY_PROP_INPUT_CURRENT_LIMIT:
		case POWER_SUPPLY_PROP_CHARGE_TERM_CURRENT:
			return "ua";
		case POWER_SUPPLY_PROP_POWER_NOW:
		case POWER_SUPPLY_PROP_POWER_AVG:
		case POWER_SUPPLY_PROP_ENERGY_FULL_DESIGN:
		case POWER_SUPPLY_PROP_ENERGY_FULL:
		case POWER_SUPPLY_PROP_ENERGY_EMPTY:
		case POWER_SUPPLY_PROP_ENERGY_NOW:
			return "uw";
		case POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN:
		case POWER_SUPPLY_PROP_CHARGE_EMPTY_DESIGN:
		case POWER_SUPPLY_PROP_CHARGE_FULL:
		case POWER_SUPPLY_PROP_CHARGE_EMPTY:
		case POWER_SUPPLY_PROP_CHARGE_NOW:
		case POWER_SUPPLY_PROP_CHARGE_COUNTER:
			return "uah";
		case POWER_SUPPLY_PROP_CAPACITY:
		case POWER_SUPPLY_PROP_STATE_OF_HEALTH:
			return "percent";
		case POWER_SUPPLY_PROP_TEMP:return "mc";
		case POWER_SUPPLY_PROP_TIME_TO_EMPTY_NOW:
		case POWER_SUPPLY_PROP_TIME_TO_EMPTY_AVG:
		case POWER_SUPPLY_PROP_TIME_TO_FULL_NOW:
		case POWER_SUPPLY_PROP_TIME_TO_FULL_AVG:
			return "s";
		case POWER_SUPPLY_PROP_CYCLE_COUNT:return "count";
		case POWER_SUPPLY_PROP_INTERNAL_RESISTANCE:return "uohm";
		case POWER_SUPPLY_PROP_MANUFACTURE_YEAR:return "year";
		case POWER_SUPPLY_PROP_MANUFACTURE_MONTH:return "month";
		case POWER_SUPPLY_PROP_MANUFACTURE_DAY:return "day";
		default:return "none";
	}
}

static int ps_get_string(power_supply*psy,enum power_supply_property property,
	const char**out){
	union power_supply_propval value={0};
	int r;
	*out=NULL;
	if(!ps_has_property(psy,property))return 0;
	if((r=power_supply_get_property(psy,property,&value)))return r;
	*out=value.strval;
	return 0;
}

static int ps_info_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	struct ps_object*object=priv;
	const char*manufacturer=NULL,*model=NULL,*serial=NULL;
	power_supply*psy=object->psy;
	(void)read;
	(void)ps_get_string(psy,POWER_SUPPLY_PROP_MANUFACTURER,&manufacturer);
	(void)ps_get_string(psy,POWER_SUPPLY_PROP_MODEL_NAME,&model);
	(void)ps_get_string(psy,POWER_SUPPLY_PROP_SERIAL_NUMBER,&serial);
	ipcbus_write_map_begin(w);
	ipcbus_write_key(w,"name");ipcbus_write_string(w,psy->desc->name);
	ipcbus_write_key(w,"type");ipcbus_write_string(w,ps_text(
		power_supply_type_text,power_supply_type_text_count,
		(int)psy->desc->type));
	ipcbus_write_key(w,"manufacturer");
	if(manufacturer)ipcbus_write_string(w,manufacturer);
	else ipcbus_write_null(w);
	ipcbus_write_key(w,"model");
	if(model)ipcbus_write_string(w,model);else ipcbus_write_null(w);
	ipcbus_write_key(w,"serial");
	if(serial)ipcbus_write_string(w,serial);else ipcbus_write_null(w);
	ipcbus_write_map_end(w);
	return w->error;
}

static int ps_fields_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	struct ps_object*object=priv;
	power_supply*psy=object->psy;
	(void)read;
	ipcbus_write_map_begin(w);
	for(size_t i=0;i<psy->desc->num_properties;i++){
		enum power_supply_property property=psy->desc->properties[i];
		const char*name=ps_property_name(property);
		const char*const*table;
		size_t count;
		int writable;
		if(!name)continue;
		table=ps_enum_table(property,&count);
		writable=power_supply_property_is_writeable(psy,property);
		ipcbus_write_key(w,name);
		ipcbus_write_map_begin(w);
		ipcbus_write_key(w,"type");
		if(ps_is_string(property))ipcbus_write_string(w,"string");
		else if(ps_is_bool(property))ipcbus_write_string(w,"bool");
		else if(table)ipcbus_write_string(w,"enum");
		else ipcbus_write_string(w,"integer");
		ipcbus_write_key(w,"unit");ipcbus_write_string(w,ps_unit(property));
		ipcbus_write_key(w,"writable");ipcbus_write_bool(w,writable>0);
		ipcbus_write_key(w,"min");ipcbus_write_null(w);
		ipcbus_write_key(w,"max");ipcbus_write_null(w);
		ipcbus_write_key(w,"enum");
		if(table){
			ipcbus_write_array_begin(w);
			for(size_t n=0;n<count;n++)
				if(table[n])ipcbus_write_string(w,table[n]);
			ipcbus_write_array_end(w);
		}else ipcbus_write_null(w);
		ipcbus_write_map_end(w);
	}
	ipcbus_write_map_end(w);
	return w->error;
}

static int ps_get_value(power_supply*psy,enum power_supply_property property,
	union power_supply_propval*value){
	memzero(value,sizeof(*value));
	if(!ps_has_property(psy,property))return ENOTSUP;
	return power_supply_get_property(psy,property,value);
}

static void ps_write_value(ipcbus_writer*w,power_supply*psy,
	enum power_supply_property property){
	union power_supply_propval value;
	const char*const*table;
	const char*text;
	size_t count;
	int r=ps_get_value(psy,property,&value);
	if(r){ipcbus_write_null(w);return;}
	table=ps_enum_table(property,&count);
	if(ps_is_string(property)){
		if(value.strval)ipcbus_write_string(w,value.strval);
		else ipcbus_write_null(w);
	}else if(ps_is_bool(property))
		ipcbus_write_bool(w,value.intval!=0);
	else if(table){
		text=ps_text(table,count,value.intval);
		ipcbus_write_string(w,text);
	}else if(property==POWER_SUPPLY_PROP_TEMP)
		ipcbus_write_int(w,(int64_t)value.intval*100);
	else ipcbus_write_int(w,value.intval);
}

static int ps_values_write(ipcbus_writer*w,power_supply*psy){
	ipcbus_write_map_begin(w);
	for(size_t i=0;i<psy->desc->num_properties;i++){
		enum power_supply_property property=psy->desc->properties[i];
		const char*name=ps_property_name(property);
		if(!name)continue;
		ipcbus_write_key(w,name);
		ps_write_value(w,psy,property);
	}
	ipcbus_write_map_end(w);
	return w->error;
}

static int ps_values_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	struct ps_object*object=priv;
	(void)read;
	return ps_values_write(w,object->psy);
}

static int ps_sample_ns_read(ipcbus_writer*w,const ipcbus_kread*read,void*priv){
	uint64_t ns=system_sample_ns();
	(void)read;(void)priv;
	return ipcbus_write_int(w,MIN(ns,(uint64_t)INT64_MAX));
}

static int ps_parse_enum(const char*const*table,size_t count,const char*text,
	int*out){
	for(size_t i=0;i<count;i++)
		if(table[i]&&!strcmp(table[i],text)){*out=(int)i;return 0;}
	return EINVAL;
}

static int ps_review_value(power_supply*psy,enum power_supply_property property,
	ipcbus_view value,union power_supply_propval*out){
	const char*const*table;
	const char*text;
	size_t count;
	int64_t number;
	(void)psy;
	memzero(out,sizeof(*out));
	table=ps_enum_table(property,&count);
	if(ps_is_string(property)){
		if(value.at&&ipcbus_view_type(value)==IPCBUS_TYPE_NULL)return EINVAL;
		if(!(text=ipcbus_view_string(value,NULL)))return EINVAL;
		out->strval=text;
		return 0;
	}
	if(ps_is_bool(property)){
		bool flag;
		if(!ipcbus_view_bool(value,&flag))return EINVAL;
		out->intval=flag?1:0;
		return 0;
	}
	if(table){
		if(!(text=ipcbus_view_string(value,NULL)))return EINVAL;
		return ps_parse_enum(table,count,text,&out->intval);
	}
	if(!ipcbus_view_int(value,&number)||number<INT_MIN||number>INT_MAX)
		return ERANGE;
	if(property==POWER_SUPPLY_PROP_TEMP){
		if(number%100)return ERANGE;
		number/=100;
		if(number<INT_MIN||number>INT_MAX)return ERANGE;
	}
	out->intval=(int)number;
	return 0;
}

static int ps_values_review(ipcbus_kproperty*prop,ipcbus_view value,
	const ipcbus_sender*sender,
	void*priv){
	struct ps_object*object=priv;
	union power_supply_propval requested={0};
	enum power_supply_property property=POWER_SUPPLY_PROP_STATUS;
	const char*key;
	bool found=false;
	size_t count;
	int r;
	(void)prop;(void)sender;
	if(!value.at||ipcbus_view_type(value)!=IPCBUS_TYPE_MAP)return -EINVAL;
	count=ipcbus_view_count(value);
	if(!count)return -EINVAL;
	if(count>1)return -EOPNOTSUPP;
	key=ipcbus_view_key_at(value,0,NULL);
	if(!key)return -EINVAL;
	for(size_t i=0;i<object->psy->desc->num_properties;i++){
		enum power_supply_property candidate=object->psy->desc->properties[i];
		const char*name=ps_property_name(candidate);
		if(name&&!strcmp(name,key)){
			property=candidate,found=true;
			break;
		}
	}
	if(!found)return -EACCES;
	if((r=power_supply_property_is_writeable(object->psy,property))<0)
		return -r;
	if(!r)return -EACCES;
	if((r=ps_review_value(object->psy,property,ipcbus_view_at(value,0),
	   &requested)))return -r;
	if((r=power_supply_set_property(object->psy,property,&requested)))return -r;
	power_supply_changed(object->psy);
	return 0;
}

static int ps_root_prepare(void){
	int r=0;
	mutex_lock_uninterruptible(&ps_lock);
	if(!ps_root_ready){
		if(!(r=ipcbus_collection_init_system(&ps_root,PS_BUS_PATH)))
			ps_root_ready=true;
	}
	mutex_unlock(&ps_lock);
	return r;
}

REGISTER_IPCBUS_NAMESPACE(power_supplies,PS_BUS_PATH,ps_root_prepare);

static void ps_send_changed(struct ps_object*object){
	ipcbus_writer w;
	const void*data;
	size_t length;
	uintn_t flags=spinlock_lock_irqsave(&object->ref_lock);
	object->pending=false;
	spinlock_unlock_irqrestore(&object->ref_lock,flags);
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"sequence");
	ipcbus_write_int(&w,MIN(__atomic_add_fetch(&object->sequence,1,
		__ATOMIC_ACQ_REL),(uint64_t)INT64_MAX));
	ipcbus_write_key(&w,"monotonic_ns");
	ipcbus_write_int(&w,MIN(system_sample_ns(),(uint64_t)INT64_MAX));
	ipcbus_write_key(&w,"values");
	(void)ps_values_write(&w,object->psy);
	ipcbus_write_map_end(&w);
	if(!w.error&&!ipcbus_writer_finish(&w,&data,&length)&&object->changed)
		(void)ipcbus_kchannel_send(object->changed,data,length);
	ipcbus_writer_fini(&w);
}

static void ps_changed_work(work_struct*work){
	struct ps_object*object=container_of_work(work,struct ps_object,
		changed_work);
	ps_send_changed(object);
}

void power_supply_ipcbus_changed(power_supply*psy){
	struct ps_object*object=ps_get(psy);
	if(!object)return;
	uintn_t flags=spinlock_lock_irqsave(&object->ref_lock);
	if(!object->removed&&!object->pending){
		object->pending=true;
		if(!schedule_work(&object->changed_work))object->pending=false;
	}
	spinlock_unlock_irqrestore(&object->ref_lock,flags);
	ps_put(object);
}

static void ps_members_destroy(struct ps_object*object){
	ipcbus_kchannel_destroy(object->changed);object->changed=NULL;
	ipcbus_kproperty_destroy(object->sample_ns);object->sample_ns=NULL;
	ipcbus_kproperty_destroy(object->values);object->values=NULL;
	ipcbus_kproperty_destroy(object->fields);object->fields=NULL;
	ipcbus_kproperty_destroy(object->info);object->info=NULL;
}

void power_supply_ipcbus_register(power_supply*psy){
	struct ps_object*object=NULL;
	int r=0;
	char base[PS_PATH_MAX];
	if(!psy||!psy->dev||!psy->dev->id[0])return;
	if(psy->ipcbus)return;
	if((r=ps_root_prepare()))goto fail;
	if((r=kobject_bus_path(base,sizeof(base),PS_BUS_PATH,psy->desc->name)))
		goto fail;
	if(!(object=zalloc(sizeof(*object)))){r=ENOMEM;goto fail;}
	object->psy=psy;
	object->refs=1;
	spinlock_init(&object->ref_lock);
	object->refs_wait=wait_queue_initiator("power-supply-ipcbus-refs");
	INIT_WORK(&object->changed_work,ps_changed_work);
	if(snprintf(object->path,sizeof(object->path),"%s",base)>=
	   (int)sizeof(object->path)){r=ENAMETOOLONG;goto fail;}
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Info",
		IPCBUS_PROP_READONLY,IPCBUS_SYSTEM_ONLY|0444,NULL,ps_info_read,object,
		&object->info);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Fields",
		IPCBUS_PROP_READONLY,0444,NULL,ps_fields_read,object,
		&object->fields);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"Values",
		IPCBUS_PROP_REVIEW,IPCBUS_SYSTEM_ONLY|0644,ps_values_review,ps_values_read,object,
		&object->values);
	if(!r)r=ipcbus_kproperty_create_lazy(object->path,"SampleNs",
		IPCBUS_PROP_READONLY,0444,NULL,ps_sample_ns_read,object,
		&object->sample_ns);
	if(!r)r=ipcbus_kchannel_create_mode(object->path,"Changed",IPCBUS_SYSTEM_ONLY|0444,
		&object->changed);
	if(r)goto fail;
	if((r=ipcbus_collection_add(&ps_root,object->path,1)))goto fail;
	__atomic_store_n(&psy->ipcbus,object,__ATOMIC_RELEASE);
	return;
fail:
	if(object){
		if(object->path[0])ipcbus_collection_remove(&ps_root,object->path);
		ps_members_destroy(object);
		free(object);
	}
	if(r)log_warn("power supply ipcbus: cannot publish %s: %s",
		psy->desc->name,strerror(r));
}

void power_supply_ipcbus_unregister(power_supply*psy){
	struct ps_object*object;
	uintn_t flags;
	if(!psy)return;
	flags=spinlock_lock_irqsave(&ps_publish_lock);
	object=__atomic_exchange_n(&psy->ipcbus,NULL,__ATOMIC_ACQ_REL);
	if(!object){
		spinlock_unlock_irqrestore(&ps_publish_lock,flags);
		return;
	}
	spinlock_lock(&object->ref_lock);
	object->removed=true;
	spinlock_unlock(&object->ref_lock);
	spinlock_unlock_irqrestore(&ps_publish_lock,flags);
	ipcbus_collection_remove(&ps_root,object->path);
	(void)cancel_work_sync(&object->changed_work);
	ps_ref_test(PS_TEST_UNREGISTER);
	flags=spinlock_lock_irqsave(&object->ref_lock);
	while(object->refs>1)
		(void)wait_queue_wait_guarded_irqsave_uninterruptible(&object->refs_wait,
			&object->ref_lock,&flags);
	spinlock_unlock_irqrestore(&object->ref_lock,flags);
	ps_members_destroy(object);
	free(object);
}
