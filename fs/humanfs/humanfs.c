// SPDX-License-Identifier: GPL-2.0
/* Access Human68k filesystems through the resident DOS. */

#include <linux/fs.h>
#include <linux/fs_context.h>
#include <linux/init.h>
#include <linux/iov_iter.h>
#include <linux/kernel.h>
#include <linux/mount.h>
#include <linux/mutex.h>
#include <linux/pagemap.h>
#include <linux/slab.h>
#include <linux/statfs.h>
#include <linux/time.h>

#include "humanfs.h"

#define HUMANFS_PATH_MAX	96
#define HUMANFS_IO_SIZE		4096

#define HUMAN_ATTR_RDONLY	0x01
#define HUMAN_ATTR_VOLUME	0x08
#define HUMAN_ATTR_DIRECTORY	0x10
#define HUMAN_ATTR_ARCHIVE	0x20
#define HUMAN_ATTR_ALL		0xff
#define HUMAN_DRV_MEDIA_INSERTED	BIT(1)

struct human_filbuf {
	u8 search_attr;
	u8 drive;
	u32 sector;
	u16 sectors_left;
	s16 offset;
	u8 search_name[8];
	u8 search_ext[3];
	u8 attr;
	u16 time;
	u16 date;
	u32 size;
	char name[23];
} __packed __aligned(2);

DEFINE_MUTEX(humanfs_dos_lock);

static inline int human_dos_drvctrl(unsigned int drive)
{
	register long ret __asm__("d0");

	__asm__ __volatile__(
		"move.w %1,%%sp@-\n\t"
		".word 0xff0f\n\t"
		"addq.l #2,%%sp"
		: "=r" (ret) : "d" (drive) : "cc", "memory");
	return ret;
}

#define HUMAN_DOS_PATH_CALL(name, opcode) \
static inline int name(const char *path) \
{ \
	register long ret __asm__("d0"); \
	__asm__ __volatile__("move.l %1,%%sp@-\n\t" opcode "\n\t" \
			     "addq.l #4,%%sp" \
		: "=r" (ret) : "a" (path) : "cc", "memory"); \
	return ret; \
}

HUMAN_DOS_PATH_CALL(human_dos_mkdir, ".word 0xff39")
HUMAN_DOS_PATH_CALL(human_dos_rmdir, ".word 0xff3a")
HUMAN_DOS_PATH_CALL(human_dos_delete, ".word 0xff41")

static inline int human_dos_create(const char *path)
{
	register long ret __asm__("d0");

	__asm__ __volatile__(
		"clr.w %%sp@-\n\tmove.l %1,%%sp@-\n\t.word 0xff3c\n\t"
		"addq.l #6,%%sp"
		: "=r" (ret) : "a" (path) : "cc", "memory");
	return ret;
}

static inline int human_dos_open(const char *path, unsigned int mode)
{
	register long ret __asm__("d0");

	__asm__ __volatile__(
		"move.w %2,%%sp@-\n\tmove.l %1,%%sp@-\n\t.word 0xff3d\n\t"
		"addq.l #6,%%sp"
		: "=r" (ret) : "a" (path), "d" (mode) : "cc", "memory");
	return ret;
}

static inline int human_dos_close(unsigned int fd)
{
	register long ret __asm__("d0");

	__asm__ __volatile__(
		"move.w %1,%%sp@-\n\t.word 0xff3e\n\taddq.l #2,%%sp"
		: "=r" (ret) : "d" (fd) : "cc", "memory");
	return ret;
}

static inline int human_dos_read(unsigned int fd, void *buf, unsigned int len)
{
	register long ret __asm__("d0");

	__asm__ __volatile__(
		"move.l %3,%%sp@-\n\tmove.l %2,%%sp@-\n\tmove.w %1,%%sp@-\n\t"
		".word 0xff3f\n\tlea %%sp@(10),%%sp"
		: "=r" (ret) : "d" (fd), "a" (buf), "d" (len)
		: "cc", "memory");
	return ret;
}

