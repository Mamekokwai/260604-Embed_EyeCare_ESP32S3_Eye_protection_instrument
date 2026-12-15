# ESP32-S3 UART 指令手册

当前通信架构：CA51 使用 UART1（RX=GPIO44、TX=GPIO43）与 ESP32 双向通信；电脑使用原生 USB Serial-JTAG 双向调试。两路独立缓冲、共用命令解析器，响应返回各自来源通道；UART0 不参与业务通信。

USB Serial-JTAG 返回的协议响应统一带有 `JTAG` 前缀（例如 `JTAG OK VID 1.avi`）；UART1 返回给 CA51 的响应不带此前缀。系统日志仍保持原有 `I/W/E` 格式。

UART1 收到的每条完整文本行会异步转发到 USB Serial-JTAG，格式为 `CA51 <原始行>`，并以 `\r\n` 结束。该转发用于电脑调试观察 CA51 实际下发的内容，不会在 JTAG 侧再次执行，也不会改变业务命令返回到 UART1 的响应路径。以 `DBG ` 开头的 CA51 调试行只转发、不进入业务命令解析，并且不会返回 `ERR unknown`。转发使用有界缓冲和非阻塞发送；USB 未连接或发送缓冲持续不可用时，消息可能被丢弃并记录警告。

CA51 调试转发示例：

```text
CA51 DBG fw=1.0.3 t=3425ms key=KEY_POWER edge=FALL state=PRESS
```

JTAG 可控制 CA51 消息转发：

| JTAG 指令 | 说明 | 响应 |
| --- | --- | --- |
| `CA51FWD ON` | 开启 UART1 消息转发（默认开启） | `JTAG OK CA51FWD ON` |
| `CA51FWD OFF` | 关闭转发并清空待发送队列 | `JTAG OK CA51FWD OFF` |
| `CA51FWD` 或 `CA51FWD?` | 查询当前开关状态 | `JTAG OK CA51FWD ON/OFF` |

上述配置指令仅接受 JTAG 输入；从 UART1 发送时返回 `ERR CA51FWD JTAG ONLY`，不会改变开关状态。开关只在当前运行期间有效，复位后恢复默认开启。

`BLOFF` 和 `BLON` 用于训练过程的临时背光控制：`BLOFF` 关闭 PWM，`BLON` 请求恢复关闭前的亮度。若 `BLON` 在 `IMG/FIMG` 发送前到达，ESP32 会等下一张图片完成 LCD 刷新后再恢复背光，避免切图过程被看见；如果随后直接进入 `VID/VPLAY`，则在视频首帧完成 LCD 刷新后恢复，视频启动或播放失败时也会恢复。两条指令不写入 NVS，因此不会改变掉电保存的 `BL` 值；视频、音频、EMS 和训练计时继续运行。图片显示失败时也会结束等待并恢复背光。

本固件同时通过 UART1 和原生 USB Serial/JTAG 接收指令。指令为 ASCII 文本，大小写不敏感，以 `\n` 或 `\r\n` 结束；参数之间使用空格分隔。同步响应及媒体异步完成/失败响应均返回到发起指令的原通道，每条响应以 `\r\n` 结束。

## 通信参数

| 项目 | 配置 |
| --- | --- |
| 电气电平 | 3.3 V TTL UART，空闲状态为高电平；不是 RS-232 电平 |
| 串口格式 | 115200 bit/s、8 数据位、无校验、1 停止位、无流控 |
| ESP32 指令输入 | GPIO44，UART1 RX |
| ESP32 响应输出 | GPIO43，UART1 TX |
| 原生 USB | GPIO19 D-、GPIO20 D+，Linux `/dev/ttyACM*` |
| 数据方向 | UART1/USB → ESP32；响应输出到 UART1/USB |

GPIO19/20 原生 USB Serial/JTAG 在 Linux 上通常为 `/dev/ttyACM0`，可用于烧录、日志监控和输入 `VPLAY`、`BL` 等业务指令。UART1 与 USB 使用独立命令缓冲，可同时接收。

