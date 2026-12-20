# srgnboot

`srgnboot` 是 ePass `srgncity` 平台的 D1s 首级启动程序。ESP32-C3 的 BMC 应用内嵌
`srgnboot.bin`，上电时通过 SPI0 模拟 NAND 供 D1s BootROM 读取。首级在
SRAM 中运行，初始化 DDR2，探测 BMC 维护请求，在正常启动时通过 SPI1 访问物理 NAND。

## 构建

在工作区根目录运行以下命令。默认使用 `buildroot-next/output` 的 RISC-V
工具链、dtc、zlib、libfdt 和 `ch32-touch.bin`。可用 `IMAGES_DIR` 指定其他
输出树的镜像目录，或用 `TOUCH_IMAGE` 指定触控固件。产物位于 `packages/srgnboot/build/`。

```sh
make -j8 -C packages/srgnboot
```

源码入口为 [main.c](main.c)。若单独取出此目录，使用 GNU RISC-V GCC
和 binutils、dtc、Python 3，以及已配置的 zlib 源码树和 libfdt 源码。

```sh
make -j8 -C packages/srgnboot CROSS_COMPILE=riscv64-linux-gnu- DTC=dtc \
    ZLIB_DIR=/path/to/zlib LIBFDT_DIR=/path/to/dtc/libfdt
```

DDR、显示和 CH32 编程的共用源码位于 [boot-common](boot-common/)。
在已有完整发布镜像的工作树中，`make -j8 -C packages/srgnboot test` 可运行 eGON /
C8 Logo 边界、充电动画与按键、SPI NAND 模拟、FIT 装载、触控固件、GPIO I²C 及维护协议测试。
`make -j8 -C packages/srgnboot preview` 使用主机编译器和 FFmpeg 从
[animation.c](animation.c) 生成十秒预览 `build/preview.mp4`。

Buildroot 仍提供 `srgnboot` 构建入口。更新发布镜像并重新嵌入 BMC 应用时，
先在 `buildroot-next/local.mk` 中指定
`SRGNBOOT_OVERRIDE_SRCDIR = $(abspath $(TOPDIR)/../packages/srgnboot)` 和配套的
`EPASS_BMC_FIRMWARE_OVERRIDE_SRCDIR`，再从工作区根目录执行以下命令。

```sh
make -j8 -C buildroot-next srgnboot-rebuild
make -j8 -C buildroot-next epass-bmc-firmware-rebuild
```

发布入口使用 `buildroot-next/output/images/srgnboot.bin`。

## SPI1 NAND

[型号表](nand.c)按 READ ID 匹配 3.3 V、2 KiB 页、每块 64 页、单目标的器件。
型号后缀和 ID 都要核对。未知 ID 会停止初始化，不能仅按厂商或容量套用配置。

| 厂商 | 128 MiB | 256 MiB | 512 MiB |
| --- | --- | --- | --- |
| Macronix | MX35LF1GE4AB | MX35LF2GE4AB、MX35LF2GE4AD | — |
| Winbond | W25N01GV、W25N01KV | W25N02KV | W25N04KV |
| HeYangTek | HYF1GQ4UDACAE | HYF2GQ4UAACAE、HYF2GQ4UADCAE（共用 C9 52） | — |
| GigaDevice | GD5F1GQ4xA、GD5F1GQ4UExxG、GD5F1GQ5UExxG | GD5F2GQ4xA、GD5F2GQ4UExxG、GD5F2GQ5UExxG | GD5F4GQ4xA |
| XTX | XT26G01A | XT26G02A | — |
| FORESEE | F35SQA001G | F35SQA002G | — |

首级以 24 MHz 复位、识别并配置片内 ECC 和四线读取。Winbond 使用缓冲读取，首级保留
50 MHz 上限。其余按表中频率上限对 PLL_PERIPH0 做向上取整的整数分频。HYF2GQ4U
（C9 52）上限 75 MHz，父时钟 600 MHz 时取 8 分频，四线读取延迟一周期采样。
仅该型号在交接频率为 75 MHz 时添加 `allwinner,spi-one-cycle-at-75mhz` 到
SPI1 的 flash@0 节点。其他器件即使分频后也为 75 MHz，仍按原采样规则工作。
升频后复核 ID 和配置，失败时回到
24 MHz 重试。复核只能发现部分通信故障，四线时序仍需用实际板卡做冷热启动和大块读写校验。

