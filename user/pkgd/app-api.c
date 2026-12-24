/* SPDX-License-Identifier: LGPL-3.0-or-later */
/*
 * The application APIs a package script may call.
 *
 * A package runs as its own user and reaches the system only through the
 * few calls here: its own configuration namespace and one bounded HTTP
 * request. Everything else the script backend offers stays out of reach.
 */

#include"pkgd.h"
#include<gui/lvgl-script-ui.h>
#include<gui/lvgl-window.h>
#include<gui/saved-state.h>
#include<script/script.h>
#include<conf.h>
#include<http.h>
#include<ipcbus.h>
#include<errno.h>
#include<fcntl.h>
#include<limits.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<unistd.h>

struct app_dirent64 {
	uint64_t inode;
	int64_t offset;
	uint16_t reclen;
	uint8_t type;
	char name[];
};

#define PKGD_APP_KEY_MAX 64U
#define PKGD_APP_HEADER_MAX 8U
#define PKGD_APP_HEADER_NAME_MAX 64U
#define PKGD_APP_BODY_MAX (64U*1024U)
#define PKGD_APP_RESPONSE_MAX (1024U*1024U)
#define PKGD_APP_TIMEOUT_MAX 30000U
#define PKGD_APP_ALLOWED_MAX PKGD_ADDRESS_COUNT_MAX
#define PKGD_APP_STORAGE_FILE_MAX (256U * 1024U)
#define PKGD_APP_STORAGE_LIST_MAX 64U
#define PKGD_APP_NOTIFY_PATH "/desktop/notifications"
#define PKGD_APP_NOTIFY_TITLE_MAX 128U
#define PKGD_APP_NOTIFY_BODY_MAX 512U
/* The task of an application nobody gave another, as in the LVGL host. */
#define PKGD_APP_STATE_TASK 1U

struct pkgd_app{
	int bus;
	char id[PKGD_APP_ID_MAX + 1];
	char namespace[CONF_PATH_MAX];
	char data_dir[PKGD_PATH_MAX];
	uint64_t state_revision, state_activity;
	int64_t state_schema;
	bool state_bound;
	/* The manifest asked for the network and the system granted it. */
	bool network;
	bool enforce_permissions;
	bool notify_granted;
	bool clipboard_granted;
	char intent_action[PKGD_FILTER_ACTION_MAX];
	const char*allowed[PKGD_APP_ALLOWED_MAX];
	size_t allowed_count;
};

typedef struct pkgd_app pkgd_app;

static pkgd_app*app_of(struct script*script){
	aux_lv_script_ui*ui=script_app_data(script);
	if(!ui)return NULL;
	return aux_lv_script_ui_host_data(ui);
}

/* A key names one value in the package namespace, not a path in it. */
static int app_key_check(const char*key){
	size_t length;
	if(!key){errno=EINVAL;return -1;}
	length=strlen(key);
	if(!length||length>=PKGD_APP_KEY_MAX){errno=EINVAL;return -1;}
	for(size_t index=0;index<length;index++){
		char letter=key[index];
		if((letter>='a'&&letter<='z')||(letter>='A'&&letter<='Z')||
		   (letter>='0'&&letter<='9')||letter=='_'||letter=='-'||letter=='.')
			continue;
		errno=EINVAL;
		return -1;
	}
	if(!strcmp(key,".")||!strcmp(key,"..")){errno=EINVAL;return -1;}
	return 0;
}

/* The value of a key, as the path the configuration service knows it by. */
static const char*app_key_path(const char*key,char*path,size_t size){
	size_t length;
	if(!key||(length=strlen(key))+2>size){errno=EINVAL;return NULL;}
	path[0]='/';
	memcpy(path+1,key,length+1);
	return path;
}

static const char*value_string(const script_value*value,size_t*length){
	size_t size=0;
	const char*text=ipcbus_value_as_string(value->value,&size);
	if(!text||strlen(text)!=size){errno=EINVAL;return NULL;}
	if(length)*length=size;
	return text;
}

/* A method is a word: no space, no control character, no end of line. */
static bool app_method_ok(const char*method){
	if(!method||!method[0])return false;
	for(const char*at=method;*at;at++){
		unsigned char letter=(unsigned char)*at;
		if((letter>='a'&&letter<='z')||(letter>='A'&&letter<='Z')||letter=='-')
			continue;
		return false;
	}
	return true;
}

