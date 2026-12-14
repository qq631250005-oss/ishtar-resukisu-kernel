# ishtar-chg — PM8550B 充电寄存器探针

给 Xiaomi 13 Ultra（ishtar / SM8550）用。在 ADSP battmngr 独占充电控制的前提下，从 AP 侧直接读写 PM8550B 的充电外设寄存器，用来确认 `CHGR_FLOAT_VOLT_CFG` 的地址、当前值和被 ADSP 改写的周期。

## 它做什么

| 行为 | 说明 |
|---|---|
| 找设备 | 遍历 platform 总线，定位 `qcom,pm8550b@7` 对应的 spmi 设备 |
| 读寄存器 | `spmi_ext_register_readl()` 逐字节读 `dump_addr` 起 `dump_len` 字节 |
| 抓改写 | 采两遍（间隔 `pass_gap_ms`），输出两次之间变化的寄存器 |
| 可选写 | 给了 `hold_reg` 就按 `hold_rounds` × `hold_ms` 反复写，并回读记录是 STUCK 还是 REVERTED |

默认**不写任何寄存器**，纯读。

## 编译

Actions 里的 `build-ishtar-chg` workflow，手动 Run，产出两个变体：

- `ishtar_chg-nover.ko`：不带 `__versions`
- `ishtar_chg-ver.ko`：带 `modversions` 位，vermagic 对齐 `5.15.178-android13-8-00021-g6f2f96be86b9-ab13729987`

先试 `nover`，不行再试 `ver`。

## 使用

```sh
adb push ishtar_chg-nover.ko /data/local/tmp/
adb shell su -c "insmod /data/local/tmp/ishtar_chg-nover.ko"
adb shell su -c "dmesg | tail -20"
adb shell su -c "cat /proc/ishtar_chg" > dump.txt
```

看到 `ishtar-chg: spmi dev=... usid=7` 就说明找到设备了。`/proc/ishtar_chg` 里 `XX` 表示该地址读失败，`# CHANGED` 段列出两次采样之间 ADSP 改写过的寄存器。

强制写某个寄存器（确认地址之后再用）：

```sh
insmod /data/local/tmp/ishtar_chg-nover.ko hold_reg=0x1070 hold_val=0x5d hold_rounds=60 hold_ms=200
```

卸载：

```sh
rmmod ishtar_chg
```

## 风险

- 只读模式没有风险。
- `hold_reg` 写错地址可能动到别的 PMIC 功能。写之前先用只读模式把整页 dump 出来确认。
- 先说清楚：即使写住了 `FLOAT_VOLT_CFG`，ADSP 仍可能在它自己的 4.50V 上判满断电。这个模块的作用是**测出来到底行不行**，不是保证能行。
