/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * Reading the unit files, in esysmgr's format
 *
 * Each folder, from the least to the most important, may have a
 * units.yaml (or .yml, .json, .jsn) listing units under "units:", and a
 * units folder of one file a unit, named after it. A unit defined again
 * later replaces what came before; a file that is a link to /dev/null
 * masks the unit of that name. Next to a unit's file, NAME.d holds drop-ins
 * merged into it in name order. A folder NAME.KIND, KIND a dependency
 * such as wants or requires, holds files or links named after other
 * units, which is what enabling a unit makes.
 *
 * Every file is read and checked before anything changes: one error and
 * the units stay as they were. At boot there is nothing to stay, so a
 * file in error is logged and left out instead. A unit whose definition changed takes it
 * at once when it is down, else once it goes down; one no file defines
 * any more goes once it is down.
 */
#include<errno.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<unistd.h>
#include<sys/stat.h>
#include"esysmgr.h"

static const char*const unit_dirs[]={
	"/kifs/etc/esysmgr",
	"/run/esysmgr",
	"/usr/lib/esysmgr",
	"/usr/local/lib/esysmgr",
	"/etc/esysmgr",
};

static const char*const extensions[]={".yaml",".yml",".json",".jsn"};

// what goes into the units when one runs, built in so a system without files still boots
static const char builtin_units[]=
	"units:\n"
	"  - name: default\n"
	"    type: group\n"
	"    description: The system as it boots\n"
	"    requires: [base, system]\n"
	"    wants: [daemon, network, user]\n"
	"  - name: core\n"
	"    type: group\n"
	"    description: Services available during device probing\n"
	"  - name: kernel-boot\n"
	"    type: gate\n"
	"    requires: [core]\n"
	"    timeout: 30\n"
	"    gate: {path: /kernel/boot, property: State, value: completed}\n"
	"  - name: base\n"
	"    type: group\n"
	"    description: What everything else needs\n"
	"    requires: [kernel-boot]\n"
	"  - name: system\n"
	"    type: group\n"
	"    description: System services\n"
	"    requires: [base]\n"
	"    after: [base]\n"
	"  - name: network\n"
	"    type: group\n"
	"    description: Networking\n"
	"    requires: [base]\n"
	"    after: [base]\n"
	"  - name: daemon\n"
	"    type: group\n"
	"    description: Daemons\n"
	"    requires: [base]\n"
	"    after: [base, system, network]\n"
	"  - name: user\n"
	"    type: group\n"
	"    description: Logins and sessions\n"
	"    requires: [base]\n"
	"    after: [system, daemon]\n"
	"  - name: action-poweroff\n"
	"    type: action\n"
	"    action: {action: poweroff}\n"
	"  - name: action-reboot\n"
	"    type: action\n"
	"    action: {action: reboot}\n"
	"  - name: action-halt\n"
	"    type: action\n"
	"    action: {action: halt}\n"
	"  - name: poweroff\n"
	"    type: group\n"
	"    description: Power the system off\n"
	"    requires: [action-poweroff]\n"
	"  - name: reboot\n"
	"    type: group\n"
	"    description: Reboot the system\n"
	"    requires: [action-reboot]\n"
	"  - name: halt\n"
	"    type: group\n"
	"    description: Halt the system\n"
	"    requires: [action-halt]\n"
	"  - name: ctrl-alt-del\n"
	"    type: group\n"
	"    description: Ctrl-Alt-Del was pressed\n"
	"    wants: [reboot]\n"
	"  - name: power-failed\n"
	"    type: group\n"
	"    description: The power is failing\n"
	"    wants: [poweroff]\n";

static const char*const dep_keys[]={
	"after","wants","requires","conflicts","before","wanted-by","require-by",
};

// a key of dep_keys as the dependency it makes, and which way round
static bool dep_key(const char*key,dep_kind*kind,bool*reverse){
	static const dep_kind kinds[]={DEP_AFTER,DEP_WANTS,DEP_REQUIRES,DEP_CONFLICTS,DEP_AFTER,DEP_WANTS,DEP_REQUIRES};
	for(size_t i=0;i<sizeof(dep_keys)/sizeof(*dep_keys);i++)if(!strcmp(key,dep_keys[i])){
		*kind=kinds[i];
		*reverse=i>=4;
		return true;
	}
	return false;
}

