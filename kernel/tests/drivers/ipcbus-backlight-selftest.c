/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define TAG "ipcbus-backlight-test"
#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/fs/filesystem.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/mm/vma.h>
#include<kernel/interaction/display/backlight.h>
#include<kernel/tests/selftest.h>
#include<kernel/tests/ipcbus-wait.h>
#include"../../ipc/ipcbus/ipcbus-private.h"
#include"../../drivers/interaction/display/qcom/qcom-dsi/qcom-dsi-host.h"

extern backlight_scale aw99706_test_scale(void);
extern backlight_scale ktz8866_test_scale(void);

static unsigned passed,failed;
static uint8_t property_value[8192];

static bool check(bool good,const char*message){
	if(good)passed++;
	else{failed++;log_error("FAIL: %s",message);}
	return good;
}

static int get(const char*path,const char*name,ipcbus_view*out){
	size_t length;
	int r=ipcbus_kproperty_get(path,name,property_value,
		sizeof(property_value),&length,NULL);
	if(r)return r;
	*out=ipcbus_view_root(property_value,length,NULL);
	return 0;
}

static unsigned mock_value=40;
static unsigned mock_sets;
static unsigned mock_status_calls;
static int mock_update_fail;

static int mock_set(backlight_device*backlight,unsigned brightness){
	(void)backlight;
	mock_sets++;
	mock_value=brightness;
	return 0;
}

static int mock_get(backlight_device*backlight,unsigned*brightness){
	(void)backlight;
	*brightness=mock_value;
	return 0;
}

static int mock_update_status(backlight_device*backlight){
	mock_status_calls++;
	if(mock_update_fail)return mock_update_fail;
	return mock_set(backlight,backlight->enabled&&!backlight->bl_power?
		backlight->brightness:0);
}

static const backlight_ops mock_ops={.set_brightness=mock_set,
	.get_brightness=mock_get,.update_status=mock_update_status};

static device mock_device={.id="ipcbus-test-backlight"};
static backlight_device mock={.name="ipcbus-test",
	.dev=&mock_device,.ops=&mock_ops,.type=BACKLIGHT_PLATFORM,
	.brightness=40,.max_brightness=100,.scale=BACKLIGHT_SCALE_LINEAR};

static uint8_t page_data[8192];
static uint64_t dt_storage[256];
static fdt tree=dt_storage;
static device wled_device={.id="ipcbus-test-wled"},panel_device={.id="ipcbus-test-panel"};
static device dsi_device={.id="ipcbus-test-dsi"};
static const display_panel_ops panel_ops={0};
static display_panel panel={.dev=&panel_device,.ops=&panel_ops};
static backlight_device wled={.name="test-wled",.dev=&wled_device,.ops=&mock_ops,.max_brightness=255};
static qcom_dsi dsi={.dev=&dsi_device,.downstream_active=true};

static bool setup_nodes(void){
	int n;
	if(fdt_create_empty_tree(tree,sizeof(dt_storage)))return false;
	if((n=fdt_add_subnode(tree,0,"direct"))<0||fdt_setprop_u32(tree,n,"phandle",1))return false;
	if((n=fdt_add_subnode(tree,0,"panel"))<0||fdt_setprop_u32(tree,n,"backlight",1))return false;
	if((n=fdt_add_subnode(tree,0,"inner"))<0||fdt_setprop_string(tree,n,"linux,default-trigger","bkl-trigger"))return false;
	if((n=fdt_add_subnode(tree,0,"wrapped-panel"))<0||fdt_setprop_string(tree,n,"qcom,mdss-dsi-bl-pmic-control-type","bl_ctrl_wled"))return false;
	mock_device.of=(of_node){.fdt=&tree,.node=fdt_path_offset(tree,"/direct")};
	panel_device.of=(of_node){.fdt=&tree,.node=fdt_path_offset(tree,"/panel")};
	wled_device.of=(of_node){.fdt=&tree,.node=fdt_path_offset(tree,"/inner")};
	dsi.downstream_panel=(of_node){.fdt=&tree,.node=fdt_path_offset(tree,"/wrapped-panel")};
	return true;
}

