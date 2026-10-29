/*
 *
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 *
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * SPI controller, device and driver core
 *
 */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/connections/spi.h>

static spinlock spi_lock=spinlock_initiator;
static spi_controller*controllers;
static spi_device*devices;
static spi_driver*drivers;
static int next_bus_num;

static int first_dynamic_bus_num(spi_controller*ctlr){
	fdt tree=of_node_get_fdt(ctlr->of_node);
	const char*name;
	int aliases,property,highest=-1;
	if(!tree||(aliases=fdt_path_offset(tree,"/aliases"))<0)return 0;
	for(
		property=fdt_first_property_offset(tree,aliases);property>=0;
		property=fdt_next_property_offset(tree,property)
	){
		int id=0,length;
		if(!fdt_getprop_by_offset(tree,property,&name,&length)||length<=0||
			!name||strncmp(name,"spi",3)||!name[3])continue;
		for(size_t i=3;name[i];i++){
			if(name[i]<'0'||name[i]>'9'||id>INT_MAX/10){
				id=-1;
				break;
			}
			id=id*10+(name[i]-'0');
		}
		if(id>highest)highest=id;
	}
	return highest<0?0:highest+1;
}

static const spi_device_id*match_id(spi_driver*driver,spi_device*spi){
	const spi_device_id*id;
	if(!driver->id_table)return NULL;
	for(id=driver->id_table;id->name[0];id++)
		if(strcmp(id->name,spi->name)==0)return id;
	return NULL;
}

static const of_match*match_of(spi_driver*driver,spi_device*spi){
	int i,len;
	const char*compatible;
	const of_match*match;
	fdt tree=of_node_get_fdt(&spi->of_node);
	if(!tree||!driver->of_match_table)return NULL;
	for(i=0;(compatible=fdt_stringlist_get(tree,spi->of_node.node,"compatible",i,&len));i++){
		if(len<=0)continue;
		for(match=driver->of_match_table;match->compatible;match++)
			if(strlen(match->compatible)==(size_t)len&&strncmp(match->compatible,compatible,len)==0)return match;
	}
	return NULL;
}

static bool device_matches(spi_driver*driver,spi_device*spi,const spi_device_id**id,const of_match**of){
	*of=match_of(driver,spi);
	*id=match_id(driver,spi);
	return *of||*id;
}

static int bind_device(spi_device*spi){
	int r;
	spi_driver*driver;
	const of_match*of;
	const spi_device_id*id;
	spinlock_lock(&spi_lock);
	if(!spi->registered||spi->driver||spi->probing||!spi->controller||spi->controller->unregistering){
		spinlock_unlock(&spi_lock);
		return 0;
	}
	for(driver=drivers;driver;driver=driver->next)
		if(driver->registered&&device_matches(driver,spi,&id,&of))break;
	if(!driver){
		spinlock_unlock(&spi_lock);
		return 0;
	}
	spi->probing=true;
	spi->driver=driver;
	spi->id=id;
	spi->of_match=of;
	spinlock_unlock(&spi_lock);
	if(driver->probe)r=driver->probe(spi,id);
	else r=0;
	spinlock_lock(&spi_lock);
	spi->probing=false;
	spi->deferred=r==EPROBE_DEFER;
	if(r||!driver->registered){
		spi->driver=NULL;
		spi->id=NULL;
		spi->of_match=NULL;
	}
	spinlock_unlock(&spi_lock);
	return r;
}

static size_t retry_deferred_devices(void){
	size_t bound=0;
	for(spi_device*spi=devices;spi;spi=spi->next){
		if(!__atomic_load_n(&spi->deferred,__ATOMIC_ACQUIRE))continue;
		if(!bind_device(spi)&&spi->driver)bound++;
	}
	return bound;
}

/* Devices deferred on what a later probe brings up, such as the storage holding their firmware. */
REGISTER_DEFERRED_RETRY(spi,retry_deferred_devices);

