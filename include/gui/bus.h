/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef AUXILIARYOS_GUI_BUS_H
#define AUXILIARYOS_GUI_BUS_H

/*
 * The process's connection to the IPC bus, which everything in it that talks
 * to the desktop's services shares. The window client's wait serves it, so a
 * program waiting for its window also answers calls and hears events.
 */

#ifdef __cplusplus
extern "C"{
#endif

/* The connection, made on first use; a forked child makes its own. -1 and errno without one. */
extern int gui_bus(void);
/* The connection if this process has made one, -1 otherwise: for waiting, which should not make it. */
extern int gui_bus_current(void);
/* Runs the callbacks for what has arrived, without waiting: their number, or -1 and errno. */
extern int gui_bus_dispatch(void);
/*
 * How long to wait at most, given the caller's own limit (-1 for none): the
 * shorter of it and the time until the next call on the bus runs out.
 */
extern int gui_bus_wait_limit(int timeout_ms);

#ifdef __cplusplus
}
#endif
#endif
