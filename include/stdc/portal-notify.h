/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef PORTAL_NOTIFY_H
#define PORTAL_NOTIFY_H

/*
 * portald's notices for system services, called one-way by root with a map:
 * "title" and "body", optional "app", "icon" and "once". A notice with "once"
 * is shown at most once per boot for that key. portald holds notices until
 * the desktop's notification service takes them.
 */
#define PORTAL_NOTIFY_PATH "/system/portal"
#define PORTAL_NOTIFY_METHOD "Notify"

#endif