/* The name of a header is a token and its value holds no control character. */
static bool app_header_name_ok(const char*name){
	if(!name||!name[0])return false;
	for(const char*at=name;*at;at++){
		unsigned char letter=(unsigned char)*at;
		if((letter>='a'&&letter<='z')||(letter>='A'&&letter<='Z')||
		   (letter>='0'&&letter<='9')||letter=='-'||letter=='_'||letter=='.')
			continue;
		return false;
	}
	return true;
}

/* The headers the client writes itself never come from a package. */
static bool app_header_reserved(const char*name){
	static const char*const names[]={
		"host","content-length","transfer-encoding","connection",NULL,
	};
	for(size_t index=0;names[index];index++)
		if(!strcasecmp(name,names[index]))return true;
	return false;
}

static bool app_header_value_ok(const char*value){
	if(!value)return false;
	for(const char*at=value;*at;at++){
		unsigned char letter=(unsigned char)*at;
		if(letter<0x20||letter>0x7e)return false;
	}
	return true;
}

static int app_conf_get(
	struct script*script,script_value*args,size_t count,script_value*result
){
	pkgd_app*app=app_of(script);
	const char*key;
	char path[PKGD_APP_KEY_MAX+2];
	ipcbus_value*value=NULL;
	(void)count;
	if(!app){errno=ENOENT;return -1;}
	if(!(key=value_string(args,NULL)))return -1;
	if(app_key_check(key)<0)return -1;
	if(!app_key_path(key,path,sizeof(path)))return -1;
	if(conf_get(app->bus,app->namespace,path,&value)<0){
		return -1;}
	result->value=value;
	return 0;
}

static int app_conf_set(
	struct script*script,script_value*args,size_t count,script_value*result
){
	pkgd_app*app=app_of(script);
	const char*key;
	char path[PKGD_APP_KEY_MAX+2];
	(void)count;(void)result;
	if(!app){errno=ENOENT;return -1;}
	if(!(key=value_string(args,NULL)))return -1;
	if(app_key_check(key)<0)return -1;
	if(!app_key_path(key,path,sizeof(path)))return -1;
	if(conf_set(app->bus,app->namespace,path,args[1].value)<0){
		return -1;}
	return 0;
}

static int app_conf_delete(
	struct script*script,script_value*args,size_t count,script_value*result
){
	pkgd_app*app=app_of(script);
	const char*key;
	char path[PKGD_APP_KEY_MAX+2];
	(void)count;(void)result;
	if(!app){errno=ENOENT;return -1;}
	if(!(key=value_string(args,NULL)))return -1;
	if(app_key_check(key)<0)return -1;
	if(!app_key_path(key,path,sizeof(path)))return -1;
	return conf_delete(app->bus,app->namespace,path);
}

/* Reads the request options: headers, body and the timeout. */
static int app_request_options(
	const ipcbus_value*options,http_request*request
){
	const ipcbus_value*headers,*body,*timeout;
	size_t count;
	if(!options)return 0;
	if(ipcbus_value_type(options)!=IPCBUS_TYPE_MAP){errno=EINVAL;return -1;}
	headers=ipcbus_value_get(options,"headers");
	if(headers){
		if(ipcbus_value_type(headers)!=IPCBUS_TYPE_MAP){errno=EINVAL;return -1;}
		count=ipcbus_value_count(headers);
		if(count>PKGD_APP_HEADER_MAX){errno=E2BIG;return -1;}
		if(count&&!(request->headers=calloc(count,sizeof(*request->headers))))return -1;
		request->header_count=count;
		for(size_t index=0;index<count;index++){
			const char*name=ipcbus_value_key_at(headers,index);
			const ipcbus_value*value=ipcbus_value_get(headers,name);
			const char*text=ipcbus_value_as_string(value,NULL);
			if(!name||!text||strlen(name)>=PKGD_APP_HEADER_NAME_MAX||
			   !app_header_name_ok(name)||!app_header_value_ok(text)||
			   app_header_reserved(name)){
				errno=EINVAL;return -1;
			}
			/* The same name twice is one header with two values. */
			for(size_t other=0;other<index;other++)
				if(!strcasecmp(name,request->headers[other].name)){
					errno=EINVAL;return -1;
				}
			request->headers[index].name=name;
			request->headers[index].value=text;
		}
	}
	body=ipcbus_value_get(options,"body");
	if(body){
		size_t length=0;
		const void*data=ipcbus_value_as_string(body,&length);
		if(!data)data=ipcbus_value_as_blob(body,&length);
		if(!data){errno=EINVAL;return -1;}
		if(length>PKGD_APP_BODY_MAX){errno=E2BIG;return -1;}
		request->body=data,request->body_length=length;
	}
	timeout=ipcbus_value_get(options,"timeout_ms");
	if(timeout){
		int64_t milliseconds=0;
		if(!ipcbus_value_as_int(timeout,&milliseconds)||milliseconds<0||
		   milliseconds>PKGD_APP_TIMEOUT_MAX){errno=EINVAL;return -1;}
		request->timeout_ms=(uint32_t)milliseconds;
	}
	return 0;
}