static inline int human_dos_write(unsigned int fd, const void *buf,
				  unsigned int len)
{
	register long ret __asm__("d0");

	__asm__ __volatile__(
		"move.l %3,%%sp@-\n\tmove.l %2,%%sp@-\n\tmove.w %1,%%sp@-\n\t"
		".word 0xff40\n\tlea %%sp@(10),%%sp"
		: "=r" (ret) : "d" (fd), "a" (buf), "d" (len)
		: "cc", "memory");
	return ret;
}

static inline long human_dos_seek(unsigned int fd, long offset,
				  unsigned int whence)
{
	register long ret __asm__("d0");

	__asm__ __volatile__(
		"move.w %3,%%sp@-\n\tmove.l %2,%%sp@-\n\tmove.w %1,%%sp@-\n\t"
		".word 0xff42\n\taddq.l #8,%%sp"
		: "=r" (ret) : "d" (fd), "d" (offset), "d" (whence)
		: "cc", "memory");
	return ret;
}

static inline int human_dos_files(struct human_filbuf *buf, const char *path)
{
	register long ret __asm__("d0");
	unsigned int attr = HUMAN_ATTR_ALL;

	__asm__ __volatile__(
		"move.w %3,%%sp@-\n\tmove.l %2,%%sp@-\n\tmove.l %1,%%sp@-\n\t"
		".word 0xff4e\n\tlea %%sp@(10),%%sp"
		: "=r" (ret) : "a" (buf), "a" (path), "d" (attr)
		: "cc", "memory");
	return ret;
}

static inline int human_dos_nfiles(struct human_filbuf *buf)
{
	register long ret __asm__("d0");

	__asm__ __volatile__(
		"move.l %1,%%sp@-\n\t.word 0xff4f\n\taddq.l #4,%%sp"
		: "=r" (ret) : "a" (buf) : "cc", "memory");
	return ret;
}

static inline int human_dos_rename(const char *old_path, const char *new_path)
{
	register long ret __asm__("d0");

	__asm__ __volatile__(
		"move.l %2,%%sp@-\n\tmove.l %1,%%sp@-\n\t.word 0xff86\n\t"
		"addq.l #8,%%sp"
		: "=r" (ret) : "a" (old_path), "a" (new_path)
		: "cc", "memory");
	return ret;
}

int humanfs_error(int error)
{
	switch (error) {
	case -2: case -3: case -18:
		return -ENOENT;
	case -4:
		return -EMFILE;
	case -5:
		return -EISDIR;
	case -6:
		return -EBADF;
	case -8:
		return -ENOMEM;
	case -15:
		return -ENODEV;
	case -19:
		return -EROFS;
	case -20: case -27: case -80:
		return -EEXIST;
	case -21:
		return -ENOTEMPTY;
	case -23: case -24:
		return -ENOSPC;
	case -25:
		return -ESPIPE;
	default:
		return error < 0 ? -EIO : error;
	}
}

static char *humanfs_child_path(const struct inode *dir,
				const struct qstr *name)
{
	const char *parent = dir->i_private;
	size_t plen = strlen(parent);
	char *path;

	if (name->len == 0 || name->len > 22 ||
	    plen + name->len + 2 > HUMANFS_PATH_MAX)
		return ERR_PTR(-ENAMETOOLONG);
	if (memchr(name->name, '/', name->len) ||
	    memchr(name->name, '\\', name->len) ||
	    memchr(name->name, ':', name->len))
		return ERR_PTR(-EINVAL);

	path = kmalloc(plen + name->len + 2, GFP_KERNEL);
	if (!path)
		return ERR_PTR(-ENOMEM);
	memcpy(path, parent, plen);
	if (plen && parent[plen - 1] != '\\')
		path[plen++] = '\\';
	memcpy(path + plen, name->name, name->len);
	path[plen + name->len] = '\0';
	return path;
}

static void humanfs_set_time(struct inode *inode, const struct human_filbuf *f)
{
	struct timespec64 ts = {
		.tv_sec = mktime64(1980 + ((f->date >> 9) & 0x7f),
				    (f->date >> 5) & 0x0f, f->date & 0x1f,
				    (f->time >> 11) & 0x1f,
				    (f->time >> 5) & 0x3f, (f->time & 0x1f) * 2),
	};

	inode_set_mtime_to_ts(inode, ts);
	inode_set_ctime_to_ts(inode, ts);
	inode_set_atime_to_ts(inode, ts);
}