## 主控芯片接入说明

### 硬件连接

外部主控只负责发送指令时，至少连接主控 TX 和公共 GND；需要读取执行结果时再连接主控 RX：

```text
主控 TX  ──────────────> ESP32 GPIO44（指令 RX）
主控 RX  <────────────── ESP32 GPIO43（响应及日志 TX，可选）
主控 GND ─────────────── ESP32 GND
```

YT06 V1.1 板上已经完成以下连接，编写 CA51F352P4 程序时无需另外飞线：

| CA51F352P4 | ESP32-S3 | 用途 |
| --- | --- | --- |
| U7-19，TX0 | GPIO44 | CA51 向 ESP32 发送指令 |
| U7-18，RX0 | GPIO43 | CA51 接收 ESP32 响应和调试日志 |
| U7-20，GND | GND | 两颗芯片共地 |

两颗芯片均使用 3.3 V 逻辑。主控 TX 必须接 ESP32 RX，不能将两个输出脚直接相连；不要向 GPIO43 驱动信号。GPIO19/20 是原生 USB，不是主控 UART 引脚；GPIO0 是启动配置脚，也不要用于本协议。

### 主控发送流程

1. 将主控 UART 配置为 `115200-8N1`，关闭硬件流控。
2. ESP32 的 UART 接收在外设初始化完成后才启用。两颗芯片同时上电时，建议主控等待约 3 秒再发送第一条指令。
3. 发送一条 ASCII 指令，最后追加换行字节 `0x0A`。也支持以 `0x0D` 或 `0x0D 0x0A` 结束。
4. 不需要发送 C 字符串结尾的 `0x00`。单条指令不要超过 127 个字符。
5. 如需确认执行结果，等待一行 `OK ...` 或 `ERR ...` 后再发送下一条指令。

通用 C 伪代码示例（`uart_send_*` 请替换为主控 SDK 的发送接口）：

```c
static void esp32_send_command(const char *command)
{
    uart_send_bytes((const uint8_t *)command, strlen(command));
    uart_send_byte('\n');
}

esp32_send_command("BL 50");
esp32_send_command("VPLAY 1");
esp32_send_command("APLAY 1");
```

例如 `BL 50\n` 实际发送的十六进制字节为：

```text
42 4C 20 35 30 0A
```

GPIO43 除协议响应外还会输出 ESP-IDF 启动和运行日志。主控接收程序应按换行分帧，并只处理下列前缀；其他行可以忽略：

```text
OK ...
ERR ...
STATUS ...
INFO ...
VLIST / VIDLIST / ALIST / FIMGLIST / IMGLIST
```

若主控不需要反馈，可以不连接 RX，仅发送带换行的指令。

## 视频指令

### Flash 视频

| 指令 | 说明 | 成功响应 |
| --- | --- | --- |
| `VLIST` | 列出 Flash 中的 AVI 视频及序号 | `VLIST` 后跟列表 |
| `VPLAY` | 播放 Flash 中第 1 个 AVI | `OK VPLAY <filename>` |
| `VPLAY <N>` | 播放 Flash 中第 N 个 AVI | `OK VPLAY <filename>` |
| `VPLAY <filename.avi>` | 按文件名播放 Flash AVI | `OK VPLAY <filename>` |

### TF 卡视频

| 指令 | 说明 | 成功响应 |
| --- | --- | --- |
| `VIDLIST` | 递归列出 TF 卡中的 AVI 视频及序号 | `VIDLIST` 后跟列表 |
| `VID <N>` | 播放 TF 卡中第 N 个 AVI | `OK VID <filename>` |
| `VID <filename.avi>` | 按文件名播放 TF 卡 AVI | `OK VID <filename>` |

### 通用视频控制