static const unit_ops*ops_of(unit_type type){
	switch(type){
		case UNIT_GROUP:return &group_ops;
		case UNIT_ACTION:return &action_ops;
		case UNIT_SERVICE:return &service_ops;
		case UNIT_MOUNT:return &mount_ops;
		case UNIT_NETWORK:return &network_ops;
		case UNIT_NETDEV:return &netdev_ops;
		case UNIT_GATE:return &gate_ops;
		case UNIT_TIMER:return &timer_ops;
		case UNIT_SOCKET:return &socket_ops;
		default:return NULL;
	}
}

static bool name_ok(const char*name){
	if(!name||!*name||strlen(name)>255)return false;
	/* The scope tree is not a unit's: a unit that took this name would kill it. */
	if(!strcmp(name,"sessions"))return false;
	if((*name>='0'&&*name<='9')||*name=='-')return false;
	for(const char*p=name;*p;p++)
		if(!((*p>='a'&&*p<='z')||(*p>='A'&&*p<='Z')||(*p>='0'&&*p<='9')||*p=='_'||*p=='-'))return false;
	return true;
}

// a set of units and dependencies being built, not yet the live ones
typedef struct loading{
	list_queue units;
	list_queue deps;
	char*error;
	size_t len;
	// at boot, with nothing to keep: a bad file is left out, not the lot
	bool keep_going;
}loading;

// a file that failed: the end of loading, or with keep_going, a file left out
static int bad_file(loading*ld,int r){
	if(!r||!ld->keep_going)return r;
	mgr_log(LOG_ERR,"left out: %s",ld->error);
	ld->error[0]=0;
	return 0;
}

static unit*staged(loading*ld,const char*name){
	for(list*l=ld->units.head;l;l=list_next(l)){
		unit*u=container_of(l,unit,node);
		if(!strcmp(u->name,name))return u;
	}
	return NULL;
}

/*
 * Every dependency in q, or with origin only those the file of that unit
 * said: a unit defined again loses what its old file said, not its links.
 */
static void free_deps(list_queue*q,const char*origin){
	for(list*l=q->head,*next;l;l=next){
		dep*d=container_of(l,dep,node);
		next=list_next(l);
		if(origin&&(d->link||strcmp(d->origin,origin)))continue;
		list_queue_remove(q,&d->node);
		free(d->from);
		free(d->to);
		free(d->origin);
		free(d);
	}
}

static int add_dep(list_queue*q,const char*from,const char*to,dep_kind kind,bool link,const char*origin){
	dep*d=calloc(1,sizeof(*d));
	if(!d||!(d->from=strdup(from))||!(d->to=strdup(to))||!(d->origin=strdup(origin))){
		if(d){
			free(d->from);
			free(d->to);
			free(d);
		}
		return ENOMEM;
	}
	d->kind=kind;
	d->link=link;
	list_queue_push(q,&d->node);
	return 0;
}

#define FAIL(...) do{snprintf(ld->error,ld->len,__VA_ARGS__);goto fail;}while(0)

static bool common_key(const char*key,unit_type type){
	static const char*const keys[]={"name","type","description","restart","timeout","conditions","install"};
	dep_kind kind;
	bool reverse;
	for(size_t i=0;i<sizeof(keys)/sizeof(*keys);i++)if(!strcmp(key,keys[i]))return true;
	if(dep_key(key,&kind,&reverse))return true;
	return type!=UNIT_GROUP&&!strcmp(key,unit_type_name(type));
}

static int parse_restart(unit*u,const cfg*c,loading*ld){
	const char*mode=cfg_str(c);
	long n;
	if(c&&c->kind==CFG_MAP){
		mode=cfg_str(cfg_get(c,"mode"));
		if(cfg_get(c,"limit")){
			if(!cfg_long(cfg_get(c,"limit"),&n)||n<0)FAIL("%s: restart limit is not a count",u->name);
			// what restart_times remembers
			if(n>RESTART_LIMIT_MAX)FAIL("%s: restart limit is at most %d",u->name,RESTART_LIMIT_MAX);
			u->restart_limit=(unsigned)n;
		}
		if(cfg_get(c,"delay")&&!cfg_seconds(cfg_get(c,"delay"),&u->restart_delay))FAIL("%s: restart delay is not seconds",u->name);
		if(cfg_get(c,"interval")&&!cfg_seconds(cfg_get(c,"interval"),&u->restart_interval))
			FAIL("%s: restart interval is not seconds",u->name);
	}else if(c&&!mode)FAIL("%s: restart is a mode, or a map",u->name);
	if(!mode||!strcmp(mode,"none"))u->restart=RESTART_NONE;
	else if(!strcmp(mode,"always"))u->restart=RESTART_ALWAYS;
	else if(!strcmp(mode,"failed"))u->restart=RESTART_FAILED;
	else if(!strcmp(mode,"success"))u->restart=RESTART_SUCCESS;
	else FAIL("%s: restart mode %s is none of none, always, failed or success",u->name,mode);
	return 0;
	fail:return EINVAL;
}