static int unbind_device(spi_device*spi){
	spi_device*it;
	spi_driver*driver;
	int r;
	spinlock_lock(&spi_lock);
	for(it=devices;it&&it!=spi;it=it->next);
	if(!it||!spi->registered)r=ENOENT;
	else if(spi->probing)r=EBUSY;
	else{
		spi->probing=true;
		driver=spi->driver;
		r=0;
	}
	spinlock_unlock(&spi_lock);
	if(unlikely(r))return r;
	if(driver&&driver->remove)r=driver->remove(spi);
	else r=0;
	spinlock_lock(&spi_lock);
	spi->probing=false;
	if(!r){
		spi->driver=NULL;
		spi->id=NULL;
		spi->of_match=NULL;
	}
	spinlock_unlock(&spi_lock);
	return r;
}

static int validate_device(spi_device*spi){
	spi_controller*ctlr;
	uint8_t bits;
	if(unlikely(!spi||!(ctlr=spi->controller)||!spi->name[0]))return EINVAL;
	if(unlikely(!ctlr->registered||ctlr->unregistering))return EPROBE_DEFER;
	if(unlikely(spi->chip_select>=ctlr->num_chipselect))return EINVAL;
	if(unlikely(!spi->max_speed_hz))return EINVAL;
	if(unlikely(spi->mode&~SPI_MODE_MASK))return EINVAL;
	if(unlikely(spi->mode&~ctlr->mode_bits))return ENOTSUP;
	if(unlikely(ctlr->max_speed_hz&&spi->max_speed_hz>ctlr->max_speed_hz))return EINVAL;
	if(unlikely(ctlr->min_speed_hz&&spi->max_speed_hz<ctlr->min_speed_hz))return EINVAL;
	bits=spi->bits_per_word?:8;
	if(unlikely(bits>32||!bits||!(ctlr->bits_per_word_mask&SPI_BPW_MASK(bits))))
		return ENOTSUP;
	return 0;
}

int spi_setup(spi_device*spi){
	int r;
	spi_controller*ctlr;
	if(unlikely((r=validate_device(spi))!=0))RET(r);
	ctlr=spi->controller;
	if(unlikely((r=mutex_lock(&ctlr->bus_lock))!=0))return r;
	if(ctlr->ops->setup)r=ctlr->ops->setup(spi);
	else r=0;
	mutex_unlock(&ctlr->bus_lock);
	return r;
}

int spi_register_device(spi_device*spi){
	int r;
	spi_device*it;
	if(unlikely((r=validate_device(spi))!=0))RET(r);
	spinlock_lock(&spi_lock);
	for(it=devices;it;it=it->next)if(it==spi||(it->controller==spi->controller&&it->chip_select==spi->chip_select))break;
	spinlock_unlock(&spi_lock);
	if(it)RET(EEXIST);
	if(unlikely((r=spi_setup(spi))!=0))return r;
	spinlock_lock(&spi_lock);
	for(it=devices;it;it=it->next)if(it==spi||(it->controller==spi->controller&&it->chip_select==spi->chip_select))break;
	if(it){
		spinlock_unlock(&spi_lock);
		if(spi->controller->ops->cleanup)spi->controller->ops->cleanup(spi);
		RET(EEXIST);
	}
	spi->bits_per_word=spi->bits_per_word?:8;
	spi->next=devices;
	devices=spi;
	spi->registered=true;
	spinlock_unlock(&spi_lock);
	bind_device(spi);
	return 0;
}

int spi_unregister_device(spi_device*spi){
	spi_device**at;
	spi_controller*ctlr;
	bool allocated;
	int r;
	if(unlikely(!spi))RET(EINVAL);
	if(unlikely((r=unbind_device(spi))!=0))return r;
	spinlock_lock(&spi_lock);
	for(at=&devices;*at&&*at!=spi;at=&(*at)->next);
	if(!*at){
		spinlock_unlock(&spi_lock);
		RET(ENOENT);
	}
	ctlr=spi->controller;
	allocated=spi->allocated;
	*at=spi->next;
	spi->next=NULL;
	spi->registered=false;
	spi->driver=NULL;
	spi->id=NULL;
	spi->of_match=NULL;
	spinlock_unlock(&spi_lock);
	if(ctlr->ops->cleanup)ctlr->ops->cleanup(spi);
	if(allocated)free(spi);
	return 0;
}

