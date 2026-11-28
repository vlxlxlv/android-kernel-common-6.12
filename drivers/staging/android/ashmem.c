// SPDX-License-Identifier: GPL-2.0
/*
 * Anonymous Shared Memory Subsystem, ashmem
 *
 * Copyright (C) 2026 xtrbasement
 */
#include <linux/module.h>
#include <linux/miscdevice.h>
#include <linux/fs.h>
#include <linux/mm.h>
#include <linux/mman.h>
#include <linux/shmem_fs.h>
#include <linux/slab.h>
#include <linux/mutex.h>
#include <linux/uaccess.h>
#include <linux/ioctl.h>

#define ASHMEM_NAME_LEN		256
#define ASHMEM_NAME_PREFIX	"dev/ashmem/"
#define ASHMEM_NAME_PREFIX_LEN	(sizeof(ASHMEM_NAME_PREFIX) - 1)
#define ASHMEM_FULL_NAME_LEN	(ASHMEM_NAME_LEN + ASHMEM_NAME_PREFIX_LEN)

#define __ASHMEMIOC		0x77
#define ASHMEM_SET_NAME		_IOW(__ASHMEMIOC, 1, char[ASHMEM_NAME_LEN])
#define ASHMEM_GET_NAME		_IOR(__ASHMEMIOC, 2, char[ASHMEM_NAME_LEN])
#define ASHMEM_SET_SIZE		_IOW(__ASHMEMIOC, 3, size_t)
#define ASHMEM_GET_SIZE		_IO(__ASHMEMIOC, 4)
#define ASHMEM_SET_PROT_MASK	_IOW(__ASHMEMIOC, 5, unsigned long)
#define ASHMEM_GET_PROT_MASK	_IO(__ASHMEMIOC, 6)
#define ASHMEM_PIN		_IOW(__ASHMEMIOC, 7, struct ashmem_pin)
#define ASHMEM_UNPIN		_IOW(__ASHMEMIOC, 8, struct ashmem_pin)
#define ASHMEM_GET_PIN_STATUS	_IO(__ASHMEMIOC, 9)
#define ASHMEM_PURGE_ALL_CACHES	_IO(__ASHMEMIOC, 10)
#define ASHMEM_GET_FILE_ID	_IOR(__ASHMEMIOC, 11, unsigned long)

#define ASHMEM_NOT_PURGED	0
#define ASHMEM_IS_PINNED	1

struct ashmem_pin {
	__u32 offset;
	__u32 len;
};

struct ashmem_area {
	char name[ASHMEM_FULL_NAME_LEN];
	struct file *file;
	size_t size;
	unsigned long prot_mask;
	struct mutex lock;
};

static int ashmem_open(struct inode *inode, struct file *file)
{
	struct ashmem_area *asma;

	asma = kzalloc(sizeof(*asma), GFP_KERNEL);
	if (!asma)
		return -ENOMEM;

	memcpy(asma->name, ASHMEM_NAME_PREFIX, ASHMEM_NAME_PREFIX_LEN);
	asma->prot_mask = PROT_READ | PROT_WRITE | PROT_EXEC;
	mutex_init(&asma->lock);
	file->private_data = asma;
	return 0;
}

static int ashmem_release(struct inode *inode, struct file *file)
{
	struct ashmem_area *asma = file->private_data;

	if (asma) {
		if (asma->file)
			fput(asma->file);
		kfree(asma);
	}
	return 0;
}

static int ashmem_mmap(struct file *file, struct vm_area_struct *vma)
{
	struct ashmem_area *asma = file->private_data;
	int ret = 0;

	mutex_lock(&asma->lock);
	if (!asma->size) {
		ret = -EINVAL;
		goto out;
	}
	if (!asma->file) {
		struct file *vmfile = shmem_file_setup(asma->name, asma->size,
						       vma->vm_flags);
		if (IS_ERR(vmfile)) {
			ret = PTR_ERR(vmfile);
			goto out;
		}
		asma->file = vmfile;
	}
	get_file(asma->file);
	vma_set_file(vma, asma->file);
	ret = call_mmap(asma->file, vma);
out:
	mutex_unlock(&asma->lock);
	return ret;
}

