// SPDX-License-Identifier: GPL-2.0
/*
 * libauxkexec-load.jni.so: the JNI wrapper over libauxkexec-load, for
 * cn.classfun.auxos.launcher.kexec.NativeLoader. The app calls it from its
 * root service: the loader reads root-only files and talks to the module over netlink.
 * Every message reaches the Kotlin side through NativeLoader.Log.line().
 */
#include <jni.h>
#include <stdlib.h>
#include <string.h>
#include "auxkexec-load.h"

#define LOG_CLASS "cn/classfun/auxos/launcher/kexec/NativeLoader$Log"

struct sink {
	JNIEnv *env;
	jobject log;
	jmethodID line;
};

/* NewStringUTF wants modified UTF-8: keep ASCII, mark everything else. */
static jstring ascii_string(JNIEnv *env, const char *msg)
{
	size_t len = strlen(msg);
	char *copy = malloc(len + 1);
	jstring s;

	if (!copy)
		return NULL;
	for (size_t i = 0; i <= len; i++) {
		unsigned char c = (unsigned char)msg[i];

		copy[i] = c && (c < 0x20 || c > 0x7e) && c != '\t' ? '?' : (char)c;
	}
	s = (*env)->NewStringUTF(env, copy);
	free(copy);
	return s;
}

static void to_kotlin(void *ctx, enum akl_level level, const char *msg)
{
	struct sink *k = ctx;
	JNIEnv *env = k->env;
	jstring s;

	if (!k->log || !k->line)
		return;
	s = ascii_string(env, msg);
	if (!s) {
		(*env)->ExceptionClear(env);
		return;
	}
	(*env)->CallVoidMethod(env, k->log, k->line, (jint)level, s);
	/* a throwing callback must not stop the loader halfway through */
	if ((*env)->ExceptionCheck(env))
		(*env)->ExceptionClear(env);
	(*env)->DeleteLocalRef(env, s);
}

static bool sink_init(JNIEnv *env, jobject log, struct sink *k)
{
	jclass cls;

	k->env = env;
	k->log = log;
	k->line = NULL;
	if (!log)
		return true;
	cls = (*env)->FindClass(env, LOG_CLASS);
	if (!cls)
		return false;
	k->line = (*env)->GetMethodID(env, cls, "line", "(ILjava/lang/String;)V");
	(*env)->DeleteLocalRef(env, cls);
	return k->line != NULL;
}

/* A Java string as a malloc'd C string; NULL in, NULL out. */
static char *c_string(JNIEnv *env, jstring s)
{
	const char *utf;
	char *copy;

	if (!s)
		return NULL;
	utf = (*env)->GetStringUTFChars(env, s, NULL);
	if (!utf)
		return NULL;
	copy = strdup(utf);
	(*env)->ReleaseStringUTFChars(env, s, utf);
	return copy;
}

JNIEXPORT jint JNICALL
Java_cn_classfun_auxos_launcher_kexec_NativeLoader_load(
	JNIEnv *env, jclass cls, jstring image, jstring image_sha256,
	jstring initramfs, jstring initramfs_sha256, jstring adb_keys, jstring cmdline,
	jstring out_tree, jboolean auto_place, jlong image_addr, jboolean full_mem, jlong ram_mb,
	jint file_owner, jboolean dry_run, jobject log)
{
	char *s_image = c_string(env, image), *s_image_sha256 = c_string(env, image_sha256);
	char *s_initramfs = c_string(env, initramfs), *s_initramfs_sha256 = c_string(env, initramfs_sha256);
	char *s_keys = c_string(env, adb_keys), *s_cmdline = c_string(env, cmdline);
	char *s_out = c_string(env, out_tree);
	struct akl_options o;
	struct sink k;
	jint ret;

	(void)cls;
	if (!sink_init(env, log, &k)) {
		ret = AKL_USAGE;
		goto out;
	}
	akl_options_init(&o);
	o.image = s_image;
	o.image_sha256 = s_image_sha256;
	o.initramfs = s_initramfs;
	o.initramfs_sha256 = s_initramfs_sha256;
	/* NULL: hand AuxOS no adb keys */
	o.adb_keys = s_keys ? s_keys : "none";
	o.cmdline = s_cmdline;
	o.out_tree = s_out;
	o.file_owner = (uint32_t)file_owner;
	o.require_readonly = true;
	o.auto_place = auto_place;
	if (image_addr)
		o.image_addr = (uint64_t)image_addr;
	o.full_mem = full_mem;
	o.ram_mb = (uint64_t)ram_mb;
	o.dry_run = dry_run;
	ret = akl_load(&o, to_kotlin, &k);
out:
	free(s_image);
	free(s_image_sha256);
	free(s_initramfs);
	free(s_initramfs_sha256);
	free(s_keys);
	free(s_cmdline);
	free(s_out);
	return ret;
}

JNIEXPORT jint JNICALL
Java_cn_classfun_auxos_launcher_kexec_NativeLoader_disarm(JNIEnv *env, jclass cls, jobject log)
{
	struct sink k;

	(void)cls;
	if (!sink_init(env, log, &k))
		return AKL_USAGE;
	return akl_disarm(NULL, to_kotlin, &k);
}

JNIEXPORT jint JNICALL
Java_cn_classfun_auxos_launcher_kexec_NativeLoader_insmod(
	JNIEnv *env, jclass cls, jstring module, jstring params, jstring expected_sha256,
	jint file_owner, jobject log)
{
	char *s_module = c_string(env, module), *s_params = c_string(env, params);
	char *s_digest = c_string(env, expected_sha256);
	struct sink k;
	jint ret = AKL_USAGE;

	(void)cls;
	if (sink_init(env, log, &k))
		ret = akl_insmod(s_module, s_params, NULL, (uint32_t)file_owner,
				 s_digest, to_kotlin, &k);
	free(s_module);
	free(s_params);
	free(s_digest);
	return ret;
}

JNIEXPORT jstring JNICALL
Java_cn_classfun_auxos_launcher_kexec_NativeLoader_version(JNIEnv *env, jclass cls)
{
	(void)cls;
	return (*env)->NewStringUTF(env, akl_version());
}