static int app_net_http(
	struct script*script,script_value*args,size_t count,script_value*result
){
	pkgd_app*app=app_of(script);
	const char*method,*url;
	http_request request={0};
	http_response response={0};
	ipcbus_value*answer=NULL;
	int rc=-1;

	if(!app){errno=ENOENT;return -1;}
	/*
	 * The manifest has to ask for the network and the system has to
	 * grant it: the daemon says which permissions the package has.
	 */
	if(!app->network){errno=EPERM;goto done;}
	if(!(method=value_string(args,NULL))||!(url=value_string(args+1,NULL)))
		goto done;
	if(!app_method_ok(method)||!url[0]){errno=EINVAL;goto done;}
	request.method=method,request.url=url;
	request.max_body=PKGD_APP_RESPONSE_MAX;
	request.allowed_addresses=app->allowed;
	request.allowed_address_count=app->allowed_count;
	if(count>2&&args[2].value&&ipcbus_value_type(args[2].value)!=IPCBUS_TYPE_NULL){
		if(app_request_options(args[2].value,&request)<0)goto done;
	}
	if(http_perform(&request,&response)<0)goto done;
	if(!(answer=ipcbus_value_map()))goto done;
	if(ipcbus_value_set(answer,"status",ipcbus_value_int(response.status))<0||
	   ipcbus_value_set(answer,"body",ipcbus_value_stringn(response.body?
		response.body:"",response.body_length))<0)
		goto done;
	result->value=answer;
	answer=NULL;
	rc=0;
done:
	if(rc<0)fprintf(stderr,"app_net_http: failed errno=%d %s\n",errno,strerror(errno));
	free(request.headers);
	ipcbus_value_free(answer);
	http_response_free(&response);
	return rc;
}

static int app_info(
	struct script *script, script_value *args,
	size_t count, script_value *result
)
{
	pkgd_app *app = app_of(script);
	ipcbus_value *map;

	(void)args;
	(void)count;
	if (!app) {
		errno = ENOENT;
		return -1;
	}
	map = ipcbus_value_map();
	if (!map)
		return -1;
	if (script_tree_set(map, "id", ipcbus_value_string(app->id)) < 0 ||
	    script_tree_set(map, "namespace",
			    ipcbus_value_string(app->namespace)) < 0 ||
	    script_tree_set(map, "network",
			    ipcbus_value_bool(app->network)) < 0 ||
	    script_tree_set(map, "notifications",
			    ipcbus_value_bool(!app->enforce_permissions ||
					      app->notify_granted)) < 0 ||
	    script_tree_set(map, "clipboard",
			    ipcbus_value_bool(!app->enforce_permissions ||
					      app->clipboard_granted)) < 0 ||
	    (app->intent_action[0] &&
	     script_tree_set(map, "action",
			     ipcbus_value_string(app->intent_action)) < 0)) {
		ipcbus_value_free(map);
		return -1;
	}
	result->value = map;
	return 0;
}