| 指令 | 说明 | 成功响应 |
| --- | --- | --- |
| `VPAUSE` | 暂停当前 Flash 或 TF 视频 | `OK VPAUSE` |
| `VRESUME` | 继续当前暂停的视频 | `OK VRESUME` |
| `VSTOP` | 停止当前 Flash 或 TF 视频并回到空闲 | `OK VSTOP` |

Flash 和 TF 视频均要求 AVI/MJPEG，最大分辨率为 320×320。播放器只显示 MJPEG 图像；AVI 内的音频块会被跳过，不输出声音。

## 图片与 TF 卡目录

### Flash 图片

| 指令 | 说明 | 成功响应 |
| --- | --- | --- |
| `FIMGLIST` | 列出 Flash 中的 JPEG 图片及序号 | `FIMGLIST` 后跟列表 |
| `FIMG <N>` | 显示 Flash 中第 N 个 JPEG | `OK FIMG loading` |
| `FIMG <filename.jpg>` | 按文件名显示 Flash JPEG | `OK FIMG loading` |

`FIMG` 加载完成后会再次返回 `OK FIMG name widthxheight`。

### TF 卡目录与图片

| 指令 | 说明 |
| --- | --- |
| `SDLIST [page]` | 在 LCD 上分页显示 TF 卡根目录 |
| `IMGLIST` | 递归返回 TF 卡中的 `.jpg/.jpeg` 文件及序号 |
| `IMG <N>` | 显示第 N 个 JPEG 文件 |
| `IMG <filename.jpg>` | 按文件名显示 JPEG |

`IMG` 开始时先返回 `OK IMG loading`，完成后返回 `OK IMG name widthxheight`。支持 Baseline JPEG，文件大小不超过 1 MiB，解码尺寸不超过 320×320；小图自动居中，Progressive JPEG 不支持。图片序号按 FAT 目录原始遍历顺序生成。若执行前或读取过程中检测到 SD 卡拔出/无响应，自动改为异步执行 `FIMG SDCard.jpg`，并返回 `OK FIMG loading`，避免显示 `IMAGE ERROR`。

USB Serial-JTAG 默认输入编码为 UTF-8，UART1 默认输入编码为 GBK；`IMG`、`VID`、`APLAY` 的文件名参数会按当前链路编码转换为 FATFS 使用的 GBK，因此可以直接从 JTAG 发送中文相对路径。

## 音频指令

| 指令 | 说明 | 成功响应 |
| --- | --- | --- |
| `ALIST` | 列出 `.pcm` 和 `.mp3` 文件 | `ALIST` 后跟列表 |
| `APLAY <N/filename>` | 播放指定音频并循环当前曲目；`music/vocal/` 下的路径为兼容旧版 CA51 自动单播一次，`music/1.mp3` 等背景音乐仍循环；将 `AUDIO_AUTO_PLAYLIST_ENABLE` 改为 `1` 可恢复非 vocal 音频按 `ALIST` 顺序轮播 | `OK APLAY` |
| `APLAYONCE <N/filename>` | 从头播放指定音频一次，结束后自动停止并关闭功放；会替换当前音频，不发送完成通知 | `OK APLAYONCE` |
| `ASTOP` | 停止音频 | `OK ASTOP` |
| `AMUTE` | 切换静音 | `OK AMUTE on/off` |
| `VOL <5-100>` | 设置音量并掉电保存 | `OK VOL <value>` |
| `VOL+` / `VOL-` | 音量增加/减少 1 | `OK VOL <value>` |
| `VOL++` / `VOL--` | 音量增加/减少 10 | `OK VOL <value>` |

