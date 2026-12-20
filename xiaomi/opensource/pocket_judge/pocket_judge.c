// SPDX-License-Identifier: GPL-2.0-only
/*
 * Pocket judge: sysfs interface used by the pocket bridge system service.
 *
 * While the device is in a pocket, disable the touch and fingerprint IRQs to
 * save power; re-enable them when it leaves the pocket.
 */
#include <linux/device.h>
#include <linux/init.h>
#include <linux/kobject.h>
#include <linux/kstrtox.h>
#include <linux/module.h>
#include <linux/sysfs.h>

/* Provided by focaltech_ts_i2c.ko and xiaomi_fp.ko */
void fts_pocket_set(bool in_pocket);
void fp_set_pocket_mode(bool in_pocket);

static bool pocket_judge_inpocket;
static struct kobject *pocket_judge_kobj;

static void pocket_judge_update(void)
{
	fts_pocket_set(pocket_judge_inpocket);
	fp_set_pocket_mode(pocket_judge_inpocket);
}

static ssize_t inpocket_show(struct device *dev, struct device_attribute *attr,
			     char *buf)
{
	return sysfs_emit(buf, "%d\n", pocket_judge_inpocket);
}

static ssize_t inpocket_store(struct device *dev, struct device_attribute *attr,
			      const char *buf, size_t size)
{
	bool state;
	int ret;

	ret = kstrtobool(buf, &state);
	if (ret)
		return ret;

	if (pocket_judge_inpocket != state) {
		pocket_judge_inpocket = state;
		pocket_judge_update();
	}

	return size;
}

static DEVICE_ATTR_RW(inpocket);

static struct attribute *pocket_judge_class_attrs[] = {
	&dev_attr_inpocket.attr,
	NULL,
};

static const struct attribute_group pocket_judge_attr_group = {
	.attrs = pocket_judge_class_attrs,
};

static int __init pocket_judge_init(void)
{
	int ret;

	pocket_judge_kobj = kobject_create_and_add("pocket_judge", kernel_kobj);
	if (!pocket_judge_kobj)
		return -ENOMEM;

	ret = sysfs_create_group(pocket_judge_kobj, &pocket_judge_attr_group);
	if (ret)
		kobject_put(pocket_judge_kobj);

	return ret;
}

static void __exit pocket_judge_exit(void)
{
	sysfs_remove_group(pocket_judge_kobj, &pocket_judge_attr_group);
	kobject_put(pocket_judge_kobj);
}

module_init(pocket_judge_init);
module_exit(pocket_judge_exit);

MODULE_DESCRIPTION("Pocket judge for touch and fingerprint IRQs");
MODULE_LICENSE("GPL");