/* Discover the test provider by class name, never by predicting its instance. */
static int64_t discover(ipcbus_kconn*conn,const char*name,char path[160]){
	ipcbus_view entries,info;
	size_t length;
	int status=0;
	if(selftest_wait_call(conn,"/kernel/display/backlight","ListPage",NULL,0,page_data,sizeof(page_data),&length,&status,0)||status)return 0;
	entries=ipcbus_view_get(ipcbus_view_root(page_data,length,NULL),"entries");
	for(size_t i=0;i<ipcbus_view_count(entries);i++){
		ipcbus_view entry=ipcbus_view_at(entries,i);
		const char*p=ipcbus_view_string(ipcbus_view_get(entry,"path"),NULL),*found;
		int64_t instance;
		if(!p||strlen(p)>=160||get(p,"Info",&info))continue;
		found=ipcbus_view_string(ipcbus_view_get(info,"name"),NULL);
		if(!found||strcmp(found,name)||!ipcbus_view_int(ipcbus_view_get(entry,"instance"),&instance))continue;
		strcpy(path,p);
		return instance;
	}
	return 0;
}

static bool panel_output(const char*path,bool expected){
	ipcbus_view info;
	bool marked;
	return !get(path,"Info",&info)&&ipcbus_view_bool(ipcbus_view_get(info,"panel_output"),&marked)&&marked==expected;
}

static bool class_modes(ipcbus_kconn*conn,const char*path){
	ipcbus_writer w;
	const void*data;
	size_t length;
	int status=0,r;
	bool info=false,brightness=false;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"prefix");
	ipcbus_write_string(&w,path);
	ipcbus_write_map_end(&w);
	r=ipcbus_writer_finish(&w,&data,&length);
	if(!r)r=selftest_wait_call(conn,"/bus","ListPage",data,length,page_data,sizeof(page_data),&length,&status,0);
	ipcbus_writer_fini(&w);
	if(r||status<0)return false;
	ipcbus_view rows=ipcbus_view_get(ipcbus_view_root(page_data,length,NULL),"entries");
	for(size_t i=0;i<ipcbus_view_count(rows);i++){
		ipcbus_view row=ipcbus_view_at(rows,i);
		const char*p=ipcbus_view_string(ipcbus_view_get(row,"path"),NULL);
		const char*name=ipcbus_view_string(ipcbus_view_get(row,"name"),NULL);
		int64_t mode;
		if(!p||strcmp(p,path)||!name||!ipcbus_view_int(ipcbus_view_get(row,"mode"),&mode))continue;
		if(!strcmp(name,"Info"))info=mode==0444;
		if(!strcmp(name,"Brightness"))brightness=mode==0664;
	}
	return info&&brightness;
}

static int64_t generation(void){
	ipcbus_view view;
	int64_t result;
	if(get("/kernel/display/backlight","Generation",&view)||!ipcbus_view_int(view,&result))return -1;
	return result;
}

/* Exercise the named property SET path with the same credentials and stamp as the syscall. */
static int set_wire(ipcbus_kconn*conn,const char*path,ipcbus_writer*w){
	ipcbus_property*prop;
	ipcbus_pvalue*proposal;
	ipcbus_sender who;
	perm_cred cred;
	task*self=task_current();
	const perm_cred*saved_override=self?self->perm_override:NULL;
	ipcbus_src src={0};
	uint64_t version;
	int32_t status;
	int r=w->error;
	if(!r)r=ipcbus_writer_finish(w,&src.kptr,&src.len);
	if(r)return r;
	if((r=ipcbus_property_lookup(path,"Brightness",NULL,0,&prop,NULL)))return r;
	ipcbus_sender_current(&who,conn);
	perm_cred_task(&cred,self);
	cred.kernel=false;
	cred.uid=who.uid;
	cred.gid=who.gid;
	cred.ruid=who.ruid;
	cred.rgid=self?self->gid:0;
	cred.bus=who.bus;
	if(self)self->perm_override=&cred;
	if(!(r=ipcbus_pvalue_new(&src,&who,&proposal)))
		r=ipcbus_property_write(prop,proposal,false,&cred,conn,0,&status,&version);
	if(self)self->perm_override=saved_override;
	ipcbus_property_put(prop);
	return r;
}