// seconds, or infinity for none
static bool timeout_value(const cfg*c,uint64_t*ms){
	const char*s=cfg_str(c);
	if(s&&(!strcmp(s,"infinity")||!strcmp(s,"0"))){
		*ms=0;
		return true;
	}
	return cfg_seconds(c,ms);
}

static int parse_timeout(unit*u,const cfg*c,loading*ld){
	if(!c)return 0;
	if(c->kind==CFG_SCALAR){
		if(!timeout_value(c,&u->timeout_start))FAIL("%s: timeout is not seconds",u->name);
		u->timeout_stop=u->timeout_start;
		return 0;
	}
	if(c->kind!=CFG_MAP)FAIL("%s: timeout is seconds, or a map",u->name);
	for(size_t i=0;i<c->count;i++){
		uint64_t*slot=!strcmp(c->keys[i],"starting")?&u->timeout_start:
			!strcmp(c->keys[i],"stopping")?&u->timeout_stop:
			!strcmp(c->keys[i],"running")?&u->timeout_running:NULL;
		if(!slot)FAIL("%s: timeout %s is none of starting, running or stopping",u->name,c->keys[i]);
		if(!timeout_value(c->items[i],slot))FAIL("%s: timeout %s is not seconds",u->name,c->keys[i]);
	}
	return 0;
	fail:return EINVAL;
}

static int parse_conditions(unit*u,const cfg*c,loading*ld){
	if(!c)return 0;
	if(c->kind!=CFG_MAP)FAIL("%s: conditions is a map",u->name);
	for(size_t i=0;i<c->count;i++){
		const char*key=c->keys[i];
		char***slot=!strcmp(key,"path-exists")?&u->cond_path_exists:
			!strcmp(key,"path-not-exists")?&u->cond_path_not_exists:
			!strcmp(key,"char-device")?&u->cond_char_device:
			!strcmp(key,"directory")?&u->cond_directory:
			!strcmp(key,"bus-object")?&u->cond_bus_object:NULL;
		if(!strcmp(key,"retry")){
			// looked at again and again: not so often the manager does nothing else
			if(!cfg_seconds(c->items[i],&u->condition_retry)||(u->condition_retry&&u->condition_retry<100))
				FAIL("%s: conditions retry is 0 or 0.1 seconds or more",u->name);
			continue;
		}
		if(!slot)FAIL("%s: condition %s is not one there is",u->name,key);
		if(!(*slot=cfg_strings(c->items[i])))FAIL("%s: condition %s is a path or a list of them",u->name,key);
	}
	return 0;
	fail:return EINVAL;
}

static int parse_install(unit*u,const cfg*c,loading*ld){
	if(!c)return 0;
	if(c->kind!=CFG_MAP)FAIL("%s: install is a map",u->name);
	for(size_t i=0;i<c->count;i++){
		char***slot=!strcmp(c->keys[i],"wanted-by")?&u->install_wanted_by:
			!strcmp(c->keys[i],"require-by")?&u->install_required_by:NULL;
		if(!slot)FAIL("%s: install %s is neither wanted-by nor require-by",u->name,c->keys[i]);
		if(!(*slot=cfg_strings(c->items[i])))FAIL("%s: install %s is a list of units",u->name,c->keys[i]);
		// each a folder enable makes and links into: a name, never a path
		for(size_t j=0;(*slot)[j];j++)if(!name_ok((*slot)[j]))
			FAIL("%s: install %s names %s, which is not a unit name",u->name,c->keys[i],(*slot)[j]);
	}
	return 0;
	fail:return EINVAL;
}