音频状态与显示状态独立：`APLAY` 不会停止视频或取消图片加载，`VPLAY`、`IMG`、`SDLIST` 也不会停止音频。`APLAY` 对 `music/vocal/` 路径兼容旧版 CA51，单次结束后自动关闭功放；背景音乐路径仍循环当前曲目，将 `AUDIO_AUTO_PLAYLIST_ENABLE` 改为 `1` 可恢复非 vocal 音频按目录轮播，`ASTOP` 停止音频。视频和图片共用 LCD，因此二者仍互斥。音频运行于 CPU1 独立任务，显示调度运行于 CPU0；各媒体独立播放，不做音画时间轴同步。`SLEEP` 会停止显示和音频，并暂停 1 ms 主调度 tick，进入低频 UART/JTAG 命令轮询。

### CA51F 眼保仪训练资源

CA51F 使用已有的 `IMG`、`VID`、`APLAYONCE`、`APLAY` 指令组合，不需要 ESP32 新增训练专用指令。路径参数通过 UART1 按 GBK 发送；视频文件必须已经转换为 AVI/MJPEG 后放入 SD 卡：

| 训练模式 | 档位图片 | 视频 | vocal | 背景音乐 |
| --- | --- | --- | --- | --- |
| 散光 | 无 | `video/散光训练.avi` | `music/vocal/散光.mp3` | `music/1.mp3` |
| 弱视 | 无 | `video/弱视训练.avi` | `music/vocal/弱视.mp3` | `music/1.mp3` |
| 斜视 | 无 | `video/斜视训练.avi` | `music/vocal/斜视.mp3` | `music/1.mp3` |
| 睫状肌近视远视 | 无 | `video/睫状肌近视远视训练.avi` | `music/vocal/近视.mp3` | `music/1.mp3` |
| 脉冲档位 0～15 | `img/脉冲训练N.jpg` | 无 | `music/vocal/脉冲按摩.mp3` | `music/1.mp3` |

四个视频模式进入时直接发送 `VID` 和对应 vocal 的 `APLAYONCE`，取消训练提示图及约 1 秒等待。CA51 根据资源实测的 vocal 时长（约 2.74～2.95 秒）加 500 ms 缓冲后，发送 `APLAY music/1.mp3` 循环背景音乐。vocal 单次播放完成即停止，ESP32 不提供音频完成通知，因此替换 vocal 文件后应由 CA51 重新核对等待时间。脉冲模式继续使用 `IMG` 显示 0～15 档图片，进入时单播 vocal 后接背景音乐，调档只更新图片；EMS 由 CA51 负责。

## 背光指令

| 指令 | 说明 | 成功响应 |
| --- | --- | --- |
| `BL <5-100>` | 设置 LCD 背光亮度百分比并掉电保存 | `OK BL <value>` |
| `BL+` / `BL-` | 背光增加/减少 1 | `OK BL <value>` |
| `BL++` / `BL--` | 背光增加/减少 10 | `OK BL <value>` |
| `BL` / `BL?` | 查询当前设定亮度 | `OK BL <value>` |
| `BLOFF` | 临时关闭背光，不修改 NVS | `OK BLOFF` |
| `BLON` | 恢复临时关闭前的背光亮度 | `OK BLON` |

背光由 GPIO1 的 1 kHz LEDC 硬件 PWM 驱动。`SLEEP` 会关闭实际 PWM 输出但保留设定值；休眠期间仍可用 `BL` 修改待恢复亮度，`WAKE` 后按该亮度恢复。

脉冲按摩模式由 CA51 在连续 5 秒无按键后发送 `BLOFF`，任意 UP、DOWN 或 MODE 按键活动后发送 `BLON`。ESP32 在对应图片或视频首帧完成后恢复背光，因此换脉冲档位、直接切入视频和息屏关机显示 `close.jpg` 时不会先露出半成品画面；临时关闭不影响视频、音频、EMS 或训练计时，离开脉冲模式时也会恢复背光。

音量和背光设置保存在 NVS 的 `eyecare` 命名空间，重启后自动恢复。LCD 初始化阶段背光保持关闭，启动约 1 秒后才按保存的背光值开启。

## 系统指令