static int write_brightness(ipcbus_kconn*conn,const char*path,int64_t value){
	ipcbus_writer w;
	int r;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_int(&w,value);
	r=set_wire(conn,path,&w);
	ipcbus_writer_fini(&w);
	return r;
}

static bool read_level(ipcbus_kconn*conn,const char*path,unsigned level){
	ipcbus_pvalue*v;
	perm_cred cred;
	task*self=task_current();
	int64_t got;
	bool ok;
	perm_cred_task(&cred,self);
	cred.kernel=false;
	if(self){
		cred.uid=self->euid;
		cred.gid=self->egid;
		cred.ruid=self->uid;
		cred.rgid=self->gid;
	}
	cred.bus=conn->id;
	if(ipcbus_property_lookup(path,"Brightness",&cred,PERM_READ,NULL,&v))return false;
	ok=ipcbus_view_int(ipcbus_view_root(v->data,v->len,NULL),&got)&&got==level;
	ipcbus_pvalue_put(v);
	return ok;
}

static void writer_access(const char*path,ipcbus_kconn*conn,uid_t host_uid,bool allowed,const char*label){
	task*t=task_current();
	uid_t saved=t->euid;
	unsigned sets=mock_sets,previous=mock_value,next=previous==51?52:51;
	int r;
	t->euid=host_uid;
	bool readable=conn&&read_level(conn,path,previous);
	r=write_brightness(conn,path,next);
	t->euid=saved;
	if(conn)check(readable,"reader sees current Brightness on its own bus");
	check(r==(allowed?0:EACCES),label);
	check(mock_sets==sets+(allowed?1U:0U)&&mock_value==(allowed?next:previous),
		"only an authorized write changes hardware and calls the setter once");
}

static void check_writers(const char*path,ipcbus_kconn*first,ipcbus_kconn*second){
	task*t=task_current();
	ipcbus_property*fixture;
	ipcbus_writer w;
	uid_t saved=t->euid;
	uint8_t saved_role=t->aux_role;
	char saved_unit[sizeof(t->aux_role_unit)];
	unsigned sets,previous;
	strlcpy(saved_unit,t->aux_role_unit,sizeof(saved_unit));
	check(first->id&&second->id&&first->id!=second->id,"use two distinct live bus identities");
	writer_access(path,first,0,true,"host root can set Brightness");
	writer_access(path,second,1000,false,"ordinary reader on another bus cannot write");
	writer_access(path,first,1000,false,"an unprivileged task cannot inherit an earlier root writer's rights on the same bus");
	/* Fixture: namespace uid 0 maps to host uid 100000. CLONE_NEWUSER is disabled on this base. */
	writer_access(path,second,100000,false,"namespace-local root with a nonzero host uid cannot write");
	writer_access(path,second,0,true,"host root can write on a different live bus");
	writer_access(path,NULL,0,false,"root without a stamped bus cannot write");
	/* Give a synthetic DAC owner write permission; the independent host-uid check must still refuse. */
	if(check(!ipcbus_property_lookup(path,"Brightness",NULL,0,&fixture,NULL),"hold the mock property for the DAC control")){
		if(check(!ipcbus_kproperty_set_perm(fixture,100000,0,0644,NULL,0),"assign the mock DAC owner")){
			writer_access(path,second,100000,false,"DAC ownership cannot authorize a non-root host stamp");
			check(!ipcbus_kproperty_set_perm(fixture,0,0,0644,NULL,0),"restore the mock DAC owner");
		}
		ipcbus_property_put(fixture);
	}
	sets=mock_sets,previous=mock_value;
	t->euid=0;
	t->aux_role=AUX_ROLE_NONE;
	t->aux_role_unit[0]=0;
	int r=write_brightness(first,path,previous==51?52:51);
	t->euid=saved;
	check(r==EACCES&&mock_sets==sets&&mock_value==previous,
		"a role-less system caller is refused before the Brightness review");
	t->aux_role=saved_role;
	strlcpy(t->aux_role_unit,saved_unit,sizeof(t->aux_role_unit));
	sets=mock_sets,previous=mock_value;
	ipcbus_writer_init(&w,NULL,0);
	ipcbus_write_map_begin(&w);
	ipcbus_write_key(&w,"uid");ipcbus_write_int(&w,0);
	ipcbus_write_key(&w,"bus");ipcbus_write_int(&w,first->id);
	ipcbus_write_key(&w,"role");ipcbus_write_int(&w,AUX_ROLE_ADMIN);
	ipcbus_write_map_end(&w);
	t->euid=1000;
	int r=set_wire(second,path,&w);
	t->euid=saved;
	ipcbus_writer_fini(&w);
	check(r==EACCES&&mock_sets==sets&&mock_value==previous,"payload identity claims grant no setter access");
}