// a unit from its map, staged in ld; name_hint is what its file is called, if it has one
static int parse_unit(loading*ld,const cfg*map,const char*source,const char*name_hint){
	const char*name,*type;
	unit*u=NULL,*old;
	unit_type t;
	int r=EINVAL;
	if(!map||map->kind!=CFG_MAP)FAIL("%s: a unit is a map",source);
	name=cfg_str(cfg_get(map,"name"))?:name_hint;
	if(!name_ok(name))FAIL("%s: %s is not a unit name",source,name?:"nothing");
	if(name_hint&&strcmp(name,name_hint))FAIL("%s: its name is %s, not that of its file",source,name);
	if(!(type=cfg_str(cfg_get(map,"type")))||!unit_type_parse(type,&t))FAIL("%s: %s has no type there is",source,name);
	for(size_t i=0;i<map->count;i++)
		if(!common_key(map->keys[i],t))FAIL("%s: %s has a key %s it may not",source,name,map->keys[i]);
	if(!(u=calloc(1,sizeof(*u)))||!(u->name=strdup(name))){
		r=ENOMEM;
		FAIL("out of memory");
	}
	unit_init(u);
	u->type=t;
	u->ops=ops_of(t);
	if(source&&!(u->source=strdup(source))){
		r=ENOMEM;
		FAIL("out of memory");
	}
	if(cfg_str(cfg_get(map,"description"))&&!(u->description=strdup(cfg_str(cfg_get(map,"description"))))){
		r=ENOMEM;
		FAIL("out of memory");
	}
	if(parse_restart(u,cfg_get(map,"restart"),ld)||parse_timeout(u,cfg_get(map,"timeout"),ld)||
		parse_conditions(u,cfg_get(map,"conditions"),ld)||parse_install(u,cfg_get(map,"install"),ld))goto fail;
	if(u->ops->parse&&(r=u->ops->parse(u,cfg_get(map,unit_type_name(t)),ld->error,ld->len)))goto fail;
	// its dependencies are checked before what came before is touched
	for(size_t i=0;i<map->count;i++){
		dep_kind kind;
		bool reverse;
		char**names;
		if(!dep_key(map->keys[i],&kind,&reverse))continue;
		if(!(names=cfg_strings(map->items[i])))FAIL("%s: %s of %s is a list of units",source,map->keys[i],name);
		for(size_t j=0;names[j];j++)if(!name_ok(names[j])){
			snprintf(ld->error,ld->len,"%s: %s of %s names %s, which is no unit name",source,map->keys[i],name,names[j]);
			strv_free(names);
			goto fail;
		}
		strv_free(names);
	}
	// defined again: what came before goes, with what its file said
	if((old=staged(ld,name))){
		list_queue_remove(&ld->units,&old->node);
		free_deps(&ld->deps,name);
		unit_free(old);
	}
	r=0;
	for(size_t i=0;i<map->count;i++){
		dep_kind kind;
		bool reverse;
		char**names;
		if(!dep_key(map->keys[i],&kind,&reverse))continue;
		if(!(names=cfg_strings(map->items[i])))goto oom;
		for(size_t j=0;names[j]&&!r;j++)r=add_dep(&ld->deps,reverse?names[j]:name,reverse?name:names[j],kind,false,name);
		strv_free(names);
		if(r)goto oom;
	}
	list_queue_push(&ld->units,&u->node);
	return 0;
	oom:
	// what of it got in goes with it
	free_deps(&ld->deps,name);
	snprintf(ld->error,ld->len,"out of memory");
	r=ENOMEM;
	fail:
	unit_free(u);
	return r?:EINVAL;
}

static int parse_list(loading*ld,const cfg*doc,const char*source){
	const cfg*list=cfg_get(doc,"units");
	int r;
	if(!doc||doc->kind!=CFG_MAP||doc->count!=1||!list||list->kind!=CFG_LIST){
		snprintf(ld->error,ld->len,"%s: a list of units under units:, and nothing else",source);
		return bad_file(ld,EINVAL);
	}
	for(size_t i=0;i<list->count;i++)if((r=bad_file(ld,parse_unit(ld,list->items[i],source,NULL))))return r;
	return 0;
}

static bool has_extension(const char*file,char*stem,size_t len){
	size_t n=strlen(file);
	for(size_t i=0;i<sizeof(extensions)/sizeof(*extensions);i++){
		size_t m=strlen(extensions[i]);
		if(n>m&&!strcmp(file+n-m,extensions[i])&&n-m<len){
			memcpy(stem,file,n-m);
			stem[n-m]=0;
			return true;
		}
	}
	return false;
}