| 指令 | 说明 |
| --- | --- |
| `STATUS` | 查询显示、音频和背光亮度状态 |
| `INFO` | 查询剩余堆内存 |
| `OTAINFO` | 查询当前 OTA 运行槽位（`ota_0`/`ota_1`）、固件版本与 Flash 加密状态（仅 `product` 分支） |
| `<CONFIG_EYECARE_OTA_TRIGGER_CMD> [filename]` | 大小写敏感的 TF 卡本地 OTA 触发指令（默认 `LC_EYECARE_OTA_9F4A2C`，量产构建可通过 `build_production.ps1 -OtaCommand` 覆盖）；日志脱敏且连续失败 3 次当次启动锁定；简单明文 `OTA` 已禁用 |
| `SLEEP` / `WAKE` | 进入/退出低功耗命令睡眠 |
| `RST` | 重启 ESP32 |

进入睡眠后，两条链路仍同时接收命令。睡眠期间只处理 `WAKE`、`SLEEP`、`STATUS`、`INFO`、`ENC`、`BL`、`CA51FWD` 和 `RST`；视频、图片、音频及其他业务指令返回 `ERR SLEEP`。`BL` 在睡眠期间只更新唤醒后的待恢复亮度，不会重新打开背光。

## 工程调试指令

以下指令仅用于硬件诊断，不应写入 CA51F352P4 的量产控制流程：

| 指令 | 作用 | 风险 |
| --- | --- | --- |
| `GPIO5` / `G5` | 翻转 GPIO5 电平 | GPIO5 是 ES8311 I2C SCL，会中断音频控制 |
| `GPIO5 <0/1>` | 强制设置 GPIO5 并回读引脚实际电平 | 会把 I2C SCL 改成普通推挽输出 |
| `GPIO4 <0/1>` | 强制设置 GPIO4 并回读引脚实际电平 | GPIO4 是 ES8311 I2C SDA，会破坏 I2C 通信 |
| `I2CTEST` | 启动或停止约 1 kHz 的 ES8311 I2C 读测试 | 仅供示波器观察，增加总线负载 |
| `I2CFIX` | 对 I2C 总线执行 GPIO 恢复脉冲 | 会暂时接管 SDA/SCL 引脚 |

误发 `GPIO4`、`GPIO5` 或 `I2CFIX` 后，音量控制和音频初始化可能失效；正常业务只使用前述视频、图片、音频、背光和系统指令。

## 错误响应

格式通常为 `ERR <reason>`，例如 `ERR no sd`、`ERR no such file`、`ERR IMG ESP_ERR_INVALID_SIZE`。未知指令返回 `ERR unknown: <command>`。

## 使用示例

```text
VLIST\n
VPLAY 1\n
VIDLIST\n
VID 1\n
FIMGLIST\n
FIMG 1\n
IMGLIST\n
IMG 1\n
APLAY music.mp3\n
APLAYONCE music/vocal/关机提示.mp3\n
STATUS\n
VSTOP\n
ASTOP\n
```

## 生产锁定阶段（USB Serial-JTAG）

启用 `EYECARE_PRODUCTION_LOCK` 且 `EYECARE_UNLOCKED` 尚未置位时，设备尚未进入普通 UART1/媒体主循环，只接受 USB Serial-JTAG 上的单机授权命令：

```text
READ_ID\r\n
CHALLENGE\r\n
ACTIVATE <由 unlock_token.py 生成的十六进制帧>\r\n
```

`READ_ID` 返回出厂 MAC 和 NVS 16 字节序列号；`CHALLENGE` 返回一次性随机 nonce。上位机必须用离线 P-256 私钥对 nonce、MAC 和序列号签名，再发送 `ACTIVATE`。成功响应为 `ATC_OK` 并永久写入 eFuse；设备不匹配返回 `INVALID_FOR_DEVICE`，失败次数达到阈值后返回 `ERR_LOCKED`。该流程不再读取 TF 卡 `/eyecare.unlock`。