static int app_has_permission(
	struct script *script, script_value *args,
	size_t count, script_value *result
)
{
	pkgd_app *app = app_of(script);
	const char *perm;
	bool granted = false;

	(void)count;
	if (!app) {
		errno = ENOENT;
		return -1;
	}
	perm = value_string(args, NULL);
	if (!perm || !perm[0]) {
		errno = EINVAL;
		return -1;
	}
	if (!strcmp(perm, PKGD_PERMISSION_NETWORK))
		granted = app->network;
	else if (!strcmp(perm, PKGD_PERMISSION_NOTIFICATIONS))
		granted = !app->enforce_permissions || app->notify_granted;
	else if (!strcmp(perm, PKGD_PERMISSION_CLIPBOARD))
		granted = !app->enforce_permissions || app->clipboard_granted;
	else
		granted = pkgd_apphost_has_permission(app->id, perm);
	result->value = ipcbus_value_bool(granted);
	return result->value ? 0 : -1;
}

static int app_timer_after(
	struct script *script, script_value *args,
	size_t count, script_value *result
)
{
	int64_t ms = 0;

	(void)count;
	if (!ipcbus_value_as_int(args[0].value, &ms) || ms < 0 || ms > 86400000) {
		errno = EINVAL;
		return -1;
	}
	result->object = script_timer_create(script, ms, args[1].callback);
	return result->object ? 0 : -1;
}

static int app_timer_cancel(
	struct script *script, script_value *args,
	size_t count, script_value *result
)
{
	(void)script;
	(void)count;
	(void)result;
	script_timer_cancel(args[0].object);
	return 0;
}

static int app_storage_open_dir(const pkgd_app *app, bool create)
{
	int fd;

	if (!app || !app->data_dir[0]) {
		errno = ENOENT;
		return -1;
	}
	if (create)
		(void)mkdir(app->data_dir, 0700);
	fd = open(app->data_dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	return fd;
}

static int app_storage_read(
	struct script *script, script_value *args,
	size_t count, script_value *result
)
{
	pkgd_app *app = app_of(script);
	const char *name;
	int dirfd = -1, fd = -1, saved;
	struct stat st;
	char *buf = NULL;
	size_t used = 0, len;

	(void)count;
	if (!app) {
		errno = ENOENT;
		return -1;
	}
	name = value_string(args, NULL);
	if (!name || app_key_check(name) < 0)
		return -1;
	dirfd = app_storage_open_dir(app, false);
	if (dirfd < 0)
		return -1;
	fd = openat(dirfd, name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0)
		goto fail;
	if (fstat(fd, &st) < 0)
		goto fail;
	if (!S_ISREG(st.st_mode)) {
		errno = EINVAL;
		goto fail;
	}
	if ((uint64_t)st.st_size > PKGD_APP_STORAGE_FILE_MAX) {
		errno = EFBIG;
		goto fail;
	}
	len = (size_t)st.st_size;
	buf = malloc(len + 1U);
	if (!buf)
		goto fail;
	while (used < len) {
		ssize_t n = read(fd, buf + used, len - used);

		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0) {
			if (!n)
				break;
			goto fail;
		}
		used += (size_t)n;
	}
	buf[used] = '\0';
	result->value = ipcbus_value_stringn(buf, used);
	if (!result->value)
		goto fail;
	free(buf);
	close(fd);
	close(dirfd);
	return 0;
fail:
	saved = errno;
	free(buf);
	if (fd >= 0)
		close(fd);
	if (dirfd >= 0)
		close(dirfd);
	errno = saved;
	return -1;
}

static int app_storage_write(
	struct script *script, script_value *args,
	size_t count, script_value *result
)
{
	pkgd_app *app = app_of(script);
	const char *name;
	const void *data;
	size_t len = 0, done = 0;
	int dirfd = -1, fd = -1, saved;

	(void)count;
	(void)result;
	if (!app) {
		errno = ENOENT;
		return -1;
	}
	name = value_string(args, NULL);
	if (!name || app_key_check(name) < 0)
		return -1;
	data = ipcbus_value_as_string(args[1].value, &len);
	if (!data)
		data = ipcbus_value_as_blob(args[1].value, &len);
	if (!data) {
		errno = EINVAL;
		return -1;
	}
	if (len > PKGD_APP_STORAGE_FILE_MAX) {
		errno = EFBIG;
		return -1;
	}
	dirfd = app_storage_open_dir(app, true);
	if (dirfd < 0)
		return -1;
	fd = openat(dirfd, name,
		    O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC,
		    0600);
	if (fd < 0)
		goto fail;
	while (done < len) {
		ssize_t n = write(fd, (const char *)data + done, len - done);

		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0) {
			if (!n)
				errno = EIO;
			goto fail;
		}
		done += (size_t)n;
	}
	close(fd);
	close(dirfd);
	return 0;