static long ashmem_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct ashmem_area *asma = file->private_data;
	long ret = -ENOTTY;

	switch (cmd) {
	case ASHMEM_SET_NAME: {
		char local_name[ASHMEM_NAME_LEN];
		if (strncpy_from_user(local_name, (void __user *)arg,
				      ASHMEM_NAME_LEN) < 0)
			return -EFAULT;
		local_name[ASHMEM_NAME_LEN - 1] = '\0';
		mutex_lock(&asma->lock);
		if (asma->file) {
			ret = -EINVAL;
		} else {
			strscpy(asma->name + ASHMEM_NAME_PREFIX_LEN,
				local_name, ASHMEM_NAME_LEN);
			ret = 0;
		}
		mutex_unlock(&asma->lock);
		break;
	}
	case ASHMEM_GET_NAME: {
		char local_name[ASHMEM_NAME_LEN];
		mutex_lock(&asma->lock);
		if (asma->name[ASHMEM_NAME_PREFIX_LEN] != '\0')
			strscpy(local_name, asma->name + ASHMEM_NAME_PREFIX_LEN,
				ASHMEM_NAME_LEN);
		else
			strscpy(local_name, "none", ASHMEM_NAME_LEN);
		mutex_unlock(&asma->lock);
		ret = copy_to_user((void __user *)arg, local_name,
				   strlen(local_name) + 1) ? -EFAULT : 0;
		break;
	}
	case ASHMEM_SET_SIZE:
		mutex_lock(&asma->lock);
		if (!asma->file) {
			asma->size = (size_t)arg;
			ret = 0;
		} else {
			ret = -EINVAL;
		}
		mutex_unlock(&asma->lock);
		break;
	case ASHMEM_GET_SIZE:
		ret = asma->size;
		break;
	case ASHMEM_SET_PROT_MASK:
		mutex_lock(&asma->lock);
		if ((asma->prot_mask & arg) == arg) {
			asma->prot_mask = arg;
			ret = 0;
		} else {
			ret = -EINVAL;
		}
		mutex_unlock(&asma->lock);
		break;
	case ASHMEM_GET_PROT_MASK:
		ret = asma->prot_mask;
		break;
	case ASHMEM_PIN:
	case ASHMEM_UNPIN:
		ret = ASHMEM_NOT_PURGED;
		break;
	case ASHMEM_GET_PIN_STATUS:
		ret = ASHMEM_IS_PINNED;
		break;
	case ASHMEM_PURGE_ALL_CACHES:
		ret = 0;
		break;
	case ASHMEM_GET_FILE_ID: {
		unsigned long id = (unsigned long)asma;
		ret = copy_to_user((void __user *)arg, &id, sizeof(id)) ? -EFAULT : 0;
		break;
	}
	}
	return ret;
}

static const struct file_operations ashmem_fops = {
	.owner		= THIS_MODULE,
	.open		= ashmem_open,
	.release	= ashmem_release,
	.mmap		= ashmem_mmap,
	.unlocked_ioctl	= ashmem_ioctl,
	.compat_ioctl	= ashmem_ioctl,
};

static struct miscdevice ashmem_misc = {
	.minor	= MISC_DYNAMIC_MINOR,
	.name	= "ashmem",
	.fops	= &ashmem_fops,
	.mode	= 0666,
};

static int __init ashmem_compat_init(void)
{
	int ret = misc_register(&ashmem_misc);
	if (!ret)
		pr_info("ashmem_compat: /dev/ashmem registered\n");
	return ret;
}

static void __exit ashmem_compat_exit(void)
{
	misc_deregister(&ashmem_misc);
}


bool is_ashmem_file(struct file *file)
{
	return file && file->f_op == &ashmem_fops;
}
EXPORT_SYMBOL_GPL(is_ashmem_file);

int ashmem_area_name(struct file *file, char *name)
{
	struct ashmem_area *asma;

	if (!is_ashmem_file(file))
		return -EINVAL;
	asma = file->private_data;
	mutex_lock(&asma->lock);
	strscpy(name, asma->name, ASHMEM_FULL_NAME_LEN);
	mutex_unlock(&asma->lock);
	return 0;
}
EXPORT_SYMBOL_GPL(ashmem_area_name);

long ashmem_area_size(struct file *file)
{
	struct ashmem_area *asma;
	long size;

	if (!is_ashmem_file(file))
		return -EINVAL;
	asma = file->private_data;
	mutex_lock(&asma->lock);
	size = asma->size;
	mutex_unlock(&asma->lock);
	return size;
}
EXPORT_SYMBOL_GPL(ashmem_area_size);

struct file *ashmem_area_vmfile(struct file *file)
{
	struct ashmem_area *asma;
	struct file *vmfile;

	if (!is_ashmem_file(file))
		return NULL;
	asma = file->private_data;
	mutex_lock(&asma->lock);
	vmfile = asma->file;
	if (vmfile)
		get_file(vmfile);
	mutex_unlock(&asma->lock);
	return vmfile;
}
EXPORT_SYMBOL_GPL(ashmem_area_vmfile);

long ashmem_memfd_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	switch (cmd) {
	case ASHMEM_GET_SIZE:
		return i_size_read(file_inode(file));
	case ASHMEM_GET_PROT_MASK:
		return PROT_READ | PROT_WRITE | PROT_EXEC;
	case ASHMEM_SET_PROT_MASK:
	case ASHMEM_SET_NAME:
	case ASHMEM_SET_SIZE:
	case ASHMEM_PIN:
	case ASHMEM_UNPIN:
		return ASHMEM_NOT_PURGED;
	case ASHMEM_GET_PIN_STATUS:
		return ASHMEM_IS_PINNED;
	case ASHMEM_PURGE_ALL_CACHES:
		return 0;
	case ASHMEM_GET_FILE_ID: {
		unsigned long id = (unsigned long)file_inode(file);
		if (copy_to_user((void __user *)arg, &id, sizeof(id)))
			return -EFAULT;
		return 0;
	}
	default:
		return -ENOTTY;
	}
}
EXPORT_SYMBOL_GPL(ashmem_memfd_ioctl);

module_init(ashmem_compat_init);
module_exit(ashmem_compat_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("C /dev/ashmem compatibility driver for Linux 6.12");
