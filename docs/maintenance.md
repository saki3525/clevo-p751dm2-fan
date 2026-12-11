# 从空白系统恢复与日常维护

## 先确认现场

在宿主机运行，不在虚拟机或容器内操作。已有部署优先运行仓库根目录的 `sh check-host.sh`。脚本不写 EC，输出中的 installed 是磁盘版本，loaded 是内存版本。脚本不代替人工核对机型与签名。

已验证神舟战神 ZX7-G4S1（CP75S01，Clevo P751DM2），i9-9900KF 和 GTX 1060 Mobile。核对底壳和 BIOS Main 的 KBC/EC 1.06.06。P7xxDM3(-G) 是系列名，不能据此确认其他机型兼容。模块只检查下列三项，无法检测 EC 版本。

```sh
cat /sys/class/dmi/id/{sys_vendor,board_name,bios_version}
# Clevo / P7xxDM3(-G) / 1.06.13
uname -r
mokutil --sb-state
dkms status
```

下面的命令从仓库根目录以 root 在 Bash 中执行。适用于全新部署。已有部署不要覆盖自定义曲线、签名配置或密钥。先确认无其他 EC 写入程序，安排有人在场的维护窗口。若只需监控，可在加载驱动并检查 hwmon 后停止，不启动服务。

## 安装依赖与本机签名

```sh
apt-get update
apt-get install --no-install-recommends gcc make dkms python3 openssl mokutil proxmox-default-headers "proxmox-headers-$(uname -r)"
python3 -B -m unittest -v
test -x "/lib/modules/$(uname -r)/build/scripts/sign-file"
grep -nE '^[[:space:]]*sign_file=' /etc/dkms/framework.conf /etc/dkms/framework.conf.d/*.conf
```

最后一条没有匹配属正常情况。若已有自定义 sign_file，应先合并分派规则，避免覆盖其他 DKMS 驱动的签名流程。此项目使用 DKMS 3.2.2 的四参数签名接口，其他模块沿用 DKMS 传入的密钥。密钥路径由 sign-dkms 固定。妥善离线保管私钥，切勿提交 Git。

已有 module.key 和 module.der 时检查它们匹配且证书已注册，跳过生成。只有两者都不存在时才执行下面的生成命令。缺失其中一项时先从安全备份恢复。

```sh
(
  set -eu
  umask 077
  install -d -m700 /root/p751-fan
  cd /root/p751-fan
  test ! -e module.key && test ! -e module.der || exit 1
  openssl req -new -x509 -newkey rsa:3072 -nodes -sha256 -days 3650 \
    -subj '/CN=P751DM2 Fan Module Signing/' \
    -addext 'basicConstraints=critical,CA:FALSE' \
    -addext 'keyUsage=critical,digitalSignature' \
    -addext 'extendedKeyUsage=codeSigning,1.3.6.1.4.1.2312.16.1.2' \
    -keyout module.key -outform DER -out module.der
)
```

```sh
openssl pkey -in /root/p751-fan/module.key -pubout | sha256sum
openssl x509 -inform DER -in /root/p751-fan/module.der -pubkey -noout | sha256sum
mokutil --test-key /root/p751-fan/module.der
```

两个公钥摘要应一致。根据 mokutil 输出文字确认注册状态。若未注册，执行 `mokutil --import /root/p751-fan/module.der` 并自行设置临时密码。确认 PVE 通过 shim 启动，妥善处理来宾后重启，在本机选择 Enroll MOK → Continue → Yes，核对证书、输入临时密码并重启。再次核实注册状态和 Secure Boot。丢失私钥时旧证书不能签署新构建，需要重新生成密钥对并注册。

## 安装 v1.0.0

先检查下列目标文件无冲突，再分段执行，任何一步失败都应先定位原因。