fail:
	saved = errno;
	if (fd >= 0)
		close(fd);
	if (dirfd >= 0)
		close(dirfd);
	errno = saved;
	return -1;
}

static int app_storage_delete(
	struct script *script, script_value *args,
	size_t count, script_value *result
)
{
	pkgd_app *app = app_of(script);
	const char *name;
	int dirfd, rc, saved;

	(void)count;
	(void)result;
	if (!app) {
		errno = ENOENT;
		return -1;
	}
	name = value_string(args, NULL);
	if (!name || app_key_check(name) < 0)
		return -1;
	dirfd = app_storage_open_dir(app, false);
	if (dirfd < 0)
		return -1;
	rc = unlinkat(dirfd, name, 0);
	saved = errno;
	close(dirfd);
	if (rc < 0)
		errno = saved;
	return rc;
}

static int app_storage_list(
	struct script *script, script_value *args,
	size_t count, script_value *result
)
{
	pkgd_app *app = app_of(script);
	ipcbus_value *list;
	int dirfd;
	uint8_t *buf;
	size_t n = 0;

	(void)args;
	(void)count;
	if (!app) {
		errno = ENOENT;
		return -1;
	}
	list = ipcbus_value_array();
	if (!list)
		return -1;
	dirfd = app_storage_open_dir(app, false);
	if (dirfd < 0) {
		if (errno == ENOENT) {
			result->value = list;
			return 0;
		}
		ipcbus_value_free(list);
		return -1;
	}
	buf = malloc(4096);
	if (!buf) {
		close(dirfd);
		ipcbus_value_free(list);
		return -1;
	}
	for (;;) {
		ssize_t got = getdents64(dirfd, buf, 4096);
		size_t off = 0;

		if (got < 0 && errno == EINTR)
			continue;
		if (got <= 0)
			break;
		while (off + offsetof(struct app_dirent64, name) < (size_t)got &&
		       n < PKGD_APP_STORAGE_LIST_MAX) {
			struct app_dirent64 *ent =
				(struct app_dirent64 *)(buf + off);

			if (ent->reclen < offsetof(struct app_dirent64, name) ||
			    off + ent->reclen > (size_t)got)
				break;
			if (strcmp(ent->name, ".") && strcmp(ent->name, "..")) {
				if (script_tree_append(
					list,
					ipcbus_value_string(ent->name)) < 0) {
					free(buf);
					close(dirfd);
					ipcbus_value_free(list);
					return -1;
				}
				n++;
			}
			off += ent->reclen;
		}
		if (n >= PKGD_APP_STORAGE_LIST_MAX)
			break;
	}
	free(buf);
	close(dirfd);
	result->value = list;
	return 0;
}

static int app_notify_send(
	struct script *script, script_value *args,
	size_t count, script_value *result
)
{
	pkgd_app *app = app_of(script);
	const char *title, *body = "";
	size_t tlen = 0, blen = 0;
	ipcbus_value *req = NULL;
	ipcbus_result reply = {0};
	int64_t id = 0;
	int rc = -1, saved;

	if (!app) {
		errno = ENOENT;
		return -1;
	}
	if (app->enforce_permissions && !app->notify_granted) {
		errno = EPERM;
		return -1;
	}
	title = value_string(args, &tlen);
	if (!title || !tlen || tlen >= PKGD_APP_NOTIFY_TITLE_MAX) {
		errno = EINVAL;
		return -1;
	}
	if (count >= 2 && args[1].value &&
	    ipcbus_value_type(args[1].value) != IPCBUS_TYPE_NULL) {
		body = value_string(args + 1, &blen);
		if (!body || blen >= PKGD_APP_NOTIFY_BODY_MAX) {
			errno = EINVAL;
			return -1;
		}
	}
	req = ipcbus_value_map();
	if (!req)
		return -1;
	if (script_tree_set(req, "title", ipcbus_value_string(title)) < 0 ||
	    script_tree_set(req, "body", ipcbus_value_string(body)) < 0 ||
	    script_tree_set(req, "app", ipcbus_value_string(app->id)) < 0)
		goto out;
	if (ipcbus_call_method(app->bus, PKGD_APP_NOTIFY_PATH,
			       "Submit", req, &reply) < 0)
		goto out;
	if (reply.status < 0) {
		errno = (int)-reply.status;
		goto out;
	}
	if (!ipcbus_view_int(ipcbus_view_get(reply.value, "id"), &id))
		id = 0;
	result->value = ipcbus_value_int(id);
	rc = result->value ? 0 : -1;
out:
	saved = errno;
	ipcbus_result_release(app->bus, &reply);
	ipcbus_value_free(req);
	if (rc < 0)
		errno = saved;
	return rc;
}

