# 神舟 ZX7-G4S1 风扇控制 1.0.0

适用于已实测的 P751DM2，DMI 为 Clevo P7xxDM3(-G)，BIOS 1.06.13，EC 1.06.06。驱动检查 DMI 和 BIOS，无法从 DMI 核实 EC 版本。更换 EC 固件后应先停用服务重新验证。

**已部署机器先做只读检查** `sh check-host.sh`。如风扇行为异常，先停止高负载，执行 `systemctl stop p751-fan`，再核对两路实际转速和温度。首次安装请先核实机型，避免在其他 P7xxDM3 机器上试写 EC。

- [安装、MOK 注册、内核升级、故障处理与回退](docs/maintenance.md)
- [实现依据、接口和硬件验证记录](docs/validation.md)
- [默认曲线](curves.json) · [实机采样 CSV](test-20261211/samples.csv) · [脱敏服务日志](docs/service-sanitized.log)

## 工作方式

`control.py` 每秒读取 CPU 封装和独显温度，分别计算目标值。内核模块提供只读 hwmon 和两路共用的限时控制接口。只加载模块不会接管风扇。服务通过 systemd 启动，DKMS 用本机 MOK 对驱动签名。不需要 ec_sys、TUXEDO 模块或关闭 Secure Boot。

| 通道 | 交还 EC | 温度 °C → 占空比 |
|---|---|---|
| CPU | ≤55°C | 62 → 48%，70 → 62%，80 → 82%，88 → 100% |
| GPU | ≤50°C | 56 → 53%，65 → 65%，75 → 85%，82 → 100% |

## 日常操作

在 Proxmox 宿主机上以 root 运行。停止服务会交还两路控制权，hwmon 监控仍可用。

```sh
systemctl status p751-fan --no-pager
journalctl -u p751-fan -b -n 30
cat /sys/devices/platform/clevo_p751dm2_fan/managed_mask
systemctl stop p751-fan
systemctl start p751-fan
```

managed_mask 为驱动记录的控制状态。0 表示两路已释放，1 表示 CPU，2 表示 GPU，3 表示两路。该值不是固件模式回读。服务显示的请求值 0 表示交还 EC，实际转速和 PWM 请看 hwmon。

## 修改温控曲线

编辑 /etc/p751-fan/curves.json。cpu 和 gpu 各自的 points 为升序的 [摄氏度, 占空比百分数]。两点间线性插值，首次达到起点才介入。每次介入只提高占空比，保持已请求的峰值直到降至 release_c，再由 EC 降速。持续负载可能导致高转速保持较久。enabled 设为 false 可让单路始终由 EC 控制。检查通过后再重启服务。

```sh
python3 -I /usr/local/lib/p751-fan/control.py --check && systemctl restart p751-fan
```

## 异常和升级

每秒读取 coretemp Package id 0 和 0000:01:00.0 的 nouveau 温度、两路转速及 PWM。任一读数丢失或越界会退出并尝试交还两路。显卡直通或换用其他 GPU 驱动会使此温控服务无法运行。内核在最后续期约 6 秒后请求 EC 接管。systemd 看门狗为 12 秒，失败后等待 15 秒重启。内核完全卡死、EC 无响应或传感器持续返回看似有效的错误值不在保证范围内。

驱动源码在 /usr/src/clevo-p751dm2-1.0.0。DKMS 签名入口为 /etc/dkms/framework.conf.d/p751-fan.conf 和 /usr/local/lib/p751-fan/sign-dkms。专用密钥保存在 /root/p751-fan，勿公开私钥。升级内核后核实新版本的头文件、DKMS 状态、签名和服务日志。

```sh
dkms status
modinfo -F signer clevo_p751dm2_fan
mokutil --sb-state
systemctl is-enabled p751-fan
```