int spi_register_driver(spi_driver*driver){
	spi_driver*it;
	spi_device*spi;
	if(unlikely(!driver||!driver->name[0]))RET(EINVAL);
	spinlock_lock(&spi_lock);
	for(it=drivers;it;it=it->next)
		if(it==driver||strcmp(it->name,driver->name)==0)break;
	if(it){
		spinlock_unlock(&spi_lock);
		RET(EEXIST);
	}
	driver->next=drivers;
	drivers=driver;
	driver->registered=true;
	spinlock_unlock(&spi_lock);
	for(spi=devices;spi;spi=spi->next)bind_device(spi);
	return 0;
}

int spi_unregister_driver(spi_driver*driver){
	spi_driver**at;
	spi_device*spi;
	int r=0;
	if(unlikely(!driver))RET(EINVAL);
	spinlock_lock(&spi_lock);
	for(at=&drivers;*at&&*at!=driver;at=&(*at)->next);
	if(!*at){
		spinlock_unlock(&spi_lock);
		RET(ENOENT);
	}
	driver->registered=false;
	spinlock_unlock(&spi_lock);
	for(;;){
		spinlock_lock(&spi_lock);
		for(spi=devices;spi&&spi->driver!=driver;spi=spi->next);
		if(spi&&spi->probing)r=EBUSY;
		else if(spi)spi->probing=true;
		spinlock_unlock(&spi_lock);
		if(!spi||r)break;
		if(driver->remove)r=driver->remove(spi);
		else r=0;
		spinlock_lock(&spi_lock);
		spi->probing=false;
		if(!r){
			spi->driver=NULL;
			spi->id=NULL;
			spi->of_match=NULL;
		}
		spinlock_unlock(&spi_lock);
		if(r)break;
	}
	if(unlikely(r)){
		spinlock_lock(&spi_lock);
		driver->registered=true;
		spinlock_unlock(&spi_lock);
		for(spi=devices;spi;spi=spi->next)bind_device(spi);
		return r;
	}
	spinlock_lock(&spi_lock);
	for(at=&drivers;*at&&*at!=driver;at=&(*at)->next);
	if(*at)*at=driver->next;
	driver->next=NULL;
	spinlock_unlock(&spi_lock);
	return 0;
}

spi_device*spi_find_device(spi_controller*ctlr,unsigned chip_select){
	spi_device*spi,*ret=NULL;
	spinlock_lock(&spi_lock);
	for(spi=devices;spi;spi=spi->next)if(spi->controller==ctlr&&spi->chip_select==chip_select){
		ret=spi;
		break;
	}
	spinlock_unlock(&spi_lock);
	return ret;
}

static spi_device*alloc_device(spi_controller*ctlr,const spi_board_info*info){
	spi_device*spi;
	if(unlikely(!ctlr||!info||!info->modalias[0]))EPRET(EINVAL);
	spi=zalloc(sizeof(*spi));
	if(unlikely(!spi))EPRET(ENOMEM);
	strncpy(spi->name,info->modalias,sizeof(spi->name)-1);
	spi->controller=ctlr;
	spi->chip_select=info->chip_select;
	spi->max_speed_hz=info->max_speed_hz;
	spi->mode=info->mode;
	spi->bits_per_word=info->bits_per_word?:8;
	spi->controller_data=info->controller_data;
	spi->allocated=true;
	return spi;
}

spi_device*spi_new_device(spi_controller*ctlr,const spi_board_info*info){
	int r;
	spi_device*spi;
	if(unlikely(!(spi=alloc_device(ctlr,info))))return NULL;
	if((r=spi_register_device(spi))!=0){
		free(spi);
		SETERR(r);
		return NULL;
	}
	return spi;
}

static int read_bus_width(fdt tree,int node,const char*property,uint32_t*width){
	int r=fdt_getprop_u32(tree,node,property,0,width);
	if(r== -FDT_ERR_NOTFOUND){
		*width=SPI_NBITS_SINGLE;
		return 0;
	}
	if(r<0)return EINVAL;
	if(*width!=SPI_NBITS_SINGLE&&*width!=SPI_NBITS_DUAL&&*width!=SPI_NBITS_QUAD&&*width!=SPI_NBITS_OCTAL)return EINVAL;
	return 0;
}