static int recv_changed(ipcbus_kconn*conn,unsigned*brightness){
	struct ipcbus_recv_ent ent;
	size_t got=0;
	int r;
	for(unsigned attempt=0;attempt<6;attempt++){
		r=selftest_wait_recv(conn,NULL,0,&ent,1,&got);
		if(r)return r;
		if(!got)return ETIMEDOUT;
		if(ent.type!=IPCBUS_MSG_EVENT){
			if(ent.off!=IPCBUS_OFF_NONE){
				uint32_t handle=ent.handle;
				(void)ipcbus_kconn_recv(conn,&handle,1,NULL,0,0,&got);
			}
			continue;
		}
		ipcbus_view view=ipcbus_kconn_value(conn,&ent);
		int64_t number;
		if(brightness){
			r=ipcbus_view_int(ipcbus_view_get(view,"brightness"),&number)?0:EBADMSG;
			if(!r)*brightness=(unsigned)number;
		}else{
			const char*member=ipcbus_view_string(view,NULL);
			r=member&&!strcmp(member,"Generation")?0:EBADMSG;
		}
		if(ent.off!=IPCBUS_OFF_NONE){
			uint32_t handle=ent.handle;
			(void)ipcbus_kconn_recv(conn,&handle,1,NULL,0,0,&got);
		}
		return r;
	}
	return EAGAIN;
}