```sh
install -d /usr/src/clevo-p751dm2-1.0.0 /usr/local/lib/p751-fan /etc/p751-fan /etc/dkms/framework.conf.d
install -m644 Makefile dkms.conf clevo_p751dm2_fan.c /usr/src/clevo-p751dm2-1.0.0/
install -m755 sign-dkms /usr/local/lib/p751-fan/
install -m644 p751-fan.dkms.conf /etc/dkms/framework.conf.d/p751-fan.conf
install -m644 control.py /usr/local/lib/p751-fan/
install -m644 curves.json /etc/p751-fan/
dkms add clevo-p751dm2/1.0.0
dkms install clevo-p751dm2/1.0.0 -k "$(uname -r)"
modinfo -F signer clevo_p751dm2_fan
modinfo -F filename clevo_p751dm2_fan
```

应显示 P751DM2 Fan Module Signing 和当前内核下的 updates/dkms 路径。DKMS 日志可能先打印默认密钥路径，以最终模块 signer 为准。签名不匹配先检查 sign-dkms 路径匹配和可执行权限，再重新构建。

```sh
modprobe clevo_p751dm2_fan
cat /sys/module/clevo_p751dm2_fan/version
cat /sys/devices/platform/clevo_p751dm2_fan/hwmon/hwmon*/{name,fan1_input,fan2_input,pwm1,pwm2}
python3 -IB /usr/local/lib/p751-fan/control.py --check
```

确认温度、转速、占空比可信后才启用控制。模块加载本身只建立接口。

```sh
install -m644 p751-fan.modules.conf /etc/modules-load.d/p751-fan.conf
install -m644 p751-fan.service /etc/systemd/system/
systemctl daemon-reload
systemctl enable --now p751-fan
sh check-host.sh
```

## 升级与回退

- **PVE 内核升级**。保留可启动的上一套内核。重启前将变量 K 设为实际新内核版本，核对 `/lib/modules/$K/build`、`dkms status -k "$K"` 和 `modinfo -k "$K" -F signer clevo_p751dm2_fan`。缺少头文件时装对应的 proxmox-headers，再执行 `dkms autoinstall -k "$K"`。重启后运行检查脚本和 `journalctl -b -u p751-fan`。新内核接口若变动，先回旧内核，勿关闭安全启动。
- **更新驱动**。保留旧标签和原配置。同步修改 dkms.conf 的 PACKAGE_VERSION、C 文件的 MODULE_VERSION 及 /usr/src 目录版本。先用新版本执行 dkms add 和 build，核实构建日志，再停止服务并确认释放。卸载内存模块后用 dkms uninstall 卸下当前内核的旧版本，再 dkms install 新版本、modprobe、检查读数、启动服务。回退时按相反版本操作。切勿同时保留两个参与自动构建的版本。
- **仅恢复原厂控制**。执行 `systemctl disable --now p751-fan`，确认 managed_mask 为 0 并观察实际 PWM、RPM 和温度。模块可继续只读监控。若有 auto failed 日志或温度持续上升，停止负载，保留模块重试，必要时安全关机检查。
- **完整移除**。确认已释放后执行 `modprobe -r clevo_p751dm2_fan`、`dkms remove clevo-p751dm2/1.0.0 --all`。旧测试机的 DKMS 可能还原原有 0.1 模块，逐内核用 modinfo 核实。移走本项目的 modules-load、systemd 和 DKMS 配置文件，执行 `systemctl daemon-reload`。先移除签名配置再移走 sign-dkms。保留曲线、密钥和备份，勿清空 MOK 列表。

## 常见故障

| 现象 | 先检查 |
|---|---|
| Key was rejected | MOK 注册、实际 signer、当前内核版本和 `journalctl -k -b` |
| No such device | 三项 DMI 匹配、BIOS 是否已升级。不要放宽检查来强行加载 |
| 服务反复重启 | `journalctl -u p751-fan -b -n 50` 和 `control.py --check`。GPU 直通或 NVIDIA 专有驱动会导致 nouveau 传感器缺失，即使禁用 GPU 曲线也仍需两路读数 |
| 风扇保持高转速 | 先看是否已降至 release_c，以及 managed_mask。达到释放点前保留峰值是 v1.0.0 的设计 |
| 租约超时 | 检查内核日志中的 p751、采样间隔、EC 读数和 systemd 看门狗。不要与其他 EC 写入工具并用 |
