// SPDX-License-Identifier: GPL-2.0-only
/*
 * ishtar-chg: Xiaomi 13 Ultra (ishtar / SM8550) PM8550B charger register probe
 *
 * 目的：在 ADSP battmngr 独占充电控制的前提下，从应用处理器侧直接读
 * PM8550B 的充电外设寄存器页，用来回答三个问题：
 *   1) CHGR_FLOAT_VOLT_CFG 在哪一个地址
 *   2) 它现在被 ADSP 写成什么（对应 4.50V 的那个编码）
 *   3) ADSP 多久把它改写一次（改写周期）
 *
 * 可选 hold_reg/hold_val：强制写同一个寄存器并观察能否顶住 ADSP 的覆盖。
 * 默认不写任何寄存器，纯读。
 */

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/errno.h>
#include <linux/types.h>
#include <linux/string.h>
#include <linux/device.h>
#include <linux/platform_device.h>
#include <linux/spmi.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/delay.h>
#include <linux/slab.h>

#define TAG "ishtar-chg: "
#define PROC_NAME "ishtar_chg"
#define MAX_LEN 4096

static struct spmi_device *ishtar_spmi;
static struct proc_dir_entry *ishtar_entry;

static int dump_addr = 0x1000;
static int dump_len = 0x800;
static int passes = 2;
static int pass_gap_ms = 1000;
static int hold_reg;
static int hold_val;
static int hold_rounds = 40;
static int hold_ms = 200;

module_param(dump_addr, int, 0644);
module_param(dump_len, int, 0644);
module_param(passes, int, 0644);
module_param(pass_gap_ms, int, 0644);
module_param(hold_reg, int, 0644);
module_param(hold_val, int, 0644);
module_param(hold_rounds, int, 0644);
module_param(hold_ms, int, 0644);

static int match_spmi(struct device *dev, void *data)
{
	struct device *p;

	if (!dev_name(dev) || !strstr(dev_name(dev), "pm8550b"))
		return 0;

	for (p = dev; p; p = p->parent) {
		if (p->bus && p->bus->name && !strcmp(p->bus->name, "spmi")) {
			*(struct device **)data = p;
			return 1;	/* 找到即停止遍历 */
		}
	}
	return 0;
}

static int ishtar_find_spmi(void)
{
	struct device *d = NULL;

	bus_for_each_dev(&platform_bus_type, NULL, &d, match_spmi);
	if (!d) {
		pr_err(TAG "pm8550b 的 spmi 设备没找到\n");
		return -ENODEV;
	}
	ishtar_spmi = to_spmi_device(d);
	pr_info(TAG "spmi dev=%s usid=%u\n",
		dev_name(&ishtar_spmi->dev), ishtar_spmi->usid);
	return 0;
}

static int ishtar_dump_pass(u8 *buf, u8 *ok, int len)
{
	int i, rc, nok = 0;

	for (i = 0; i < len; i++) {
		rc = spmi_ext_register_readl(ishtar_spmi,
					     (u16)(dump_addr + i), &buf[i], 1);
		if (rc) {
			ok[i] = 0;
			buf[i] = 0;
		} else {
			ok[i] = 1;
			nok++;
		}
	}
	return nok;
}

static int ishtar_show(struct seq_file *m, void *unused)
{
	int len = dump_len;
	int p0, p1, i, n0, n1;
	u8 *b0, *b1, *o0, *o1;

	if (len <= 0 || len > MAX_LEN)
		len = MAX_LEN;

	b0 = kvmalloc(len, GFP_KERNEL);
	b1 = kvmalloc(len, GFP_KERNEL);
	o0 = kvmalloc(len, GFP_KERNEL);
	o1 = kvmalloc(len, GFP_KERNEL);
	if (!b0 || !b1 || !o0 || !o1) {
		kvfree(b0); kvfree(b1); kvfree(o0); kvfree(o1);
		return -ENOMEM;
	}

	seq_printf(m, "# dev=%s usid=%u base=0x%04x len=0x%x\n",
		   dev_name(&ishtar_spmi->dev), ishtar_spmi->usid,
		   dump_addr, len);

	n0 = ishtar_dump_pass(b0, o0, len);
	seq_printf(m, "# pass1 readable=%d/%d\n", n0, len);

	p0 = passes < 1 ? 1 : passes;
	for (p1 = 0; p1 < p0; p1++) {
		if (p1 > 0) {
			msleep(pass_gap_ms);
			n1 = ishtar_dump_pass(b1, o1, len);
			seq_printf(m, "# pass%d readable=%d/%d  (gap %dms)\n",
				   p1 + 1, n1, len, pass_gap_ms);
			seq_puts(m, "# CHANGED since previous pass:\n");
			for (i = 0; i < len; i++) {
				if (o0[i] && o1[i] && b0[i] != b1[i])
					seq_printf(m, "  %04x: %02x -> %02x\n",
						   dump_addr + i, b0[i], b1[i]);
			}
			memcpy(b0, b1, len);
			memcpy(o0, o1, len);
		}

		seq_puts(m, "# ---- full dump ----\n");
		for (i = 0; i < len; i++) {
			if (o0[i])
				seq_printf(m, "%04x: %02x\n", dump_addr + i, b0[i]);
			else
				seq_printf(m, "%04x: XX\n", dump_addr + i);
		}
	}

	kvfree(b0); kvfree(b1); kvfree(o0); kvfree(o1);
	return 0;
}

static int ishtar_open(struct inode *inode, struct file *file)
{
	return single_open(file, ishtar_show, NULL);
}

static const struct proc_ops ishtar_fops = {
	.proc_open	= ishtar_open,
	.proc_read	= seq_read,
	.proc_lseek	= seq_lseek,
	.proc_release	= single_release,
};

static void ishtar_hold(void)
{
	int i, rc;
	u8 want = (u8)hold_val;
	u8 orig = 0, got = 0;

	rc = spmi_ext_register_readl(ishtar_spmi, (u16)hold_reg, &orig, 1);
	pr_info(TAG "hold: reg=0x%04x 原值 0x%02x (rc=%d)，目标 0x%02x\n",
		hold_reg, orig, rc, want);

	for (i = 0; i < hold_rounds; i++) {
		rc = spmi_ext_register_writel(ishtar_spmi, (u16)hold_reg, &want, 1);
		udelay(500);
		got = 0;
		rc |= spmi_ext_register_readl(ishtar_spmi, (u16)hold_reg, &got, 1);
		pr_info(TAG "hold %02d: wr_rc=%d 回读=0x%02x %s\n",
			i, rc, got,
			(got == want) ? "STUCK(写住了)" : "REVERTED(被改回)");
		msleep(hold_ms);
	}
}

static int __init ishtar_init(void)
{
	int rc;

	rc = ishtar_find_spmi();
	if (rc)
		return rc;

	if (hold_reg)
		ishtar_hold();

	ishtar_entry = proc_create(PROC_NAME, 0444, NULL, &ishtar_fops);
	if (!ishtar_entry) {
		pr_err(TAG "创建 /proc/%s 失败\n", PROC_NAME);
		return -ENOMEM;
	}

	pr_info(TAG "就绪，cat /proc/%s\n", PROC_NAME);
	return 0;
}

static void __exit ishtar_exit(void)
{
	if (ishtar_entry) {
		proc_remove(ishtar_entry);
		ishtar_entry = NULL;
	}
	pr_info(TAG "卸载\n");
}

module_init(ishtar_init);
module_exit(ishtar_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("PM8550B charger register probe for Xiaomi 13 Ultra (ishtar)");
MODULE_AUTHOR("ishtar-chg");
