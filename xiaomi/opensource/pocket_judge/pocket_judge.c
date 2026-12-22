// SPDX-License-Identifier: GPL-2.0-only
/*
 * Pocket judge: sysfs interface used by the PocketJudge system app.
 *
 * The app writes '1' while the device is in a pocket and '0' when it leaves.
 * While in a pocket, disable touch and fingerprint IRQs and grab the button
 * input devices so key presses are not reported.  Holding the power button
 * for two seconds acts as a "safe door": inputs are re-enabled and the
 * special state '2' is reported until the app acknowledges it with '0'.
 */
#include <linux/compiler.h>
#include <linux/device.h>
#include <linux/init.h>
#include <linux/input.h>
#include <linux/kernel.h>
#include <linux/kobject.h>
#include <linux/ktime.h>
#include <linux/list.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/sysfs.h>
#include <linux/workqueue.h>

/*
 * Provided by focaltech_ts_i2c.ko and xiaomi_fp.ko.  Resolve them lazily with
 * symbol_get() because vendor modules are loaded in parallel, so this module
 * may load before them.
 */
void fts_pocket_set(bool in_pocket);
void fp_set_pocket_mode(bool in_pocket);

#define POCKET_JUDGE_SAFE_DOOR_HOLD_MS	2000

struct pocket_input {
	struct input_handle handle;
	struct list_head node;
	bool grabbed;
	bool power_pressed;
	ktime_t power_press_time;
};

static bool pocket_judge_inpocket;
static char pocket_judge_state = '0';
static bool pocket_judge_exiting;
static struct kobject *pocket_judge_kobj;
static DEFINE_MUTEX(pocket_judge_lock);
static DEFINE_MUTEX(pocket_inputs_lock);
static LIST_HEAD(pocket_inputs);
static struct work_struct pocket_force_disable_work;

/*
 * symbol_get() returns the raw function entry, while the kernel's cross-DSO
 * CFI checks expect the function's CFI jump table entry.  The prototypes
 * below match the exported functions, so skip the call-site CFI check.
 */
static void __nocfi pocket_judge_notify_drivers(bool in_pocket)
{
	void (*fts_set)(bool) = symbol_get(fts_pocket_set);
	void (*fp_set)(bool) = symbol_get(fp_set_pocket_mode);

	if (fts_set) {
		fts_set(in_pocket);
		symbol_put(fts_pocket_set);
	}

	if (fp_set) {
		fp_set(in_pocket);
		symbol_put(fp_set_pocket_mode);
	}
}

static void pocket_input_grab(struct pocket_input *pi, bool grab)
{
	int ret;

	if (pi->grabbed == grab)
		return;

	if (grab) {
		ret = input_grab_device(&pi->handle);
		if (ret) {
			pr_warn("pocket_judge: failed to grab %s: %d\n",
				pi->handle.dev->name, ret);
			return;
		}
		pi->grabbed = true;
	} else {
		input_release_device(&pi->handle);
		pi->grabbed = false;
	}
}

static void pocket_inputs_grab_all(bool grab)
{
	struct pocket_input *pi;

	mutex_lock(&pocket_inputs_lock);
	list_for_each_entry(pi, &pocket_inputs, node)
		pocket_input_grab(pi, grab);
	mutex_unlock(&pocket_inputs_lock);
}

static void pocket_input_event(struct input_handle *handle, unsigned int type,
			       unsigned int code, int value)
{
	struct pocket_input *pi = handle->private;
	ktime_t elapsed;

	if (type != EV_KEY || code != KEY_POWER)
		return;

	if (value == 1) {
		pi->power_press_time = ktime_get();
		pi->power_pressed = true;
	} else if (value == 0 && pi->power_pressed) {
		elapsed = ktime_sub(ktime_get(), pi->power_press_time);
		pi->power_pressed = false;
		if (READ_ONCE(pocket_judge_inpocket) &&
		    !READ_ONCE(pocket_judge_exiting) &&
		    ktime_to_ms(elapsed) >= POCKET_JUDGE_SAFE_DOOR_HOLD_MS)
			schedule_work(&pocket_force_disable_work);
	}
}

static bool pocket_input_match(struct input_handler *handler,
			       struct input_dev *dev)
{
	if (!dev->name)
		return false;

	return !strcmp(dev->name, "qpnp_pon") ||
	       !strcmp(dev->name, "gpio-keys") ||
	       !strcmp(dev->name, "gpio_keys");
}

static const struct input_device_id pocket_input_ids[] = {
	{
		.flags = INPUT_DEVICE_ID_MATCH_EVBIT,
		.evbit = { BIT_MASK(EV_KEY) },
	},
	{ },
};

