// SPDX-License-Identifier: GPL-2.0-only
// P751DM2, BIOS 1.06.13. EC protocol reference: rafaelgieschke/clevo-xsm-wmi
// 55dd011a226a0d9e8a44eee4cf52d92efbcceeb1, module/clevo-xsm-wmi.c
#include <linux/acpi.h>
#include <linux/dmi.h>
#include <linux/hwmon.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/platform_device.h>
#include <linux/reboot.h>
#include <linux/suspend.h>
#include <linux/workqueue.h>

#include <linux/jiffies.h>

static DEFINE_MUTEX(lock);
static unsigned int owned; /* Commanded channels, not EC mode feedback */
static unsigned long deadline;
static u8 peak[2];
static bool blocked;
static struct platform_device *pdev;
static struct device *hw;

static int sample(int ch, bool rpm, long *val)
{
	u8 hi, lo, check, reg = 0xd0 + 2 * ch;
	int i, ret;
	if (!rpm) {
		ret = ec_read(0xce + ch, &lo);
		if (!ret)
			*val = lo;
		return ret;
	}
	for (i = 0; i < 3; i++) {
		if ((ret = ec_read(reg, &hi)) ||
		    (ret = ec_read(reg + 1, &lo)) ||
		    (ret = ec_read(reg, &check)))
			return ret;
		if (hi == check) {
			unsigned int period = (hi << 8) | lo;
			*val = !period || period == 0xffff ? 0 : 2156220 / period;
			return 0;
		}
	}
	return -EAGAIN;
}

static umode_t visible(const void *data, enum hwmon_sensor_types type,
		       u32 attr, int ch)
{
	return 0444;
}

static int read_value(struct device *dev, enum hwmon_sensor_types type,
		      u32 attr, int ch, long *val)
{
	int ret;
	mutex_lock(&lock);
	ret = sample(ch, type == hwmon_fan, val);
	mutex_unlock(&lock);
	return ret;
}

static int label(struct device *dev, enum hwmon_sensor_types type,
		 u32 attr, int ch, const char **str)
{
	*str = ch ? "GPU" : "CPU";
	return 0;
}

static const struct hwmon_ops ops = {
	.is_visible = visible, .read = read_value, .read_string = label,
};
static const struct hwmon_channel_info * const channels[] = {
	HWMON_CHANNEL_INFO(fan, HWMON_F_INPUT | HWMON_F_LABEL,
			   HWMON_F_INPUT | HWMON_F_LABEL),
	HWMON_CHANNEL_INFO(pwm, HWMON_PWM_INPUT, HWMON_PWM_INPUT),
	NULL
};
static const struct hwmon_chip_info chip = { .ops = &ops, .info = channels };

/* The two setpoints share a single lease. Zero releases a channel.
 * Use only the verified 0x99 fan protocol, never arbitrary register writes.
 */
static int release_locked(int i)
{
	u8 cmd[] = { 0xff, i + 1 };
	int ret;
	if (!(owned & BIT(i)))
		return 0;
	ret = ec_transaction(0x99, cmd, sizeof(cmd), NULL, 0);
	if (!ret) {
		owned &= ~BIT(i);
		peak[i] = 0;
	} else {
		pr_err_ratelimited("p751: fan %d auto failed: %d\n", i + 1, ret);
	}
	return ret;
}

static int restore_locked(void)
{
	int a = release_locked(0);
	int b = release_locked(1);
	return a ? a : b;
}

static void expire(struct work_struct *work);
static DECLARE_DELAYED_WORK(timer_work, expire);
static void expire(struct work_struct *work)
{
	unsigned long now;
	mutex_lock(&lock);
	now = jiffies;
	if (!blocked && owned) {
		if (time_before(now, deadline)) {
			mod_delayed_work(system_wq, &timer_work, deadline - now);
		} else {
			pr_warn_ratelimited("p751: lease expired (mask %u), requesting EC auto\n", owned);
			if (restore_locked())
				mod_delayed_work(system_wq, &timer_work, HZ);
		}
	}
	mutex_unlock(&lock);
}

static int apply_locked(int i, unsigned int target)
{
	long rpm, pwm;
	u8 cmd[2];
	int ret;
	if (!target)
		return release_locked(i);
	ret = sample(i, true, &rpm);
	if (ret)
		return ret;
	ret = sample(i, false, &pwm);
	if (ret)
		return ret;
	if (rpm < 500 || rpm > 8000 || pwm < 20 || pwm > 255)
		return -ERANGE;
	if (target <= pwm || target <= peak[i])
		return 0;
	cmd[0] = i + 1;
	cmd[1] = target;
	owned |= BIT(i);
	peak[i] = target;
	return ec_transaction(0x99, cmd, sizeof(cmd), NULL, 0);
}