// a folder that is not there, rather than one that could not be read, which is no folder of nothing
static bool gone(int e){
	return e==ENOENT||e==ENOTDIR;
}

// a unit file's document with its drop-ins merged in
static cfg*load_with_dropins(loading*ld,const char*path){
	char dir[600],part[900],error[256];
	char**names;
	cfg*doc=cfg_load_file(path,error,sizeof(error));
	if(!doc){
		snprintf(ld->error,ld->len,"%s: %s",path,error);
		return NULL;
	}
	snprintf(dir,sizeof(dir),"%s.d",path);
	if(!(names=list_dir(dir))){
		int e=errno;
		if(gone(e))return doc;
		// its drop-ins unread, it would be what it is without them, as one that drops privileges no longer
		snprintf(ld->error,ld->len,"%s: %s",dir,strerror(e));
		cfg_free(doc);
		return NULL;
	}
	for(size_t i=0;names[i];i++){
		char stem[256];
		cfg*over;
		bool merged;
		if(!has_extension(names[i],stem,sizeof(stem)))continue;
		snprintf(part,sizeof(part),"%s/%s",dir,names[i]);
		if(!(over=cfg_load_file(part,error,sizeof(error)))){
			snprintf(ld->error,ld->len,"%s: %s",part,error);
			cfg_free(doc);
			doc=NULL;
			break;
		}
		merged=cfg_merge(doc,over);
		cfg_free(over);
		if(!merged){
			snprintf(ld->error,ld->len,"%s: out of memory",part);
			cfg_free(doc);
			doc=NULL;
			break;
		}
	}
	strv_free(names);
	return doc;
}

/*
 * A unit file masked: /dev/null, however the link to it is written, or an
 * empty file, as either says there is nothing to it.
 */
static bool masked(const char*path){
	struct stat st,null;
	if(stat(path,&st)<0)return false;
	if(S_ISREG(st.st_mode))return !st.st_size;
	return S_ISCHR(st.st_mode)&&!stat("/dev/null",&null)&&st.st_rdev==null.st_rdev;
}

// the units folder of dir: unit files, masks and link folders
static int load_units_dir(loading*ld,const char*dir){
	char path[600],stem[256];
	char**names=list_dir(dir);
	int r=0;
	if(!names){
		int e=errno;
		if(gone(e))return 0;
		// every unit in it would go, as if its file were no more
		snprintf(ld->error,ld->len,"%s: %s",dir,strerror(e));
		return bad_file(ld,e);
	}
	for(size_t i=0;names[i]&&!r;i++){
		cfg*doc;
		snprintf(path,sizeof(path),"%s/%s",dir,names[i]);
		if(has_extension(names[i],stem,sizeof(stem))){
			unit*existing=staged(ld,stem);
			char target[600];
			ssize_t length;
			if(existing&&service_role_path_valid(existing->source,stem)&&
				(length=readlink(path,target,sizeof(target)))>0&&
				(size_t)length==strlen(existing->source)&&!memcmp(target,existing->source,(size_t)length)){
				char dropins[608];
				struct stat st;
				snprintf(dropins,sizeof(dropins),"%s.d",path);
				if(!stat(dropins,&st)&&S_ISDIR(st.st_mode)){
					mgr_log(LOG_WARN,"%s: writable drop-ins for an immutable alias are rejected",path);
					snprintf(ld->error,ld->len,"%s: immutable alias drop-ins are rejected",path);
					r=bad_file(ld,EPERM);
				}
				continue;
			}
			if(masked(path)){
				unit*old=staged(ld,stem);
				if(old){
					list_queue_remove(&ld->units,&old->node);
					free_deps(&ld->deps,stem);
					unit_free(old);
				}
				continue;
			}
			if(!(doc=load_with_dropins(ld,path))){
				r=bad_file(ld,EINVAL);
				continue;
			}
			r=bad_file(ld,parse_unit(ld,doc,path,stem));
			cfg_free(doc);
			continue;
		}
		// NAME.KIND: links that make NAME depend on the units they are named after
		char*dot=strrchr(names[i],'.');
		dep_kind kind;
		bool reverse;
		char**links;
		if(!dot||!dep_key(dot+1,&kind,&reverse))continue;
		*dot=0;
		if(!name_ok(names[i])||!(links=list_dir(path))){
			int e=name_ok(names[i])&&!gone(errno)?errno:0;
			*dot='.';
			// the dependencies it says would go with it
			if(e){
				snprintf(ld->error,ld->len,"%s: %s",path,strerror(e));
				r=bad_file(ld,e);
			}
			continue;
		}
		for(size_t j=0;links[j]&&!r;j++){
			char other[256];
			if(!has_extension(links[j],other,sizeof(other)))snprintf(other,sizeof(other),"%s",links[j]);
			if(!name_ok(other))continue;
			r=add_dep(&ld->deps,reverse?other:names[i],reverse?names[i]:other,kind,true,names[i]);
		}
		strv_free(links);
		*dot='.';
	}
	strv_free(names);
	return r;
}