static bool humanfs_executable_name(const char *path)
{
	size_t len = strlen(path);
	char suffix;

	if (len < 2 || path[len - 2] != '.')
		return false;
	suffix = path[len - 1] | 0x20;
	return suffix == 'x' || suffix == 'r';
}

static umode_t humanfs_file_mode(const char *path, bool readonly)
{
	umode_t mode = S_IFREG | (readonly ? 0444 : 0644);

	if (humanfs_executable_name(path))
		mode |= 0111;
	return mode;
}

static const struct inode_operations humanfs_dir_iops;
static const struct inode_operations humanfs_file_iops;
static const struct file_operations humanfs_dir_fops;
static const struct file_operations humanfs_file_fops;

static struct inode *humanfs_new_inode(struct super_block *sb, char *path,
				       umode_t mode, loff_t size,
				       const struct human_filbuf *f)
{
	struct inode *inode = new_inode(sb);

	if (!inode) {
		kfree(path);
		return ERR_PTR(-ENOMEM);
	}
	inode->i_ino = get_next_ino();
	inode->i_mode = mode;
	inode->i_private = path;
	i_uid_write(inode, 0);
	i_gid_write(inode, 0);
	if (S_ISDIR(mode)) {
		inode->i_op = &humanfs_dir_iops;
		inode->i_fop = &humanfs_dir_fops;
		set_nlink(inode, 2);
	} else {
		inode->i_op = &humanfs_file_iops;
		inode->i_fop = &humanfs_file_fops;
		inode->i_size = size;
	}
	if (f)
		humanfs_set_time(inode, f);
	else
		simple_inode_init_ts(inode);
	return inode;
}

static bool humanfs_drive_available(unsigned int drive)
{
	int ret;

	mutex_lock(&humanfs_dos_lock);
	ret = human_dos_drvctrl(drive);
	mutex_unlock(&humanfs_dos_lock);
	return ret >= 0 && (ret & HUMAN_DRV_MEDIA_INSERTED);
}

static struct dentry *humanfs_lookup(struct inode *dir, struct dentry *dentry,
				     unsigned int flags)
{
	struct human_filbuf f;
	struct inode *inode = NULL;
	char *path;
	int ret;

	if (!*(char *)dir->i_private) {
		unsigned int drive;

		if (dentry->d_name.len != 1)
			goto out;
		drive = dentry->d_name.name[0] | 0x20;
		if (drive < 'a' || drive > 'z' ||
		    !humanfs_drive_available(drive - 'a' + 1))
			goto out;
		path = kasprintf(GFP_KERNEL, "%c:\\", drive - 0x20);
		if (!path)
			return ERR_PTR(-ENOMEM);
		inode = humanfs_new_inode(dir->i_sb, path, S_IFDIR | 0755, 0, NULL);
		if (IS_ERR(inode))
			return ERR_CAST(inode);
		goto out;
	}

	path = humanfs_child_path(dir, &dentry->d_name);
	if (IS_ERR(path))
		return ERR_CAST(path);
	mutex_lock(&humanfs_dos_lock);
	ret = human_dos_files(&f, path);
	mutex_unlock(&humanfs_dos_lock);
	if (ret < 0) {
		kfree(path);
		if (humanfs_error(ret) != -ENOENT)
			return ERR_PTR(humanfs_error(ret));
		goto out;
	}
	if (f.attr & HUMAN_ATTR_VOLUME) {
		kfree(path);
		goto out;
	}
	inode = humanfs_new_inode(dir->i_sb, path,
		(f.attr & HUMAN_ATTR_DIRECTORY ? S_IFDIR | 0755 :
		 humanfs_file_mode(path, f.attr & HUMAN_ATTR_RDONLY)),
		f.size, &f);
	if (IS_ERR(inode))
		return ERR_CAST(inode);
out:
	d_add(dentry, inode);
	return NULL;
}

static int humanfs_root_iterate(struct file *file, struct dir_context *ctx)
{
	unsigned int drive;

	if (!dir_emit_dots(file, ctx))
		return 0;
	for (drive = max_t(loff_t, ctx->pos - 1, 1); drive <= 26; drive++) {
		char name = 'a' + drive - 1;

		ctx->pos = drive + 2;
		if (humanfs_drive_available(drive) &&
		    !dir_emit(ctx, &name, 1, drive + 1, DT_DIR))
			break;
	}
	return 0;
}