[设备树交接](payload.c)在内存里收紧 Linux 的 `spi-max-frequency`，保留原树更低的上限。
降频回退时 Linux 也限到 24 MHz。仅扩展末尾的标准 `data` 分区，系统镜像和偏移保持一致。
Linux 还需自己的 SPI NAND 型号和 ECC/OOB 定义。使用
[HYF2GQ4U](https://img.eecart.com/dev/file/part/spec/HYF2GQ4UAACAE-HeYangTek.pdf)
时，配套 Buildroot 的 Linux 7.3.9 补丁 0060 提供 `C9 52` 支持。
独立 FEL 擦除程序与首级共用 `nand.c` 的采样设置，使用 `nand_capacity()` 向主机报告块数，每批解锁前重新核对。

## 正常启动

首级从 eGON 首页的 bootinfo 读取固定的 `platform=srgncity` 和 BMC 从 NVS 取得的 `model`。
型号只用于显示，未配置或从 FEL 直启时显示 `ArkEPassNext`。BOE 面板默认显示黑底仿 BIOS 画面，
包括 ePass next、型号、DDR2 容量、SPI1 NAND 型号和 D1s eFuse 的 128 位
SID 芯片 ID，右上角显示 RHODES megatrends、srgnboot 版本和部门署名。
完成正常启动镜像加载后，左侧显示三个 FIT 的大小和 OpenSBI 跳转地址。有效的 eGON 自定义图照常显示在
屏幕中央，上方留给文字。触控板在 I²C 和 SWIO 均未回应时，首级在板子信息下方
显示 `NO TouchPad!` 和 `Please press key or
touch to continue........`，随后等待 10 秒再继续启动。
首级对照内置的版本与 SHA-256 检查 CH32。需升级或修复时，通过 SPI0 运行协议 op 8 分块读取 BMC 内嵌固件，在 DDR 校验后写入，实读版本与目标、错误标志通过设备树 `srgn,touch-version` 交给 Linux。随后从 `boot` 中读取 `/images/fdt-srgncity`，校验其根属性 `srgn,platform`。设备树已包含 BOE 面板配置，完成帧缓冲交接后将型号写入根节点 `model`。首级从 `opensbi` 分区校验并装入 `opensbi.itb`，再从
`boot` 分区偏移 1 MiB 处加载内核 FIT，将 Linux 解压至 `0x40200000`。
BOE 面板执行 Sleep Out 后规定的 120 ms 等待期间，首级会预读内核 FIT 的
前 768 KiB。预读失败会在正式加载时重新读取，完整 FIT、CRC32 和解压后
镜像检查仍在跳转前执行。OpenSBI 在 M-mode 接管后直接进入 Linux。
正常 Linux 分支在内核装载成功后将 D1s MBUS 端口 4（VE）的 QoS 设置为
最高档 3。首级对 `0x03102250` 做读改写，仅置位 `[3:2]`，各端口的
访问优先级和带宽限制沿用 DRAM 初始化值。进入维护模式 的路径独立。
BMC 的静态 `verbose` 默认是 1。0 档只显示居中 Logo，无有效图时使用
`ePASS next` 字标。1 档在 SoC efuse 后显示触控 Chip ID 和 UID，再列出
BMC 的 `key=value`、FIT 大小和跳转地址。2 档从 chip 行（y=78）到
进度条上方（y=1199）共用 51 行，触控标识读到后追加到首级日志，
其后接续 OpenSBI 的平台与 HART 输出及内核 printk。
顶部品牌和进度条保留，中间图随日志覆盖。
正常启动只在 2 档且显示交接有效时打开 OpenSBI 启动打印，维护模式 使用自己的打印设置。
正常启动读取到的触控标识通过 `/chosen/srgn,touch-signature` 交给 Linux。

关机充电时，BMC 在本次 bootinfo 末尾追加独立的一行 `charge=1`。
只有 BMC 启动会消费该字段，`extracmd`、型号或注释中的相同文本不会触发充电。
维护检查完成后，在访问物理 NAND 之前进入
`RunChargeMode`。UI1 交替扫描两块 XRGB8888 帧缓冲，确认首帧完成后打开背光。
SPI0 GET 携带 `CHRG` 心跳，保留触控取固件和 UART 协商所需的未 READY 状态。
亮屏短按松手重计 10 秒。超时或持续放电 2.5 秒后关屏，停止心跳，通过普通 GET
取得本轮 epoch，再发 `CHARGE_DONE`（op 9）。BMC 直接安排断电，保留启动失败计数。
发出请求后即使应答丢失，首级也只在同一 epoch 重试，避免断电期间启动 Linux。
扫描等待只轮询 TRI_FINISH 状态位，不使能 TCON 中断。长按 PG7 满 1.5 秒后，
若正在显示且没有 LCD0 挂起请求，保持 DSI 连接，在关闭背光期间从 XRGB 切到 C8。
交接超时或充电时未点屏会按普通启动流程初始化面板。
若 PLIC 仍挂起 LCD0 中断（106），首级先停止扫描，再在 hart 0 的 M 模式下临时只使能该路，
读取 claim 并写回 106 完成应答，随后恢复使能位、优先级和阈值。
若重试 16 次后中断仍挂起或收到意外的中断号，
首级向 BMC 报告开机画面不可用，输出 `FALCON charge-tcon-irq` 并停止本次引导。
确认无挂起请求后，首级输出 `FALCON charge-to-boot`，初始化 NAND、显示 C8
开机画面并预读内核。从充电转为开机时，首级必须先收到 BMC 对开机画面状态的
有效应答，再检查触控固件和装载 FIT。首次失败后每次等待 50 毫秒再试，合计最多
8 次。全部失败会输出 `FALCON charge-handoff` 并停止本次引导，避免 Linux 在
充电断电期限内启动。若 BMC 已收到上报但回包丢失，普通 READY 超时会触发重试。
若一次上报也没收到，BMC 按最后一次充电心跳的 30 秒期限断电，之后可再次长按开机。
切换时短暂灭屏，开机画面沿用原有 `verbose` 设置。D1s 不复位，Linux
沿用设备树中的 `init=/preinit`。首级保留原始 `srgn,bootinfo` 和 `extracmd`，
充电标记不加入 Linux 的 `bootargs`。FEL 和普通启动入口不变。

已启动的显示通过 `/chosen` 下的 `rhodesisland,epass-c8-framebuffer`
节点和 mixer0 的 IOMMU 映射交给 Linux。首个可见原生图层为 YUV 视频时，
Linux 在 VI 上方保留原 C8 开机图，随面板刷新淡出；原生 UI 先就绪时直接接管。
Linux 确认换帧和 DMA 停止访问启动缓冲后，撤销该恒等映射并回收 904 KiB。
2 档由 `srgn,boot-console-v1` 指向保留区开头的光标、前景/背景索引和
5×7 字模。OpenSBI 在启动域之前结束镜像，Linux 在 core initcall 中回放
printk 并继续写入。mixer 提交首个可见原生图层前注销屏幕 console，
等待写入结束后解除 CPU 映射。
点屏失败时 Linux 重新初始化面板。若显示已经启动但设备树交接失败，首级关闭
背光与扫描，从原始基树重建设备树，再启动内核。

### 随首级读入的 Logo

BootROM 通过 SPI0 把组合 eGON 一次读到 SRAM `0x20000`。Logo 是一个最多
65,536 字节的 gzip 成员。解压数据依次为 256 个小端 ARGB8888 色表项
（alpha 均为 255）及 480 × 480 个 C8 索引，解压后居中绘制到 DDR 帧缓冲。
色表从 `0x43a00c00` 开始，像素从 `0x43a01000` 开始，行距 720 字节。
首级将 UI1 overlay 0 配为格式 `0x1b`，视频启动后打开 ATTR.bit3，
把色表写入 `0x05103400`，关掉写窗口并等待一帧后开背光。

硬件使用的 eGON 长度、校验分别位于 `+0x10`、`+0x0c`。srgnboot 自有字段
自 `+0x30` 起依次为四字节标识 `SC8L`、Logo 偏移、组合长度上界和压缩数据
的精确字节数。各整数字段均为小端 32 位。独立发行镜像的 Logo 长度为 0；
普通首级的 Logo 偏移固定为 56 KiB，SRAM 的 BSS 末端存放压缩长度及压缩代码。
链接和打包阶段均检查最大资产不会进入 `0x3e000..0x40000` 的 8 KiB 栈。
组合 eGON 的长度向上对齐到 1 KiB，末尾补零。

BMC 在 `+0x80` 开始的 768 字节区域填入 bootinfo。该区域位于固定入口之后，
签名和长度位于 `+0x78`。板级信息与 Logo 都计入 BootROM 校验和。
字段、扩展方式和 Linux 读取入口见[启动说明](../../buildroot-next/README.md#关机充电)。

UART 的 `logo-custom-c8`、`logo-bios-c8`、`logo-bad-bios-c8` 分别表示
在文字画面中显示自定义图、仅显示文字，以及自定义图无效时仅显示文字。
`stack high-water bytes` 给出正常启动进入 OpenSBI 前观察到的栈占用。

UART3 上电速率为 115200。正常 NAND 启动时，首级在 Linux 镜像就绪后
通过 SPI0 查询本轮 BMC epoch，确认双方支持并确认切速后以 500000 输出
`FALCON uart-500000`。传给 OpenSBI 和 Linux 的设备树同步设置 UART3
速率，getty 沿用内核配置。bootinfo 显式改用其他控制台、直接 FEL 调试和
维护模式 均保留原有串口配置。

## FEL 和维护

调试已部署匹配 NAND 镜像的设备时，先进入原生 FEL，确认 `xfel version`
识别出 D1/F133，然后从 Buildroot 根目录把首级写入 SRAM 并执行。

```sh
xfel write 0x20000 output/images/srgnboot.bin
xfel exec 0x20000
```

UART3 继续输出 `FALCON backlight` 和 `FALCON opensbi`，时间单位是自首级
入口起的微秒。通过 BMC 的 `fel` 指令进入原生 FEL 时，ESP 暂停 SPI0 从机，
此时启动的 Linux 查询 BMC 状态会超时。测试结束后可在 Linux 执行
`sync; reboot`，确认 FEL 重新枚举后向 BMC 发送 `boot` 恢复正常模式。

## 单镜像维护

[链接脚本](packed.ld) 将 DDR 初始化、解压器和首级入口留在 SRAM。
普通首级只在最终链接 SRAM 代码时启用 GCC LTO，DDR 代码仍单独生成可重定位目标文件。
[打包器](boot-common/recovery/egon.py) 把其余代码和数据压缩到同一份 56 KiB
eGON 首级内，DDR 就绪后展开到 `0x43000000`。BootROM 一次读入首级和
最多 64 KiB 自定义 Logo，栈独占顶部 8 KiB。

USB 工具将首级副本标记为 `eGON.FEL`，初始化 DDR 返回 ROM 后写入
Mostima 信箱，再调用 `0x20064` 进入 [DFU](dfu.c)。无线维护从正常启动入口
探测 SPI0 请求，收到请求后直接通告阶段 2，支持[批量传输](ota.c)。
首次切换协议须先单独更新 BMC 并重启。两条路径共用[分区与回读逻辑](flash.c)，复用正常启动的页眉和硬件信息。维护时中央显示镜像进度，底部四段黄条按当前镜像接收比例填充。
见[刷写说明](../../buildroot-next/FLASHING.md)。

## rootfs 写入容量检查

USB DFU 和无线 OTA 在写入 rootfs 前均检查分区内的好块数。当前 28 MiB 分区共有 224 个 128 KiB 物理块。24 MiB 固定卷需要 199 个 124 KiB 逻辑块，另需两个布局块、磨损均衡和原子更新各一个块、两个 fastmap 块。至少需 205 个好块，同时必须能容纳整个镜像。调整卷、页或内核预留配置时需同步此下限。

容量不足会在该目标解锁和擦除前返回 `-ENOSPC`。请检查 NAND 坏块和镜像布局，缩小压缩文件不能降低固定卷所需容量。此检查不回滚已写完的其他目标，也不能预防写入过程中新增坏块。出厂全擦是独立操作。