static int app_notify_dismiss(
	struct script *script, script_value *args,
	size_t count, script_value *result
)
{
	pkgd_app *app = app_of(script);
	int64_t id = 0;
	ipcbus_value *req = NULL;
	ipcbus_result reply = {0};
	int rc = -1, saved;

	(void)count;
	(void)result;
	if (!app) {
		errno = ENOENT;
		return -1;
	}
	if (app->enforce_permissions && !app->notify_granted) {
		errno = EPERM;
		return -1;
	}
	if (!ipcbus_value_as_int(args[0].value, &id) || id <= 0) {
		errno = EINVAL;
		return -1;
	}
	req = ipcbus_value_map();
	if (!req)
		return -1;
	if (script_tree_set(req, "id", ipcbus_value_int(id)) < 0)
		goto out;
	if (ipcbus_call_method(app->bus, PKGD_APP_NOTIFY_PATH,
			       "Dismiss", req, &reply) < 0)
		goto out;
	if (reply.status < 0) {
		errno = (int)-reply.status;
		goto out;
	}
	rc = 0;
out:
	saved = errno;
	ipcbus_result_release(app->bus, &reply);
	ipcbus_value_free(req);
	if (rc < 0)
		errno = saved;
	return rc;
}

/* A save or clear acts on what is stored, whether or not the script read it. */
static int app_state_bind(pkgd_app *app)
{
	ipcbus_value *stored = NULL;
	bool found;

	if (app->state_bound)
		return 0;
	if (gui_saved_state_restore(app->id, PKGD_APP_STATE_TASK,
				    app->state_activity, app->state_schema,
				    &stored, &app->state_revision, &found) < 0)
		return -1;
	ipcbus_value_free(stored);
	app->state_bound = true;
	return 0;
}

static int app_state_save(
	struct script *script, script_value *args,
	size_t count, script_value *result
)
{
	pkgd_app *app = app_of(script);
	uint64_t rev;

	(void)count;
	if (!app) {
		errno = ENOENT;
		return -1;
	}
	if (!args[0].value ||
	    ipcbus_value_type(args[0].value) != IPCBUS_TYPE_MAP) {
		errno = EINVAL;
		return -1;
	}
	if (app_state_bind(app) < 0)
		return -1;
	rev = app->state_revision;
	if (gui_saved_state_save(app->id, PKGD_APP_STATE_TASK,
				 app->state_activity, app->state_schema, rev,
				 args[0].value, &rev) < 0)
		return -1;
	app->state_revision = rev;
	result->value = ipcbus_value_int((int64_t)rev);
	return result->value ? 0 : -1;
}

static int app_state_restore(
	struct script *script, script_value *args,
	size_t count, script_value *result
)
{
	pkgd_app *app = app_of(script);
	ipcbus_value *state = NULL;
	uint64_t rev = 0;
	bool found = false;

	(void)args;
	(void)count;
	if (!app) {
		errno = ENOENT;
		return -1;
	}
	if (gui_saved_state_restore(app->id, PKGD_APP_STATE_TASK,
				    app->state_activity, app->state_schema,
				    &state, &rev, &found) < 0)
		return -1;
	app->state_revision = rev;
	app->state_bound = true;
	result->value = found && state ? state : ipcbus_value_null();
	return result->value ? 0 : -1;
}

static int app_state_clear(
	struct script *script, script_value *args,
	size_t count, script_value *result
)
{
	pkgd_app *app = app_of(script);

	(void)args;
	(void)count;
	(void)result;
	if (!app) {
		errno = ENOENT;
		return -1;
	}
	if (app_state_bind(app) < 0)
		return -1;
	if (gui_saved_state_clear(app->id, PKGD_APP_STATE_TASK,
				  app->state_activity, app->state_revision) < 0 &&
	    errno != ENOENT)
		return -1;
	app->state_revision = 0;
	app->state_bound = false;
	return 0;
}