static int backlight_selftest(void){
	task*self=task_current();
	mm_struct*test_mm=NULL,*saved_mm=self?self->mm:NULL;
	const perm_cred*saved_override=self?self->perm_override:NULL;
	uint8_t saved_role=self?self->aux_role:AUX_ROLE_NONE;
	char saved_role_unit[64]={0};
	ipcbus_kconn*conn=NULL,*inventory=NULL;
	ipcbus_ksub*subscription=NULL,*changes=NULL;
	ipcbus_view value;
	file*file=NULL;
	char path[160],replacement[160],inner[160],outer[160],text[32];
	int64_t instance,next,before;
	const char*devpath;
	size_t done=0;
	int64_t number;
	unsigned brightness=0;
	passed=failed=mock_sets=0;
	mock.brightness=mock_value=40;
	if(self)strlcpy(saved_role_unit,self->aux_role_unit,
		sizeof(saved_role_unit));
	if(!check(self&&(test_mm=mm_new())!=NULL,
		"prepare a user credential context for reviewed writes"))goto out;
	self->mm=test_mm;
	self->aux_role=AUX_ROLE_SERVICE;
	strlcpy(self->aux_role_unit,"powerd",sizeof(self->aux_role_unit));
	if(!check(setup_nodes(),"create panel phandle and wrapped WLED fixtures"))goto out;
	if(!check(!ipcbus_kconn_create(0,&conn),"create a bus connection"))goto out;
	if(!check(!backlight_device_register(&mock),
	   "register a synthetic backlight"))goto out;
	instance=discover(conn,mock.name,path);
	if(!check(instance>0,"discover the registered provider by class name"))goto out;
	check(class_modes(conn,path),"Info is public and Brightness keeps its group write mode");
	check(!get(path,"Device",&value)&&(devpath=ipcbus_view_string(value,NULL))&&
		!strcmp(devpath,"/kernel/device/ipcbus-test-backlight"),"Device still identifies the physical provider");
	check(panel_output(path,false),"no panel consumer means panel_output=false");
	if(!check(!ipcbus_kconn_subscribe(conn,path,"Changed",0,&subscription),"subscribe before attaching panel"))goto out;
	if(!check(!ipcbus_kconn_create(0,&inventory),"create collection observer"))goto out;
	if(!check(!ipcbus_kconn_subscribe(inventory,"/kernel/display/backlight","Changed",0,&changes),"subscribe to collection changes"))goto out;
	before=generation();
	if(!check(!display_panel_register(&panel),"attach the panel through its backlight phandle"))goto out;
	check(panel.backlight==&mock,"direct consumer holds the referenced provider");
	check(before>0&&generation()>before,"attaching invalidates collection discovery");
	if(check(panel_output(path,true),"direct panel marks its provider")){
		check(!recv_changed(conn,&brightness),"panel attachment emits Changed");
		check(!recv_changed(inventory,NULL),"collection announces the changed generation");
	}
	if(!check(!backlight_device_register(&wled),"register inner WLED"))goto out;
	if(!check(!dsi_downstream_backlight_init(&dsi)&&dsi.wled==&wled,"attach downstream panel through WLED"))goto out;
	if(!check(discover(conn,wled.name,inner)>0&&discover(conn,dsi.backlight.name,outer)>0,"discover both layers of wrapped output"))goto out;
	check(panel_output(inner,false),"wrapped WLED is not a panel output");
	check(panel_output(outer,true)&&panel_output(path,true),"two panels expose their respective outer outputs");
	check(!get(outer,"ActualBrightness",&value)&&ipcbus_view_is_null(value),"no get operation means no actual readback");
	check(mock_sets==0,"registration and discovery do not drive either panel");
	before=generation();
	if(!check(!display_panel_unregister(&panel),"detach direct panel"))goto out;
	check(before>0&&generation()>before,"detaching invalidates collection discovery");
	if(check(panel_output(path,false),"detaching clears panel_output"))
		check(!recv_changed(conn,&brightness),"detachment emits Changed");
	check(!write_brightness(conn,path,39)&&mock_sets==0,"disabled brightness is remembered without a hardware write");
	check(!backlight_enable(&mock),"enable the synthetic backlight");
	check(mock_sets==1&&mock_value==39,"first enable applies the remembered level");
	if(!check(!get(path,"Info",&value),"read backlight Info"))goto out;
	check(ipcbus_view_int(ipcbus_view_get(value,"max_brightness"),
		&number)&&number==100,"Info reports the maximum step");
	check(!strcmp(ipcbus_view_string(ipcbus_view_get(value,"type"),NULL),"platform"),
		"Info reports the provider backlight type");
	check(aw99706_test_scale()==BACKLIGHT_SCALE_LINEAR,
		"AW99706 provider publishes linear scale");
	check(ktz8866_test_scale()==BACKLIGHT_SCALE_LINEAR,
		"KTZ8866 provider publishes linear scale");
	if(!check(!get(path,"Brightness",&value),"read backlight Brightness"))
		goto out;
	check(ipcbus_view_int(value,&number)&&number==39,
		"Brightness reports the current step");
	if(!check(!get(path,"ActualBrightness",&value),
	   "read backlight ActualBrightness"))goto out;
	check(ipcbus_view_int(value,&number)&&number==39,
		"ActualBrightness reports the hardware step");
	if(!check(!get(path,"Power",&value),"read backlight Power"))goto out;
	check(ipcbus_view_type(value)==IPCBUS_TYPE_STRING,
		"Power reports a state string");
	ipcbus_ksub_destroy(subscription);
	ipcbus_kconn_destroy(conn);
	subscription=NULL,conn=NULL;
	if(!check(!ipcbus_kconn_create(0,&conn),"create fresh change observer"))goto out;
	check(!ipcbus_kconn_subscribe(conn,path,"Changed",0,&subscription),
		"subscribe to backlight changes");
	check(!write_brightness(conn,path,70),"Brightness accepts a valid step");
	check(mock_sets>=1&&mock_value==70,
		"Brightness calls the existing setter");
	check(write_brightness(conn,path,101)==ERANGE,
		"Brightness rejects a step above the maximum");
	check(write_brightness(conn,path,-1)==ERANGE,
		"Brightness rejects a negative step");
	check(!recv_changed(conn,&brightness)&&brightness==70,
		"a brightness change publishes private state");
	if(!check(!file_open(NULL,&file,"/sys/class/backlight/ipcbus-test/brightness",
	   FILE_READ),"open the sysfs brightness view"))goto out;
	check(!file_read(file,text,sizeof(text)-1,&done)&&done>0,
		"read the sysfs brightness view");
	text[done]=0;
	check(strtoul(text,NULL,10)==70,"sysfs reports the same brightness");
	check((file_get_mode(file)&0777)==0664,"sysfs brightness remains group-writable");
	if(file){file_unref(file);file=NULL;}
	bool type_ok=!file_open(NULL,&file,"/sys/class/backlight/ipcbus-test/type",
		FILE_READ)&&!file_read(file,text,sizeof(text)-1,&done)&&done<sizeof(text);
	if(type_ok){
		text[done]=0;
		type_ok=!strcmp(text,"platform\n");
	}
	check(type_ok,"sysfs reports the provider backlight type");
	if(file){file_unref(file);file=NULL;}
	check(!file_open(NULL,&file,"/sys/class/backlight/ipcbus-test/brightness",
		FILE_READ|FILE_WRITE),"open the Linux brightness view");
	if(file){
		check(!file_write(file,"0x20\n",5,&done)&&mock.brightness==32&&
			mock_value==32,"brightness accepts Linux base-zero values");
		check(file_write(file," 32\n",4,&done)==EINVAL&&mock.brightness==32,
			"brightness rejects Linux leading whitespace");
		check(file_write(file,"18446744073709551616\n",
			sizeof("18446744073709551616\n")-1,&done)==ERANGE&&
			mock.brightness==32,"brightness reports Linux overflow");
		check(!file_write(file,"70\n",3,&done)&&mock.brightness==70&&
			mock_value==70,"brightness restores the reference step");
		file_unref(file),file=NULL;
	}
	check(!file_open(NULL,&file,"/sys/class/backlight/ipcbus-test/bl_power",
		FILE_READ|FILE_WRITE),"open the Linux bl_power view");
	if(file){
		mock_update_fail=EIO;
		check(file_write(file,"4\n",2,&done)==EIO&&mock.bl_power==0&&
			mock_value==70,"failed bl_power update restores the old power");
		mock_update_fail=0;
		check(!file_write(file,"4\n",2,&done)&&mock.bl_power==4&&
			mock_value==0,"bl_power update blanks the provider");
		file_unref(file),file=NULL;
	}
	check(!write_brightness(conn,path,70)&&mock.brightness==70&&mock_value==0,
		"brightness stays dark while bl_power is asserted");
	check(!file_open(NULL,&file,"/sys/class/backlight/ipcbus-test/bl_power",
		FILE_READ|FILE_WRITE),"reopen the Linux bl_power view");
	if(file){
		check(!file_write(file,"0\n",2,&done)&&mock.bl_power==0&&
			mock_value==70,"clearing bl_power restores the brightness");
		check(!file_write(file,"0x4\n",4,&done)&&mock.bl_power==4,
			"bl_power accepts Linux base-zero values");
		check(file_write(file," 0\n",3,&done)==EINVAL&&mock.bl_power==4,
			"bl_power rejects Linux leading whitespace");
		check(file_write(file,"18446744073709551616\n",
			sizeof("18446744073709551616\n")-1,&done)==ERANGE&&
			mock.bl_power==4,"bl_power reports Linux overflow");
		check(!file_write(file,"4294967296\n",
			sizeof("4294967296\n")-1,&done)&&mock.bl_power==0&&
			mock_value==70,"bl_power truncates an unsigned-long value like Linux");
		check(!file_write(file,"4294967295\n",
			sizeof("4294967295\n")-1,&done)&&mock.bl_power==-1,
			"bl_power stores Linux signed-int values");
		file_unref(file),file=NULL;
		check(!file_open(NULL,&file,"/sys/class/backlight/ipcbus-test/bl_power",
			FILE_READ|FILE_WRITE),"reopen bl_power after signed truncation");
		if(file){
			done=0;
			check(!file_read(file,text,sizeof(text)-1,&done)&&done==3&&
				!memcmp(text,"-1\n",3),
				"bl_power reads back as a signed Linux value");
			check(!file_write(file,"4\n",2,&done)&&mock.bl_power==4,
				"bl_power changes to a provider power value");
			mock_update_fail=EIO;
			check(!file_write(file,"4\n",2,&done)&&mock.bl_power==4,
				"same bl_power skips a failing provider update");
			mock_update_fail=0;
		}
		file_unref(file),file=NULL;
	}
	check(!backlight_disable(&mock)&&mock.bl_power==4,
		"disabling a backlight publishes Linux power off");
	check(!backlight_enable(&mock)&&mock.bl_power==0,
		"enabling a backlight publishes Linux power on");
	check(!file_open(NULL,&file,"/sys/class/backlight/ipcbus-test/scale",FILE_READ),
		"open the Linux scale view");
	if(file){
		done=0;
		check(!file_read(file,text,sizeof(text)-1,&done)&&done==7&&
			!memcmp(text,"linear\n",7),"scale reports the provider scale");
		file_unref(file),file=NULL;
	}
	check_writers(path,conn,inventory);
	check(!write_brightness(conn,path,70),"restore the original test brightness");
	check(!backlight_device_unregister(&mock),
		"unregister the synthetic backlight");
	check(get(path,"Info",&value)==ENOENT,
		"unregistering withdraws the object");
	check(file_open(NULL,&file,"/sys/class/backlight/ipcbus-test/brightness",
	   FILE_READ)!=0,"the sysfs brightness view is gone");
	if(!check(!backlight_device_register(&mock),"register the same class and device id again"))goto out;
	next=discover(conn,mock.name,replacement);
	if(!check(next>0,"discover the replacement provider"))goto out;
	check(next!=instance&&strcmp(path,replacement),"replacement has a new instance and a new path");
	check(write_brightness(conn,path,37)==ENOENT&&mock.brightness==70,"stale writer cannot change replacement brightness");
	check(!write_brightness(conn,replacement,36)&&mock.brightness==36,"replacement accepts writes at its own path");
out:
	if(changes)ipcbus_ksub_destroy(changes);
	if(inventory)ipcbus_kconn_destroy(inventory);
	if(file)file_unref(file);
	if(subscription)ipcbus_ksub_destroy(subscription);
	if(conn)ipcbus_kconn_destroy(conn);
	if(panel.registered)check(!display_panel_unregister(&panel),"release panel");
	if(dsi.backlight.registered)check(!dsi_downstream_backlight_release(&dsi),"release DSI output and inner reference");
	if(wled.registered)check(!backlight_device_unregister(&wled),"release WLED");
	if(mock.registered)check(!backlight_device_unregister(&mock),"release backlight");
	if(self){
		self->aux_role=saved_role;
		strlcpy(self->aux_role_unit,saved_role_unit,sizeof(self->aux_role_unit));
		self->perm_override=saved_override;
		self->mm=saved_mm;
	}
	if(test_mm)mm_unref(test_mm);
	log_info("IPCBUS backlight self test done: %u passed, %u failed",passed,
		failed);
	return failed?EIO:0;
}

REGISTER_DRIVER_SELFTEST(ipcbus_backlight_state,"ipcbus-backlight",
	"IPCBUS backlight state and reviewed writes",
	backlight_selftest,SELFTEST_DEFAULT);