static int enumerate_children(spi_controller*ctlr){
	int off;
	uint32_t chip_select,max_speed,width,bits;
	const char*name;
	spi_device*spi;
	spi_board_info info;
	fdt tree;
	if(!ctlr->of_node||(tree=of_node_get_fdt(ctlr->of_node))==NULL)return 0;
	if((off=fdt_first_subnode(tree,ctlr->of_node->node))<0)return 0;
	do{
		int len=0,r;
		if(!fdt_is_enabled(tree,off))continue;
		memzero(&info,sizeof(info));
		if(fdt_getprop_u32(tree,off,"reg",0,&chip_select)<0||chip_select>=ctlr->num_chipselect)return EINVAL;
		r=fdt_getprop_u32(tree,off,"spi-max-frequency",0,&max_speed);
		if(r==-FDT_ERR_NOTFOUND)max_speed=ctlr->max_speed_hz;
		else if(r)return EINVAL;
		if(!max_speed)return EINVAL;
		name=fdt_stringlist_get(tree,off,"compatible",0,&len);
		if(!name||len<=0)name=fdt_get_name(tree,off,&len);
		if(!name||len<=0)return EINVAL;
		strncpy(info.modalias,name,MIN((size_t)len,sizeof(info.modalias)-1));
		info.max_speed_hz=max_speed;
		info.chip_select=chip_select;
		if(fdt_getprop(tree,off,"spi-cpha",NULL))info.mode|=SPI_CPHA;
		if(fdt_getprop(tree,off,"spi-cpol",NULL))info.mode|=SPI_CPOL;
		if(fdt_getprop(tree,off,"spi-cs-high",NULL))info.mode|=SPI_CS_HIGH;
		if(fdt_getprop(tree,off,"spi-3wire",NULL))info.mode|=SPI_3WIRE;
		if(fdt_getprop(tree,off,"spi-lsb-first",NULL))info.mode|=SPI_LSB_FIRST;
		if(fdt_getprop(tree,off,"spi-no-cs",NULL))info.mode|=SPI_NO_CS;
		if(fdt_getprop(tree,off,"spi-loopback",NULL))info.mode|=SPI_LOOP;
		if((r=read_bus_width(tree,off,"spi-tx-bus-width",&width))!=0)return r;
		if(width==SPI_NBITS_DUAL)info.mode|=SPI_TX_DUAL;
		else if(width==SPI_NBITS_QUAD)info.mode|=SPI_TX_QUAD;
		else if(width==SPI_NBITS_OCTAL)info.mode|=SPI_TX_OCTAL;
		if((r=read_bus_width(tree,off,"spi-rx-bus-width",&width))!=0)return r;
		if(width==SPI_NBITS_DUAL)info.mode|=SPI_RX_DUAL;
		else if(width==SPI_NBITS_QUAD)info.mode|=SPI_RX_QUAD;
		else if(width==SPI_NBITS_OCTAL)info.mode|=SPI_RX_OCTAL;
		r=fdt_getprop_u32(tree,off,"spi-bits-per-word",0,&bits);
		if(r==0){
			if(!bits||bits>32)return EINVAL;
			info.bits_per_word=(uint8_t)bits;
		}else if(r!= -FDT_ERR_NOTFOUND)return EINVAL;
		if(spi_find_device(ctlr,chip_select))continue;
		spi=alloc_device(ctlr,&info);
		if(unlikely(!spi))return errno?:EIO;
		spi->of_node.fdt=ctlr->of_node->fdt;
		spi->of_node.node=off;
		if((r=spi_register_device(spi))!=0){
			free(spi);
			return r;
		}
	}while((off=fdt_next_subnode(tree,off))>=0);
	return 0;
}