/* clipboard.get(bytes?): the text, or its bytes, which need not be UTF-8. */
static int app_clipboard_get(
	struct script *script, script_value *args,
	size_t count, script_value *result
)
{
	bool bytes = false;
	pkgd_app *app = app_of(script);
	aux_lv_window *win = aux_lv_window_for_display(NULL);
	gui_window_client *client = win ? aux_lv_window_client(win) : NULL;
	gui_window_clipboard_status status;
	gui_window_clipboard_read rd;
	char *buf;

	if (count)
		(void)ipcbus_value_as_bool(args[0].value, &bytes);
	if (app && app->enforce_permissions && !app->clipboard_granted) {
		errno = EPERM;
		return -1;
	}
	if (!client || !(client->caps.features & WINDOW_FEATURE_CLIPBOARD)) {
		errno = ENOTSUP;
		return -1;
	}
	if (gui_window_client_clipboard_query(client, &status) < 0)
		return -1;
	if (status.format == WINDOW_CLIPBOARD_FORMAT_NONE || !status.length) {
		result->value = bytes ? ipcbus_value_blob("", 0) : ipcbus_value_string("");
		return result->value ? 0 : -1;
	}
	if (status.length > PKGD_APP_BODY_MAX) {
		errno = EFBIG;
		return -1;
	}
	buf = malloc((size_t)status.length + 1U);
	if (!buf)
		return -1;
	if (gui_window_client_clipboard_read_text(client, status.generation,
						  buf, (size_t)status.length,
						  false, &rd) < 0) {
		int saved = errno;

		free(buf);
		errno = saved;
		return -1;
	}
	buf[rd.copied] = '\0';
	result->value = bytes ? ipcbus_value_blob(buf, (size_t)rd.copied) :
				ipcbus_value_stringn(buf, (size_t)rd.copied);
	free(buf);
	return result->value ? 0 : -1;
}

/* clipboard.set(text): a string, or the bytes of a text that is not UTF-8. */
static int app_clipboard_set(
	struct script *script, script_value *args,
	size_t count, script_value *result
)
{
	pkgd_app *app = app_of(script);
	aux_lv_window *win = aux_lv_window_for_display(NULL);
	gui_window_client *client = win ? aux_lv_window_client(win) : NULL;
	const char *text;
	size_t len = 0;
	uint64_t gen = 0;

	(void)count;
	(void)result;
	if (app && app->enforce_permissions && !app->clipboard_granted) {
		errno = EPERM;
		return -1;
	}
	if (!client || !(client->caps.features & WINDOW_FEATURE_CLIPBOARD)) {
		errno = ENOTSUP;
		return -1;
	}
	if (ipcbus_value_type(args[0].value) == IPCBUS_TYPE_BLOB) {
		text = ipcbus_value_as_blob(args[0].value, &len);
		if (len && memchr(text, 0, len)) {
			errno = EINVAL;
			return -1;
		}
	} else if (!(text = value_string(args, &len))) {
		return -1;
	}
	if (len > PKGD_APP_BODY_MAX) {
		errno = E2BIG;
		return -1;
	}
	return gui_window_client_clipboard_set_text(client, text, len, &gen);
}

static const script_api app_apis[]={
	{"conf.get","!s",'v',app_conf_get},
	{"conf.set","!sv",'-',app_conf_set},
	{"conf.delete","!s",'-',app_conf_delete},
	{"net.http","!svv?",'v',app_net_http},
	{"app.info", "", 'v', app_info},
	{"app.has_permission", "!s", 'v', app_has_permission},
	{"timer.after", "ic", 'o', app_timer_after},
	{"timer.cancel", "o", '-', app_timer_cancel},
	{"storage.read", "!s", 'v', app_storage_read},
	{"storage.write", "!sv", '-', app_storage_write},
	{"storage.delete", "!s", '-', app_storage_delete},
	{"storage.list", "!", 'v', app_storage_list},
	{"notify.send", "!ss?", 'v', app_notify_send},
	{"notify.dismiss", "!i", '-', app_notify_dismiss},
	{"state.save", "!v", 'v', app_state_save},
	{"state.restore", "!", 'v', app_state_restore},
	{"state.clear", "!", '-', app_state_clear},
	{"clipboard.get", "b?", 'v', app_clipboard_get},
	{"clipboard.set", "v", '-', app_clipboard_set},
};

