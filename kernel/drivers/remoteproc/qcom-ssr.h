#ifndef KERNEL_QCOM_SSR_H
#define KERNEL_QCOM_SSR_H

#include<kernel/remoteproc/remoteproc.h>

typedef enum qcom_ssr_event{
	QCOM_SSR_BEFORE_POWERUP,QCOM_SSR_AFTER_POWERUP,
	QCOM_SSR_BEFORE_SHUTDOWN,QCOM_SSR_AFTER_SHUTDOWN,
}qcom_ssr_event;

typedef struct qcom_ssr_notifier{
	struct qcom_ssr_notifier*next;
	const char*name;
	void(*notify)(void*private,const char*name,qcom_ssr_event event,bool crashed);
	void*private;
	completion drained;
	unsigned active;
	bool registered;
	bool draining;
}qcom_ssr_notifier;

typedef struct qcom_rproc_ssr{
	remoteproc_subdev subdev;
	const char*name;
}qcom_rproc_ssr;

extern int qcom_register_ssr_notifier(qcom_ssr_notifier*notifier);
extern int qcom_unregister_ssr_notifier(qcom_ssr_notifier*notifier);
extern int qcom_ssr_remoteproc_init(remoteproc*rproc,qcom_rproc_ssr*ssr,const char*name);
extern int qcom_ssr_remoteproc_deinit(remoteproc*rproc,qcom_rproc_ssr*ssr);
extern void qcom_glink_ssr_notify(const char*name);

#endif