static int pocket_input_connect(struct input_handler *handler,
				struct input_dev *dev,
				const struct input_device_id *id)
{
	struct pocket_input *pi;
	int ret;

	pi = kzalloc(sizeof(*pi), GFP_KERNEL);
	if (!pi)
		return -ENOMEM;

	pi->handle.dev = dev;
	pi->handle.handler = handler;
	pi->handle.name = "pocket_judge";
	pi->handle.private = pi;

	ret = input_register_handle(&pi->handle);
	if (ret) {
		kfree(pi);
		return ret;
	}

	mutex_lock(&pocket_inputs_lock);
	list_add_tail(&pi->node, &pocket_inputs);
	if (READ_ONCE(pocket_judge_inpocket) && !READ_ONCE(pocket_judge_exiting))
		pocket_input_grab(pi, true);
	mutex_unlock(&pocket_inputs_lock);

	return 0;
}

static void pocket_input_disconnect(struct input_handle *handle)
{
	struct pocket_input *pi = handle->private;

	mutex_lock(&pocket_inputs_lock);
	list_del(&pi->node);
	pocket_input_grab(pi, false);
	mutex_unlock(&pocket_inputs_lock);

	input_unregister_handle(handle);
	kfree(pi);
}

static struct input_handler pocket_input_handler = {
	.event = pocket_input_event,
	.match = pocket_input_match,
	.connect = pocket_input_connect,
	.disconnect = pocket_input_disconnect,
	.name = "pocket_judge",
	.id_table = pocket_input_ids,
};

static void pocket_force_disable_workfn(struct work_struct *work)
{
	mutex_lock(&pocket_judge_lock);
	if (!pocket_judge_inpocket) {
		mutex_unlock(&pocket_judge_lock);
		return;
	}

	/* Safe door: re-enable inputs and report the special state to the app. */
	WRITE_ONCE(pocket_judge_inpocket, false);
	pocket_judge_state = '2';
	pocket_inputs_grab_all(false);
	pocket_judge_notify_drivers(false);
	mutex_unlock(&pocket_judge_lock);
}

static ssize_t inpocket_show(struct device *dev, struct device_attribute *attr,
			     char *buf)
{
	return sysfs_emit(buf, "%c\n", READ_ONCE(pocket_judge_state));
}

static ssize_t inpocket_store(struct device *dev, struct device_attribute *attr,
			      const char *buf, size_t size)
{
	char val;

	if (size < 1)
		return size;
	val = buf[0];

	mutex_lock(&pocket_judge_lock);
	switch (val) {
	case '0':
		if (pocket_judge_state == '2') {
			/* Safe door already re-enabled the inputs. */
			pocket_judge_state = '0';
			break;
		}
		if (pocket_judge_inpocket) {
			WRITE_ONCE(pocket_judge_inpocket, false);
			pocket_judge_state = '0';
			pocket_inputs_grab_all(false);
			pocket_judge_notify_drivers(false);
		} else {
			pocket_judge_state = '0';
		}
		break;
	case '1':
		if (!pocket_judge_inpocket) {
			WRITE_ONCE(pocket_judge_inpocket, true);
			pocket_judge_state = '1';
			pocket_inputs_grab_all(true);
			pocket_judge_notify_drivers(true);
		} else {
			pocket_judge_state = '1';
		}
		break;
	default:
		break;
	}
	mutex_unlock(&pocket_judge_lock);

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

	INIT_WORK(&pocket_force_disable_work, pocket_force_disable_workfn);

	pocket_judge_kobj = kobject_create_and_add("pocket_judge", kernel_kobj);
	if (!pocket_judge_kobj)
		return -ENOMEM;

	ret = sysfs_create_group(pocket_judge_kobj, &pocket_judge_attr_group);
	if (ret)
		goto err_put_kobj;

	ret = input_register_handler(&pocket_input_handler);
	if (ret)
		goto err_remove_group;

	return 0;

err_remove_group:
	sysfs_remove_group(pocket_judge_kobj, &pocket_judge_attr_group);
err_put_kobj:
	kobject_put(pocket_judge_kobj);
	return ret;
}

static void __exit pocket_judge_exit(void)
{
	WRITE_ONCE(pocket_judge_exiting, true);

	sysfs_remove_group(pocket_judge_kobj, &pocket_judge_attr_group);
	cancel_work_sync(&pocket_force_disable_work);
	input_unregister_handler(&pocket_input_handler);

	mutex_lock(&pocket_judge_lock);
	if (pocket_judge_inpocket) {
		WRITE_ONCE(pocket_judge_inpocket, false);
		pocket_judge_state = '0';
		pocket_judge_notify_drivers(false);
	}
	mutex_unlock(&pocket_judge_lock);

	kobject_put(pocket_judge_kobj);
}

module_init(pocket_judge_init);
module_exit(pocket_judge_exit);

MODULE_DESCRIPTION("Pocket judge for touch and fingerprint IRQs");
MODULE_LICENSE("GPL");
