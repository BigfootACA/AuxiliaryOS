/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <string.h>
#include <kernel/security/security.h>
#include <kernel/security/subject.h>

void security_subject_capture(const struct task *task,struct security_identity *subject)
{
	memset(subject,0,sizeof(*subject));
	for(unsigned i=0;i<security_module_count();i++){
		const struct security_operations *ops=security_module_at(i)->ops;
		if(ops->subject)subject->value[i]=ops->subject(task);
	}
}

uint64_t security_identity_value(const struct security_identity *subject,
	const struct security_operations *operations)
{
	for(unsigned i=0;i<security_module_count();i++)
		if(security_module_at(i)->ops==operations)return subject->value[i];
	return 0;
}

void security_identity_set(struct security_identity *identity,
	const struct security_operations *operations,uint64_t value)
{
	for(unsigned i=0;i<security_module_count();i++)
		if(security_module_at(i)->ops==operations){identity->value[i]=value;return;}
}