static int humanfs_dir_iterate(struct file *file, struct dir_context *ctx)
{
	struct inode *inode = file_inode(file);
	struct human_filbuf f;
	char pattern[HUMANFS_PATH_MAX];
	loff_t skip;
	int ret;

	if (!*(char *)inode->i_private)
		return humanfs_root_iterate(file, ctx);
	if (!dir_emit_dots(file, ctx))
		return 0;
	if (snprintf(pattern, sizeof(pattern), "%s%s*.*",
		     (char *)inode->i_private,
		     ((char *)inode->i_private)[strlen(inode->i_private) - 1] == '\\' ? "" : "\\") >= sizeof(pattern))
		return -ENAMETOOLONG;

	mutex_lock(&humanfs_dos_lock);
	ret = human_dos_files(&f, pattern);
	for (skip = 2; ret >= 0 && skip < ctx->pos; skip++)
		ret = human_dos_nfiles(&f);
	while (ret >= 0) {
		size_t len = strnlen(f.name, sizeof(f.name));
		unsigned int type = f.attr & HUMAN_ATTR_DIRECTORY ? DT_DIR : DT_REG;

		ctx->pos++;
		if (!(f.attr & HUMAN_ATTR_VOLUME) &&
		    strcmp(f.name, ".") && strcmp(f.name, "..") &&
		    !dir_emit(ctx, f.name, len, get_next_ino(), type))
			break;
		ret = human_dos_nfiles(&f);
	}
	mutex_unlock(&humanfs_dos_lock);
	return ret < 0 && humanfs_error(ret) != -ENOENT ? humanfs_error(ret) : 0;
}

static int humanfs_open(struct inode *inode, struct file *file)
{
	unsigned int mode = (file->f_mode & FMODE_WRITE) ?
		((file->f_mode & FMODE_READ) ? 2 : 1) : 0;
	int fd;

	mutex_lock(&humanfs_dos_lock);
	fd = human_dos_open(inode->i_private, mode);
	mutex_unlock(&humanfs_dos_lock);
	if (fd < 0)
		return humanfs_error(fd);
	file->private_data = (void *)(long)(fd + 1);
	return 0;
}

static int humanfs_release(struct inode *inode, struct file *file)
{
	int fd = (long)file->private_data - 1;
	int ret;

	mutex_lock(&humanfs_dos_lock);
	ret = human_dos_close(fd);
	mutex_unlock(&humanfs_dos_lock);
	return ret < 0 ? humanfs_error(ret) : 0;
}