static int load_dir(loading*ld,const char*dir){
	char path[600];
	int r;
	for(size_t i=0;i<sizeof(extensions)/sizeof(*extensions);i++){
		cfg*doc;
		snprintf(path,sizeof(path),"%s/units%s",dir,extensions[i]);
		if(access(path,F_OK))continue;
		if(!(doc=load_with_dropins(ld,path))){
			if((r=bad_file(ld,EINVAL)))return r;
			continue;
		}
		r=parse_list(ld,doc,path);
		cfg_free(doc);
		if(r)return r;
	}
	snprintf(path,sizeof(path),"%s/units",dir);
	return load_units_dir(ld,path);
}

static void discard(loading*ld){
	list*l;
	while((l=list_queue_pop(&ld->units)))unit_free(container_of(l,unit,node));
	free_deps(&ld->deps,NULL);
}

// the staged units become the live ones
static void commit(loading*ld){
	list*l;
	list_queue staged=ld->units;
	for(l=units.head;l;l=list_next(l))container_of(l,unit,node)->loaded=false;
	free_deps(&deps,NULL);
	deps=ld->deps;
	ld->deps=(list_queue)list_queue_initiator;
	unit_index_hold(true);
	while((l=list_queue_pop(&staged))){
		unit*fresh=container_of(l,unit,node),*u=unit_lookup_stale(fresh->name);
		// down, or waiting to start with nothing begun: what it would start as may change now
		bool idle;
		if(!u){
			list_queue_push(&units,&fresh->node);
			continue;
		}
		idle=unit_inactive(u)||u->status==STAT_START_WAITING;
		u->loaded=true;
		if(u->type!=fresh->type){
			if(!idle){
				mgr_log(LOG_WARN,"%s: became a %s, which it will be once it is down and loaded again",
					u->name,unit_type_name(fresh->type));
				unit_free(fresh);
				// nor what an earlier reload staged, which the files no longer say
				unit_free(u->pending);
				u->pending=NULL;
				continue;
			}
			u->type=fresh->type;
		}
		if(u->pending)unit_free(u->pending);
		u->pending=fresh;
		/*
		 * Down: the new form at once, a restart that is due as well, as the
		 * restart is the unit's and not its definition's, and one waiting
		 * starts in it, its conditions as it now has them; up: once it goes
		 * down.
		 */
		if(idle)unit_apply_pending(u);
	}
	ld->units=(list_queue)list_queue_initiator;
	// gone from the files: at once if down, a restart due given up, else when it goes down
	for(l=units.head;l;){
		unit*u=container_of(l,unit,node);
		l=list_next(l);
		if(!u->loaded&&unit_inactive(u)&&(u->restarting||!u->wanted)){
			list_queue_remove(&units,&u->node);
			unit_free(u);
		}
	}
	/*
	 * Only now: until here the index is the old one, which still finds
	 * every unit there was by name, while built again for each unit added
	 * it would be built a thousand times for a thousand.
	 */
	unit_index_hold(false);
	unit_index_invalidate();
	/*
	 * A socket looks again at whether to listen: its service may have gone
	 * from the files, or come back to them down, which no change of its
	 * status tells it of.
	 */
	for(list*l=units.head;l;l=list_next(l))socket_service_stopped(container_of(l,unit,node));
}

/*
 * A network may be on a link a netdev makes: every network unit after every
 * netdev unit. And what stands on a link a netdev unit makes, a network
 * set up on it or a netdev that is a vlan on it or has it for a port, comes
 * after that unit; naming it, it requires it too, so it goes down with it
 * rather than say it is running with what it set up gone. One matching it
 * by a pattern only comes after it.
 */
