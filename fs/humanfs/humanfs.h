/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _HUMANFS_INTERNAL_H
#define _HUMANFS_INTERNAL_H

#include <linux/mutex.h>
#include <linux/types.h>

#define HUMANFS_MAGIC	0x68756d6e

struct human_dos_comline {
	u8 length;
	char string[256];
};

extern struct mutex humanfs_dos_lock;
int humanfs_error(int error);

#endif