static ssize_t humanfs_read_iter(struct kiocb *iocb, struct iov_iter *to)
{
	struct file *file = iocb->ki_filp;
	int fd = (long)file->private_data - 1;
	char *buf;
	ssize_t done = 0;

	buf = kmalloc(HUMANFS_IO_SIZE, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;
	mutex_lock(&humanfs_dos_lock);
	if (human_dos_seek(fd, iocb->ki_pos, 0) < 0) {
		done = -EIO;
		goto out;
	}
	while (iov_iter_count(to)) {
		size_t count = min_t(size_t, iov_iter_count(to), HUMANFS_IO_SIZE);
		int ret = human_dos_read(fd, buf, count);

		if (ret < 0) {
			done = done ?: humanfs_error(ret);
			break;
		}
		if (copy_to_iter(buf, ret, to) != ret) {
			done = done ?: -EFAULT;
			break;
		}
		done += ret;
		iocb->ki_pos += ret;
		if (ret < count)
			break;
	}
out:
	mutex_unlock(&humanfs_dos_lock);
	kfree(buf);
	return done;
}

static ssize_t humanfs_write_iter(struct kiocb *iocb, struct iov_iter *from)
{
	struct file *file = iocb->ki_filp;
	struct inode *inode = file_inode(file);
	int fd = (long)file->private_data - 1;
	char *buf;
	ssize_t done = 0;

	buf = kmalloc(HUMANFS_IO_SIZE, GFP_KERNEL);
	if (!buf)
		return -ENOMEM;
	mutex_lock(&humanfs_dos_lock);
	if (human_dos_seek(fd, iocb->ki_pos, 0) < 0) {
		done = -EIO;
		goto out;
	}
	while (iov_iter_count(from)) {
		size_t count = min_t(size_t, iov_iter_count(from), HUMANFS_IO_SIZE);
		int ret;

		if (copy_from_iter(buf, count, from) != count) {
			done = done ?: -EFAULT;
			break;
		}
		ret = human_dos_write(fd, buf, count);
		if (ret < 0) {
			done = done ?: humanfs_error(ret);
			break;
		}
		done += ret;
		iocb->ki_pos += ret;
		if (ret < count)
			break;
	}
	i_size_write(inode, max_t(loff_t, i_size_read(inode), iocb->ki_pos));
out:
	mutex_unlock(&humanfs_dos_lock);
	kfree(buf);
	return done;
}

static int humanfs_create(struct mnt_idmap *idmap, struct inode *dir,
			  struct dentry *dentry, umode_t mode, bool excl)
{
	char *path = humanfs_child_path(dir, &dentry->d_name);
	struct inode *inode;
	int fd;

	if (IS_ERR(path))
		return PTR_ERR(path);
	mutex_lock(&humanfs_dos_lock);
	fd = human_dos_create(path);
	if (fd >= 0)
		human_dos_close(fd);
	mutex_unlock(&humanfs_dos_lock);
	if (fd < 0) {
		kfree(path);
		return humanfs_error(fd);
	}
	inode = humanfs_new_inode(dir->i_sb, path,
				  humanfs_file_mode(path, false), 0, NULL);
	if (IS_ERR(inode))
		return PTR_ERR(inode);
	d_instantiate(dentry, inode);
	return 0;
}

static struct dentry *humanfs_mkdir(struct mnt_idmap *idmap, struct inode *dir,
				    struct dentry *dentry, umode_t mode)
{
	char *path = humanfs_child_path(dir, &dentry->d_name);
	struct inode *inode;
	int ret;

	if (IS_ERR(path))
		return ERR_CAST(path);
	mutex_lock(&humanfs_dos_lock);
	ret = human_dos_mkdir(path);
	mutex_unlock(&humanfs_dos_lock);
	if (ret < 0) {
		kfree(path);
		return ERR_PTR(humanfs_error(ret));
	}
	inode = humanfs_new_inode(dir->i_sb, path, S_IFDIR | 0755, 0, NULL);
	if (IS_ERR(inode))
		return ERR_CAST(inode);
	d_instantiate(dentry, inode);
	inc_nlink(dir);
	return dentry;
}

static int humanfs_remove(struct inode *dir, struct dentry *dentry, bool is_dir)
{
	int ret;

	mutex_lock(&humanfs_dos_lock);
	ret = is_dir ? human_dos_rmdir(d_inode(dentry)->i_private) :
		       human_dos_delete(d_inode(dentry)->i_private);
	mutex_unlock(&humanfs_dos_lock);
	if (ret < 0)
		return humanfs_error(ret);
	if (is_dir)
		drop_nlink(dir);
	clear_nlink(d_inode(dentry));
	return 0;
}

static int humanfs_unlink(struct inode *dir, struct dentry *dentry)
{
	return humanfs_remove(dir, dentry, false);
}

static int humanfs_rmdir(struct inode *dir, struct dentry *dentry)
{
	return humanfs_remove(dir, dentry, true);
}

static int humanfs_rename(struct mnt_idmap *idmap,
			  struct inode *old_dir, struct dentry *old_dentry,
			  struct inode *new_dir, struct dentry *new_dentry,
			  unsigned int flags)
{
	char *new_path;
	char *old_path = d_inode(old_dentry)->i_private;
	int ret;

	if (flags & ~RENAME_NOREPLACE)
		return -EINVAL;
	new_path = humanfs_child_path(new_dir, &new_dentry->d_name);
	if (IS_ERR(new_path))
		return PTR_ERR(new_path);
	mutex_lock(&humanfs_dos_lock);
	ret = human_dos_rename(old_path, new_path);
	mutex_unlock(&humanfs_dos_lock);
	if (ret < 0) {
		kfree(new_path);
		return humanfs_error(ret);
	}
	if (S_ISREG(d_inode(old_dentry)->i_mode)) {
		d_inode(old_dentry)->i_mode &= ~0111;
		if (humanfs_executable_name(new_path))
			d_inode(old_dentry)->i_mode |= 0111;
	}
	d_inode(old_dentry)->i_private = new_path;
	kfree(old_path);
	return 0;
}

static int humanfs_setattr(struct mnt_idmap *idmap, struct dentry *dentry,
			   struct iattr *attr)
{
	struct inode *inode = d_inode(dentry);
	int fd, ret = 0;

	ret = setattr_prepare(idmap, dentry, attr);
	if (ret)
		return ret;
	if (attr->ia_valid & ATTR_SIZE) {
		mutex_lock(&humanfs_dos_lock);
		fd = human_dos_open(inode->i_private, 1);
		if (fd >= 0 && human_dos_seek(fd, attr->ia_size, 0) < 0)
			ret = -EIO;
		if (fd >= 0 && !ret && human_dos_write(fd, "", 0) < 0)
			ret = -EIO;
		if (fd >= 0)
			human_dos_close(fd);
		else
			ret = humanfs_error(fd);
		mutex_unlock(&humanfs_dos_lock);
		if (ret)
			return ret;
		truncate_setsize(inode, attr->ia_size);
	}
	setattr_copy(idmap, inode, attr);
	mark_inode_dirty(inode);
	return 0;
}

static const struct inode_operations humanfs_dir_iops = {
	.lookup		= humanfs_lookup,
	.create		= humanfs_create,
	.mkdir		= humanfs_mkdir,
	.unlink		= humanfs_unlink,
	.rmdir		= humanfs_rmdir,
	.rename		= humanfs_rename,
};

static const struct inode_operations humanfs_file_iops = {
	.setattr	= humanfs_setattr,
};

static const struct file_operations humanfs_dir_fops = {
	.owner		= THIS_MODULE,
	.iterate_shared	= humanfs_dir_iterate,
	.llseek		= generic_file_llseek,
};

static const struct file_operations humanfs_file_fops = {
	.owner		= THIS_MODULE,
	.open		= humanfs_open,
	.release	= humanfs_release,
	.read_iter	= humanfs_read_iter,
	.write_iter	= humanfs_write_iter,
	.llseek		= generic_file_llseek,
};

static void humanfs_evict_inode(struct inode *inode)
{
	truncate_inode_pages_final(&inode->i_data);
	clear_inode(inode);
	kfree(inode->i_private);
}

static const struct super_operations humanfs_super_ops = {
	.statfs		= simple_statfs,
	.evict_inode	= humanfs_evict_inode,
};

static int humanfs_fill_super(struct super_block *sb, struct fs_context *fc)
{
	struct inode *root;
	char *path = kstrdup("", GFP_KERNEL);

	if (!path)
		return -ENOMEM;
	sb->s_magic = HUMANFS_MAGIC;
	sb->s_op = &humanfs_super_ops;
	sb->s_maxbytes = U32_MAX;
	sb->s_blocksize = 512;
	sb->s_blocksize_bits = 9;
	sb->s_d_flags = DCACHE_DONTCACHE;
	root = humanfs_new_inode(sb, path, S_IFDIR | 0755, 0, NULL);
	if (IS_ERR(root))
		return PTR_ERR(root);
	sb->s_root = d_make_root(root);
	return sb->s_root ? 0 : -ENOMEM;
}

static int humanfs_get_tree(struct fs_context *fc)
{
	return get_tree_nodev(fc, humanfs_fill_super);
}

static const struct fs_context_operations humanfs_context_ops = {
	.get_tree = humanfs_get_tree,
};

static int humanfs_init_fs_context(struct fs_context *fc)
{
	fc->ops = &humanfs_context_ops;
	return 0;
}

static struct file_system_type humanfs_type = {
	.owner			= THIS_MODULE,
	.name			= "humanfs",
	.init_fs_context	= humanfs_init_fs_context,
	.kill_sb		= kill_anon_super,
};

static int __init humanfs_init(void)
{
	return register_filesystem(&humanfs_type);
}
fs_initcall(humanfs_init);