static int networks_after_netdevs(loading*ld){
	for(list*a=ld->units.head;a;a=list_next(a)){
		unit*netdev=container_of(a,unit,node);
		const char*made[2];
		size_t nmade;
		if(netdev->type!=UNIT_NETDEV)continue;
		nmade=netdev_makes(netdev,made);
		for(list*b=ld->units.head;b;b=list_next(b)){
			unit*other=container_of(b,unit,node);
			int how=0,r=0;
			if(other==netdev||(other->type!=UNIT_NETWORK&&other->type!=UNIT_NETDEV))continue;
			for(size_t i=0;i<nmade;i++){
				int on=other->type==UNIT_NETWORK?net_uses(other,made[i]):netdev_uses(other,made[i]);
				if(on>how)how=on;
			}
			if(other->type==UNIT_NETWORK||how)
				r=add_dep(&ld->deps,other->name,netdev->name,DEP_AFTER,false,other->name);
			if(!r&&how==2)r=add_dep(&ld->deps,other->name,netdev->name,DEP_REQUIRES,false,other->name);
			if(r){
				snprintf(ld->error,ld->len,"out of memory");
				return r;
			}
		}
	}
	return 0;
}

static int core_order(loading*ld){
	for(list*l=ld->deps.head;l;l=list_next(l)){
		dep*d=container_of(l,dep,node);
		int r;
		if(strcmp(d->from,"core")||(d->kind!=DEP_WANTS&&d->kind!=DEP_REQUIRES))continue;
		if((r=add_dep(&ld->deps,"core",d->to,DEP_AFTER,false,"core")))return r;
		if(d->kind==DEP_WANTS&&(r=add_dep(&ld->deps,"core",d->to,DEP_REQUIRES,false,"core")))return r;
	}
	return 0;
}

int load_units(char*error,size_t len,bool keep_going){
	loading ld={.units=list_queue_initiator,.deps=list_queue_initiator,.error=error,.len=len,.keep_going=keep_going};
	char builtin_error[128];
	cfg*doc;
	int r=0;
	error[0]=0;
	if(!(doc=cfg_load_yaml(builtin_units,sizeof(builtin_units)-1,builtin_error,sizeof(builtin_error)))){
		snprintf(error,len,"built in units: %s",builtin_error);
		return EINVAL;
	}
	r=parse_list(&ld,doc,"built in units");
	cfg_free(doc);
	for(size_t i=0;!r&&i<sizeof(unit_dirs)/sizeof(*unit_dirs);i++)r=load_dir(&ld,unit_dirs[i]);
	if(!r)r=networks_after_netdevs(&ld);
	if(!r)r=core_order(&ld);
	for(list*l=ld.units.head;!r&&l;l=list_next(l)){
		unit*u=container_of(l,unit,node);
		if((r=bus_protect_unit(u)))
			snprintf(error,len,"%s: bus policy: %s; all units discarded",
				u->name,strerror(r));
	}
	if(!r&&(r=bus_prepare_reservations(&ld.units)))
		snprintf(error,len,"cannot reserve service paths: %s",strerror(r));
	if(r){
		discard(&ld);
		return r;
	}
	commit(&ld);
	bus_reserve_units();
	unit_dispatch();
	return 0;
}

int unit_enable(const char*name,bool enable,char*error,size_t len){
	unit*u=unit_find(name);
	char path[600];
	int r=0;
	if(!u){
		snprintf(error,len,"no unit %s",name);
		return ENOENT;
	}
	// as its file says now: a reload staged that for when it is down
	if(u->pending)u=u->pending;
	if(!u->install_wanted_by&&!u->install_required_by){
		snprintf(error,len,"%s says nothing to be enabled by under install:",name);
		return EINVAL;
	}
	for(int kind=0;kind<2&&!r;kind++){
		char**targets=kind?u->install_required_by:u->install_wanted_by;
		for(size_t i=0;targets&&targets[i]&&!r;i++){
			snprintf(path,sizeof(path),"/etc/esysmgr/units/%s.%s",targets[i],kind?"requires":"wants");
			if(enable&&(r=mkdir_p(path,0755)))break;
			snprintf(path+strlen(path),sizeof(path)-strlen(path),"/%s.yaml",name);
			if(enable){
				if(symlink(u->source?:"/dev/null",path)<0&&errno!=EEXIST)r=errno;
			}else if(unlink(path)<0&&errno!=ENOENT)r=errno;
		}
	}
	if(r){
		snprintf(error,len,"%s: %s",path,strerror(r));
		return r;
	}
	return load_units(error,len,false);
}