/*
 * The table of the calls a package may make. The call that reaches the
 * network is in it for every package, but it refuses to work unless the
 * manifest of the package asked for the network and the system granted it
 * to the package, so a package without that permission never gets out.
 */
const script_api*pkgd_app_api_table(size_t*count){
	if(count)*count=sizeof(app_apis)/sizeof(*app_apis);
	return app_apis;
}

/* The list of the addresses, one per name. */
static int app_allowed_set(pkgd_app*app,const char*text){
	const char*at=text;
	while(at&&*at){
		const char*stop=strchr(at,',');
		size_t length=stop?(size_t)(stop-at):strlen(at);
		if(length&&length<PKGD_ADDRESS_MAX&&
		   app->allowed_count<PKGD_APP_ALLOWED_MAX){
			char*copy=malloc(length+1);
			if(!copy)return -1;
			memcpy(copy,at,length);
			copy[length]=0;
			app->allowed[app->allowed_count++]=copy;
		}
		if(!stop)break;
		at=stop+1;
	}
	return 0;
}

int pkgd_app_open(const char*id,bool network,const char*allowed,pkgd_app**app){
	pkgd_app*created;
	size_t length;
	if(!id||!app){errno=EINVAL;return -1;}
	length=strlen(id);
	if(!length||length>PKGD_APP_ID_MAX){errno=EINVAL;return -1;}
	for(size_t index=0;index<length;index++){
		char letter=id[index];
		if((letter>='a'&&letter<='z')||(letter>='A'&&letter<='Z')||
		   (letter>='0'&&letter<='9')||letter=='_'||letter=='-'||letter=='.')
			continue;
		errno=EINVAL;
		return -1;
	}
	if(!(created=calloc(1,sizeof(*created))))return -1;
	if((created->bus=ipcbus_create())<0){
		free(created);
		return -1;
	}
	if(snprintf(created->namespace,sizeof(created->namespace),"app/%s",id)>=
		(int)sizeof(created->namespace)){
		ipcbus_destroy(created->bus);
		free(created);
		errno=ENAMETOOLONG;
		return -1;
	}
	memcpy(created->id, id, length + 1);
	if (snprintf(created->data_dir, sizeof(created->data_dir),
		     "%s/%s", PKGD_DATA, id) >= (int)sizeof(created->data_dir)) {
		ipcbus_destroy(created->bus);
		free(created);
		errno = ENAMETOOLONG;
		return -1;
	}
	created->network=network;
	created->state_activity=1,created->state_schema=1;
	if(allowed&&app_allowed_set(created,allowed)<0){
		pkgd_app_close(created);
		return -1;
	}
	*app=created;
	return 0;
}

void pkgd_app_set_permissions(
	pkgd_app *app, bool notifications, bool clipboard
)
{
	if (!app)
		return;
	app->enforce_permissions = true;
	app->notify_granted = notifications;
	app->clipboard_granted = clipboard;
}

/* The launcher's state is kept as a built-in program's; other activities have their own. */
void pkgd_app_set_activity(
	pkgd_app *app, const char *activity, bool launcher, int schema
)
{
	uint64_t hash = UINT64_C(1469598103934665603);

	if (!app || !activity)
		return;
	for (const unsigned char *at = (const unsigned char *)activity; *at; at++)
		hash = (hash ^ *at) * UINT64_C(1099511628211);
	app->state_activity = launcher ? 1U : (hash & INT64_MAX) | 2U;
	app->state_schema = schema > 0 ? schema : 1;
	app->state_bound = false;
}

void pkgd_app_set_intent_action(pkgd_app *app, const char *action)
{
	if (!app)
		return;
	if (!action || !action[0]) {
		app->intent_action[0] = '\0';
		return;
	}
	snprintf(app->intent_action, sizeof(app->intent_action), "%s", action);
}

void pkgd_app_close(pkgd_app*app){
	if(!app)return;
	for(size_t index=0;index<app->allowed_count;index++)
		free((char*)app->allowed[index]);
	if(app->bus>=0)ipcbus_destroy(app->bus);
	free(app);
}