static ssize_t lease_store(struct device *dev, struct device_attribute *attr,
			   const char *buf, size_t count)
{
	unsigned int a, b;
	char extra;
	int ret;
	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	if (sscanf(buf, "%3u %3u %c", &a, &b, &extra) != 2 ||
	    (a && (a < 80 || a > 255)) || (b && (b < 80 || b > 255)))
		return -EINVAL;
	mutex_lock(&lock);
	if (blocked) {
		ret = -EBUSY;
		goto out;
	}
	ret = apply_locked(0, a);
	if (!ret)
		ret = apply_locked(1, b);
	if (ret) {
		deadline = jiffies;
		if (restore_locked())
			mod_delayed_work(system_wq, &timer_work, HZ);
	} else if (owned) {
		deadline = jiffies + 6 * HZ;
		mod_delayed_work(system_wq, &timer_work, 6 * HZ);
	}
out:
	mutex_unlock(&lock);
	return ret ? ret : count;
}
static DEVICE_ATTR_WO(lease);

static ssize_t managed_mask_show(struct device *dev, struct device_attribute *attr,
				 char *buf)
{
	return sysfs_emit(buf, "%u\n", READ_ONCE(owned));
}
static DEVICE_ATTR_RO(managed_mask);
static struct attribute *control_attrs[] = {
	&dev_attr_lease.attr, &dev_attr_managed_mask.attr, NULL
};
static const struct attribute_group control_group = { .attrs = control_attrs };

static int stop_control(void)
{
	int ret;
	mutex_lock(&lock);
	blocked = true;
	ret = restore_locked();
	mutex_unlock(&lock);
	cancel_delayed_work_sync(&timer_work);
	return ret;
}

static int notify_stop(struct notifier_block *nb, unsigned long event, void *p)
{
	stop_control();
	return NOTIFY_DONE;
}
static int notify_pm(struct notifier_block *nb, unsigned long event, void *p)
{
	switch (event) {
	case PM_SUSPEND_PREPARE:
	case PM_HIBERNATION_PREPARE:
	case PM_RESTORE_PREPARE:
		if (stop_control()) {
			mutex_lock(&lock);
			blocked = false;
			schedule_delayed_work(&timer_work, HZ);
			mutex_unlock(&lock);
			return NOTIFY_BAD;
		}
		break;
	case PM_POST_SUSPEND:
	case PM_POST_HIBERNATION:
	case PM_POST_RESTORE:
		mutex_lock(&lock);
		blocked = false;
		mutex_unlock(&lock);
	}
	return NOTIFY_DONE;
}
static struct notifier_block reboot_nb = { .notifier_call = notify_stop };
static struct notifier_block pm_nb = { .notifier_call = notify_pm };

static int __init p751_init(void)
{
	int ret;
	if (!dmi_match(DMI_SYS_VENDOR, "Clevo") ||
	    !dmi_match(DMI_BOARD_NAME, "P7xxDM3(-G)") ||
	    !dmi_match(DMI_BIOS_VERSION, "1.06.13"))
		return -ENODEV;
	pdev = platform_device_register_simple("clevo_p751dm2_fan", -1, NULL, 0);
	if (IS_ERR(pdev))
		return PTR_ERR(pdev);
	hw = hwmon_device_register_with_info(&pdev->dev, "clevo_p751dm2", NULL,
					     &chip, NULL);
	if (IS_ERR(hw)) {
		ret = PTR_ERR(hw);
		goto fail;
	}
	ret = register_reboot_notifier(&reboot_nb);
	if (ret)
		goto unregister;
	ret = register_pm_notifier(&pm_nb);
	if (ret)
		goto reboot;
	ret = sysfs_create_group(&pdev->dev.kobj, &control_group);
	if (!ret)
		return 0;
	unregister_pm_notifier(&pm_nb);
reboot:
	unregister_reboot_notifier(&reboot_nb);
unregister:
	hwmon_device_unregister(hw);
fail:
	platform_device_unregister(pdev);
	return ret;
}
static void __exit p751_exit(void)
{
	sysfs_remove_group(&pdev->dev.kobj, &control_group);
	unregister_pm_notifier(&pm_nb);
	unregister_reboot_notifier(&reboot_nb);
	stop_control();
	hwmon_device_unregister(hw);
	platform_device_unregister(pdev);
}
module_init(p751_init);
module_exit(p751_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Clevo P751DM2 fan monitoring and leased boost control");
MODULE_VERSION("1.0.0");
