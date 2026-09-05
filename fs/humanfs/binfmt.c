// SPDX-License-Identifier: GPL-2.0
/* Execute Human68k .X files through the resident DOS. */

#include <linux/binfmts.h>
#include <linux/console.h>
#include <linux/err.h>
#include <linux/fs.h>
#include <linux/highmem.h>
#include <linux/init.h>
#include <linux/module.h>
#include <linux/string.h>
#include <asm/machdep.h>

#include "humanfs.h"

static void human_release_keys(void)
{
	/* Also support a modular keyboard driver without loading it on demand. */
	typeof(&x68kbd_release_keys) release_keys;

	release_keys = symbol_get(x68kbd_release_keys);

	if (release_keys) {
		release_keys();
		symbol_put(x68kbd_release_keys);
	}
}

static int human_dos_exec(const char *path,
			  const struct human_dos_comline *command_line)
{
	register long ret __asm__("d0");

	__asm__ __volatile__(
		"movem.l %%d3/%%d4/%%d5/%%d6/%%d7/%%a3/%%a4/%%a5/%%a6,%%sp@-\n\t"
		"clr.l %%sp@-\n\tmove.l %2,%%sp@-\n\tmove.l %1,%%sp@-\n\t"
		"clr.w %%sp@-\n\t.word 0xff4b\n\tlea %%sp@(14),%%sp"
		"\n\tmovem.l %%sp@+,%%d3/%%d4/%%d5/%%d6/%%d7/%%a3/%%a4/%%a5/%%a6"
		: "=r" (ret) : "g" (path), "g" (command_line)
		: "cc", "d1", "d2", "a0", "a1", "a2", "memory");
	return ret;
}

static bool human_binary_name(const struct qstr *name)
{
	return name->len >= 2 && name->name[name->len - 2] == '.' &&
	       (name->name[name->len - 1] == 'X' ||
		name->name[name->len - 1] == 'x');
}

static int human_copy_argument(struct linux_binprm *bprm, unsigned long *pos,
			       char *command_line, size_t *length,
			       bool prepend_space)
{
	bool first = true;

	for (;;) {
		unsigned long page_index = *pos / PAGE_SIZE;
		unsigned long offset = *pos % PAGE_SIZE;
		char *mapping;
		char c;

		if (page_index >= MAX_ARG_PAGES || !bprm->page[page_index])
			return -EFAULT;
		mapping = kmap_local_page(bprm->page[page_index]);
		c = mapping[offset];
		kunmap_local(mapping);
		(*pos)++;

		if (!c)
			return 0;
		if (first && prepend_space) {
			if (*length == 255)
				return -E2BIG;
			command_line[(*length)++] = ' ';
		}
		first = false;
		if (*length == 255)
			return -E2BIG;
		command_line[(*length)++] = c;
	}
}

static int human_command_line(struct linux_binprm *bprm,
			      struct human_dos_comline *command_line)
{
	unsigned long pos = bprm->p;
	size_t length = 0;
	int i, ret;

	memset(command_line, 0, sizeof(*command_line));
	for (i = 0; i < bprm->argc; i++) {
		/* argv[0] is the executable name, not part of the DOS command line. */
		ret = human_copy_argument(bprm, &pos, command_line->string,
					  &length, i > 1);
		if (ret)
			return ret;
		if (i == 0)
			length = 0;
	}
	command_line->length = length;
	command_line->string[length] = '\0';
	return 0;
}

static int load_human_binary(struct linux_binprm *bprm)
{
	struct human_dos_comline command_line;
	struct inode *inode = file_inode(bprm->file);
	int ret;

	if (!human_binary_name(&bprm->file->f_path.dentry->d_name) ||
	    bprm->buf[0] != 0x48 || bprm->buf[1] != 0x55 || bprm->buf[2] != 0x00)
		return -ENOEXEC;
	if (inode->i_sb->s_magic != HUMANFS_MAGIC)
		return -EXDEV;

	ret = human_command_line(bprm, &command_line);
	if (ret)
		return ret;

	mutex_lock(&humanfs_dos_lock);
	/* Do not carry Linux input state into the Human68k program. */
	human_release_keys();
	x68k_dos_vectors_enter();
	ret = human_dos_exec(inode->i_private, &command_line);
	x68k_dos_vectors_leave();
	/* Key releases handled by DOS were not seen by the Linux input core. */
	human_release_keys();
	x68k_iocscon_sync_cursor();
	mutex_unlock(&humanfs_dos_lock);
	if (ret < 0)
		return humanfs_error(ret);

	/* A successful exec must never return to the old Linux image. */
	bprm_execve_exit(bprm, ret);
}

static struct linux_binfmt human_format = {
	.module		= THIS_MODULE,
	.load_binary	= load_human_binary,
};

static int __init init_human_binfmt(void)
{
	register_binfmt(&human_format);
	return 0;
}
core_initcall(init_human_binfmt);
