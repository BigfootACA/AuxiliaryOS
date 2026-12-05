/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * esysmgr's secret store handling with confd, /data and the clock played by
 * the test: a volatile store opens without /data, a failed move into /data is
 * retried, and a restarted confd gets the leftover volatile store moved.
 */
#include<conf.h>
#include<sys/statfs.h>

static int test_secret_open(int bus,const char*file,const char*key,bool create);
static int test_secret_open_volatile(int bus,const char*file,const char*key,bool create);
static int test_secret_migrate(int bus,const char*file,const char*key,bool create);
static int test_secret_lock(int bus);
static int test_statfs(const char*path,struct statfs*fs);
#define conf_secret_open test_secret_open
#define conf_secret_open_volatile test_secret_open_volatile
#define conf_secret_migrate test_secret_migrate
#define conf_secret_lock test_secret_lock
#define statfs(path,fs) test_statfs(path,fs)
#include"../config.c"
#undef statfs

#include<fcntl.h>

static unsigned checks,failures;
static unsigned opens,volatile_opens,migrations,migrate_failures;
static bool last_create,data_mounted;
static uint64_t clock_ms=1000;

static void check(bool ok,const char*message){
	checks++;
	if(ok)return;
	failures++;
	printf("FAIL: %s\n",message);
}

static int test_secret_open(int bus,const char*file,const char*key,bool create){
	(void)bus,(void)file,(void)key,(void)create;
	opens++;
	return 0;
}

static int test_secret_open_volatile(int bus,const char*file,const char*key,bool create){
	(void)bus,(void)file,(void)key,(void)create;
	volatile_opens++;
	return 0;
}

/* Fails migrate_failures times, then moves. */
static int test_secret_migrate(int bus,const char*file,const char*key,bool create){
	(void)bus,(void)file,(void)key;
	migrations++;
	last_create=create;
	if(migrate_failures){
		migrate_failures--;
		errno=EIO;
		return -1;
	}
	return 0;
}

static int test_secret_lock(int bus){
	(void)bus;
	return 0;
}

static int test_statfs(const char*path,struct statfs*fs){
	(void)path;
	memset(fs,0,sizeof(*fs));
	fs->f_type=0xef53;
	return 0;
}

bool mounted_at(const char*path,char*source,size_t slen,char*fstype,size_t flen){
	(void)path;
	if(data_mounted){
		snprintf(source,slen,"/dev/test");
		snprintf(fstype,flen,"ext4");
	}
	return data_mounted;
}

uint64_t now_ms(void){
	return clock_ms;
}

void mgr_log(int level,const char*fmt,...){
	(void)level,(void)fmt;
}

void timer_arm(mgr_timer*t,uint64_t due){
	t->armed=true;
	t->due=due;
}

void timer_arm_in(mgr_timer*t,uint64_t ms){
	timer_arm(t,now_ms()+ms);
}

bool shutting_down(void){
	return false;
}

bool unit_active(const unit*u){
	(void)u;
	return true;
}

watch*watch_fd(int fd,uint32_t events,watch_fn fn,void*ctx){
	static int token;
	(void)fd,(void)events,(void)fn,(void)ctx;
	return (watch*)&token;
}

/* What confd's answer to Load does: the persistent store is attached. */
static void loaded(void){
	ipcbus_message message={0};
	config_done(config_bus,0,&message,(void*)"Load");
}

static void touch(const char*path){
	int fd=open(path,O_WRONLY|O_CREAT|O_CLOEXEC,0600);
	if(fd>=0)close(fd);
}

static void clean(void){
	unlink(SECRET_FILE);unlink(SECRET_KEY);unlink(CONFIG_FILE);rmdir(CONFIG_DIR);
	unlink(VOLATILE_FILE);unlink(VOLATILE_KEY);rmdir(VOLATILE_DIR);
}

int main(void){
	unit boot={.name=(char*)"default"},confd={.name=(char*)"confd"};
	if(mkdir(CONFIG_MOUNT,0755)<0&&errno!=EEXIST)perror("mkdir " CONFIG_MOUNT);
	if(mkdir("/run",0755)<0&&errno!=EEXIST)perror("mkdir /run");
	clean();
	config_unit_changed(&boot);
	confd.status=STAT_RUNNING;
	config_unit_changed(&confd);
	tick.armed=false;
	config_tick(&tick);
	check(volatile_opens==1&&!opens&&!migrations,"without /data the secrets open in a volatile store");
	check(!tick.armed,"without /data the manager sleeps until a mount change");
	data_mounted=true;
	migrate_failures=1;
	ipcbus_message mount_event={.type=IPCBUS_MSG_CHANGED,.name="Generation"};
	config_mount_changed(config_bus,0,&mount_event,NULL);
	check(tick.armed&&tick.due==clock_ms,"a mount change wakes config handling");
	tick.armed=false;
	config_tick(&tick);
	loaded();
	check(migrations==1&&last_create,"/data appearing moves the volatile store into a new one");
	config_tick(&tick);
	check(migrations==1,"a failed move waits before it is tried again");
	clock_ms+=SECRET_RETRY_MS;
	config_tick(&tick);
	check(migrations==2&&!volatile_live,"a failed move is retried while /data stays attached");
	clock_ms+=SECRET_RETRY_MS;
	config_tick(&tick);
	check(migrations==2&&!opens,"a completed move is not repeated");
	/* confd restarts with /data present and this boot's volatile store left in /run. */
	touch(VOLATILE_FILE);
	if(mkdir(CONFIG_DIR,0700)<0&&errno!=EEXIST)perror("mkdir " CONFIG_DIR);
	touch(SECRET_KEY);
	confd.status=STAT_STOPPED;
	config_unit_changed(&confd);
	confd.status=STAT_RUNNING;
	config_unit_changed(&confd);
	config_tick(&tick);
	check(volatile_opens==2&&migrations==3&&!opens,
		"a restarted confd gets the volatile store left in /run moved, not dropped");
	check(last_create,"a key without a store still makes the move create the store");
	clean();
	printf("esysmgr config selftest: %u checks, %u failures\n",checks,failures);
	return failures?1:0;
}
