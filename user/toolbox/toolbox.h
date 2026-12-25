/*
 * Copyright (C) 2023 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef TOOLBOX_H
#define TOOLBOX_H

#include<assert.h>
#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdarg.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<ctype.h>
#include<errno.h>
#include<fcntl.h>
#include<unistd.h>
#include<signal.h>
#include<termios.h>
#include<time.h>
#include<sys/ioctl.h>
#include<sys/stat.h>
#include<sys/utsname.h>
#include<sys/wait.h>
#include<syscall.h>
#include<ipcbus.h>

typedef int(*applet_fn)(int,char**);
typedef struct applet{
	const char*name;
	applet_fn fn;
}applet;

typedef struct toolbox_task_info{
	int64_t pid,ppid,pgid,sid;
	int32_t state,flags;
	char name[32];
}toolbox_task_info;

struct linux_dirent64{
	uint64_t ino;
	int64_t off;
	uint16_t reclen;
	uint8_t type;
	char name[];
};

extern char**environ;
extern const char*applet_name;

const char*base_name(const char*path);
void error_msg(const char*fmt,...);
void perror_msg(const char*path);
int error_output_last_error(void);
int full_write(int fd,const void*buf,size_t len);
int full_write_with_progress(int fd,const void*buf,size_t len,size_t*written);
int copy_fd(int in,int out);
char*read_all(const char*path,size_t*len);
char*read_link_alloc(const char*path);
char*read_link_at(int dir,const char*path);
char*lookup_account_name(const char*path,unsigned id);
bool parse_ll(const char*value,long long*out);
bool parse_ull(const char*value,unsigned long long*out,int base);
bool parse_decimal(const char*text,const char**end_out,double*out);
bool parse_file_mode(const char*text,mode_t initial,bool directory,mode_t*out);
size_t utf8_decode(const char*data,size_t length,uint32_t*out,bool*valid);
int unicode_width(uint32_t codepoint);
bool unicode_space(uint32_t codepoint);
bool option_end(const char*arg);
int join_path(char*out,size_t size,const char*dir,const char*name);
int destination_path(char*out,size_t size,const char*src,const char*dst);
int canonicalize_existing_path(const char*path,char**output,size_t*output_length);
int canonicalize_final_path(const char*path,char**output,size_t*output_length);
int remove_tree(const char*path,bool recursive);
const char*env_get(char*const envp[],const char*name);
int execvpe_env(const char*file,char*const argv[],char*const envp[]);
int expand_long_options(
	const char*applet,int argc,char**argv,int*out_argc,char***out_argv
);
int toolbox_print_help(const char*applet);
int toolbox_print_version(const char*applet);
int toolbox_task_list(toolbox_task_info*tasks,size_t capacity);
int toolbox_task_snapshot(toolbox_task_info**result);

int sh_main(int argc,char**argv);
int secaudit_main(int argc,char**argv);
int arch_main(int argc,char**argv);
int base32_main(int argc,char**argv);
int base64_main(int argc,char**argv);
int basename_main(int argc,char**argv);
int bits_main(int argc,char**argv);
int bugreport_main(int argc,char**argv);
int cal_main(int argc,char**argv);
int cat_main(int argc,char**argv);
int chgrp_main(int argc,char**argv);
int chmod_main(int argc,char**argv);
int chown_main(int argc,char**argv);
int cksum_main(int argc,char**argv);
int clear_main(int argc,char**argv);
int colrm_main(int argc,char**argv);
int column_main(int argc,char**argv);
int cmp_main(int argc,char**argv);
int comm_main(int argc,char**argv);
int cp_main(int argc,char**argv);
int crc32_main(int argc,char**argv);
int cut_main(int argc,char**argv);
int date_main(int argc,char**argv);
int df_main(int argc,char**argv);
int dd_main(int argc,char**argv);
int dir_main(int argc,char**argv);
int dirname_main(int argc,char**argv);
int dmesg_main(int argc,char**argv);
int dropbox_main(int argc,char**argv);
int du_main(int argc,char**argv);
int echo_main(int argc,char**argv);
int env_main(int argc,char**argv);
int expand_main(int argc,char**argv);
int false_main(int argc,char**argv);
int factor_main(int argc,char**argv);
int fio_main(int argc,char**argv);
int fold_main(int argc,char**argv);
int free_main(int argc,char**argv);
int getfacl_main(int argc,char**argv);
int getopt_main(int argc,char**argv);
int getty_main(int argc,char**argv);
int grep_main(int argc,char**argv);
int groups_main(int argc,char**argv);
int power_main(int argc,char**argv);
int head_main(int argc,char**argv);
int hostid_main(int argc,char**argv);
int hostname_main(int argc,char**argv);
int hwclock_main(int argc,char**argv);
int id_main(int argc,char**argv);
int join_main(int argc,char**argv);
int kill_main(int argc,char**argv);
int killall_main(int argc,char**argv);
int ln_main(int argc,char**argv);
int login_main(int argc,char**argv);
int logname_main(int argc,char**argv);
int logger_main(int argc,char**argv);
int less_main(int argc,char**argv);
int look_main(int argc,char**argv);
int ls_main(int argc,char**argv);
int lscpu_main(int argc,char**argv);
int mcookie_main(int argc,char**argv);
int mkdir_main(int argc,char**argv);
int mktemp_main(int argc,char**argv);
int mknod_main(int argc,char**argv);
int more_main(int argc,char**argv);
int mount_main(int argc,char**argv);
int mountpoint_main(int argc,char**argv);
int mv_main(int argc,char**argv);
int namei_main(int argc,char**argv);
int nl_main(int argc,char**argv);
int nohup_main(int argc,char**argv);
int nologin_main(int argc,char**argv);
int nproc_main(int argc,char**argv);
int paste_main(int argc,char**argv);
int pathchk_main(int argc,char**argv);
int pgrep_main(int argc,char**argv);
int pkill_main(int argc,char**argv);
int pidof_main(int argc,char**argv);
int printf_main(int argc,char**argv);
int printenv_main(int argc,char**argv);
int prtstat_main(int argc,char**argv);
int ps_main(int argc,char**argv);
int pstree_main(int argc,char**argv);
int pwd_main(int argc,char**argv);
int readlink_main(int argc,char**argv);
int realpath_main(int argc,char**argv);
int rename_main(int argc,char**argv);
int rev_main(int argc,char**argv);
int rm_main(int argc,char**argv);
int rmdir_main(int argc,char**argv);
int seq_main(int argc,char**argv);
int setfacl_main(int argc,char**argv);
int setsid_main(int argc,char**argv);
int shutdown_main(int argc,char**argv);
int sleep_main(int argc,char**argv);
int sort_main(int argc,char**argv);
int split_main(int argc,char**argv);
int stat_main(int argc,char**argv);
int strings_main(int argc,char**argv);
int sum_main(int argc,char**argv);
int sync_main(int argc,char**argv);
int tac_main(int argc,char**argv);
int tail_main(int argc,char**argv);
int tee_main(int argc,char**argv);
int test_main(int argc,char**argv);
int touch_main(int argc,char**argv);
int tr_main(int argc,char**argv);
int truncate_main(int argc,char**argv);
int tsort_main(int argc,char**argv);
int timeout_main(int argc,char**argv);
int true_main(int argc,char**argv);
int tty_main(int argc,char**argv);
int uname_main(int argc,char**argv);
int unexpand_main(int argc,char**argv);
int umount_main(int argc,char**argv);
int uniq_main(int argc,char**argv);
int unlink_main(int argc,char**argv);
int uptime_main(int argc,char**argv);
int usleep_main(int argc,char**argv);
int uuidgen_main(int argc,char**argv);
int uuidparse_main(int argc,char**argv);
int vdir_main(int argc,char**argv);
int waitpid_main(int argc,char**argv);
int wc_main(int argc,char**argv);
int whereis_main(int argc,char**argv);
int which_main(int argc,char**argv);
int whoami_main(int argc,char**argv);
int yes_main(int argc,char**argv);

#endif