int spi_register_controller(spi_controller*ctlr){
	int first_dynamic,r;
	spi_controller*it;
	if(unlikely(!ctlr||!ctlr->name[0]||!ctlr->num_chipselect||!ctlr->ops||(!ctlr->ops->transfer_one&&!ctlr->ops->exec_mem_op)))
		RET(EINVAL);
	if(unlikely(ctlr->mode_bits&~SPI_MODE_MASK))RET(EINVAL);
	if(unlikely(ctlr->min_speed_hz&&ctlr->max_speed_hz&&ctlr->min_speed_hz>ctlr->max_speed_hz))RET(EINVAL);
	first_dynamic=ctlr->bus_num<0?first_dynamic_bus_num(ctlr):0;
	spinlock_lock(&spi_lock);
	if(ctlr->registered){
		spinlock_unlock(&spi_lock);
		RET(EALREADY);
	}
	for(it=controllers;it;it=it->next)if(it==ctlr||(ctlr->bus_num>=0&&it->bus_num==ctlr->bus_num))break;
	if(it){
		spinlock_unlock(&spi_lock);
		RET(EEXIST);
	}
	if(ctlr->bus_num<0){
		int id=MAX(next_bus_num,first_dynamic);
		for(;id<INT_MAX;id++){
			for(it=controllers;it&&it->bus_num!=id;it=it->next);
			if(!it)break;
		}
		if(id==INT_MAX){
			spinlock_unlock(&spi_lock);
			RET(EBUSY);
		}
		ctlr->bus_num=id;
	}
	if(ctlr->bus_num>=next_bus_num)next_bus_num=ctlr->bus_num+1;
	if(!ctlr->bits_per_word_mask)ctlr->bits_per_word_mask=SPI_BPW_MASK(8);
	mutex_init(&ctlr->bus_lock,ctlr->name);
	ctlr->next=controllers;
	controllers=ctlr;
	ctlr->registered=true;
	ctlr->unregistering=false;
	spinlock_unlock(&spi_lock);
	if(unlikely((r=enumerate_children(ctlr))!=0)){
		spi_unregister_controller(ctlr);
		return r;
	}
	return 0;
}

int spi_unregister_controller(spi_controller*ctlr){
	spi_controller**at;
	spi_device*spi,*detached=NULL,*next;
	int r=0;
	if(unlikely(!ctlr))RET(EINVAL);
	spinlock_lock(&spi_lock);
	for(at=&controllers;*at&&*at!=ctlr;at=&(*at)->next);
	for(spi=devices;spi;spi=spi->next)
		if(spi->controller==ctlr&&spi->probing)break;
	if(!*at||!ctlr->registered||ctlr->unregistering)r=ENOENT;
	else if(spi)r=EBUSY;
	else ctlr->unregistering=true;
	spinlock_unlock(&spi_lock);
	if(unlikely(r))return r;
	for(;;){
		spinlock_lock(&spi_lock);
		for(spi=devices;spi;spi=spi->next)
			if(spi->controller==ctlr&&spi->driver)break;
		spinlock_unlock(&spi_lock);
		if(!spi)break;
		if(unlikely((r=unbind_device(spi))!=0))goto rollback;
	}
	spinlock_lock(&spi_lock);
	for(at=&controllers;*at&&*at!=ctlr;at=&(*at)->next);
	if(!*at){
		spinlock_unlock(&spi_lock);
		RET(ENOENT);
	}
	for(spi_device**dp=&devices;*dp;){
		spi=*dp;
		if(spi->controller!=ctlr){
			dp=&spi->next;
			continue;
		}
		*dp=spi->next;
		spi->next=detached;
		detached=spi;
		spi->registered=false;
		spi->driver=NULL;
		spi->id=NULL;
		spi->of_match=NULL;
	}
	*at=ctlr->next;
	ctlr->next=NULL;
	ctlr->registered=false;
	ctlr->unregistering=false;
	spinlock_unlock(&spi_lock);
	for(spi=detached;spi;spi=next){
		next=spi->next;
		spi->next=NULL;
		if(ctlr->ops->cleanup)ctlr->ops->cleanup(spi);
		if(spi->allocated)free(spi);
	}
	return 0;
rollback:
	spinlock_lock(&spi_lock);
	ctlr->unregistering=false;
	spinlock_unlock(&spi_lock);
	for(spi=devices;spi;spi=spi->next)
		if(spi->controller==ctlr)(void)bind_device(spi);
	return r;
}
