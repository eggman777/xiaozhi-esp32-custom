# xiaozhi-esp32-custom

基于开源项目 [xiaozhi-esp32](https://github.com/78/xiaozhi-esp32) 的定制固件，运行在 [Waveshare ESP32-S3-Touch-LCD-1.54](https://www.waveshare.net/shop/ESP32-S3-Touch-LCD-1.54.htm)（240×240 触摸屏）上。

在保留小智 AI 语音助手完整功能的基础上，本固件重新设计了桌面交互界面，并围绕桌面摆件场景加入了时钟/闹钟、番茄钟、水流互动、相册和录音机等应用。

## 分支说明

| 分支 | 内容 |
| --- | --- |
| `main` | 跟踪上游 `78/xiaozhi-esp32`，不包含定制代码 |
| `feature/waveshare-lcd154-custom` | 定制固件，基于上游提交 `aef367f` |

> GitHub 仓库的默认分支是 `main`，获取定制固件请切换到 `feature/waveshare-lcd154-custom`。

## 功能特性

### 桌面

- 磁贴启动器：6 个应用入口（Assistant / Clock / Focus / Water / Album / Recorder），顶部显示实时时间
- 按压下沉回弹、交错入场等动画
- 任意应用内从屏幕底部边缘上滑返回上一层，最终回到启动器
- 时钟、番茄钟、水流互动、相册、录音机在运行期间保持屏幕常亮，不触发自动息屏/关机

### Assistant —— 小智 AI 助手

- 继承上游全部能力：Wi-Fi 配网、离线唤醒词、WebSocket 与 MQTT+UDP 两种协议、流式 ASR + LLM + TTS 对话、设备端 / 云端 MCP 等（详见 [xiaozhi-esp32 上游文档](https://github.com/78/xiaozhi-esp32)）
- 程序化绘制的双眼替代了上游的静态表情：随对话情绪和设备状态平滑变形；支持触摸互动、待机时自动眨眼与微动作
- 声音注视：利用板载左右双麦估计声源方向，眼睛会转向传来声音的一侧
- 倾斜跟随：眼睛随板子倾斜方向移动（QMI8658 加速度计）
- 针对 240×240 屏幕优化了多行字幕显示（最多两行）

### Clock —— 时钟与闹钟

- 翻页时钟桌面
- 闹钟：支持开关、时间编辑和重复模式（仅一次 / 每天 / 工作日）
- 响铃：使用内置独立铃声（`alarm.ogg`）每 3 秒重播，可关闭或贪睡（达到贪睡次数上限后自动关闭）

### Focus —— 番茄钟

- 专注 / 短休息 / 长休息循环（默认 25 / 5 / 15 分钟，每 4 轮专注后进入长休息）
- 各项时长与长休间隔均可在设置页调整
- 阶段结束时播放提示音，计时期间保持屏幕常亮

### Water —— 水流互动

- 基于 QMI8658 加速度计实时模拟液体晃动：倾斜板子，水会随之流动
- 双击屏幕重置

### Album —— 相册 / 桌面摆件

- 全屏显示照片，滑动切换；可作为桌面摆件常亮显示
- 照片保存在 TF 卡 `/sdcard/album` 下（单张 JPEG 上限 200 KB，最多 1024 张）；相册为空时显示 3 张内置示例图
- 双槽索引保证保存过程中掉电不丢失原有相册；旧固件存放在 flash 中的相册会在首次使用时自动迁移到 TF 卡
- Wi-Fi 网页管理：设备已连接小智配对的 Wi-Fi 时，进入相册会显示 `http://<设备IP>:8080` 地址，同一局域网的手机或电脑浏览器打开后，可上传照片（网页端裁剪为正方形）、删除和调整顺序

### Recorder —— 录音机

- 录音格式：Opus 单声道 24 kHz，64 kbps
- 存储：优先存 TF 卡 `/sdcard/rec`（单条最长 60 分钟）；未插卡时存入 PSRAM 临时内存（单条最长 30 分钟，重启后清空）
- 可滚动列表、播放/暂停、重命名、删除，并显示存储空间
- 语音命名：联网状态下通过小智服务的语音识别说出名称，确认后保存
- 进入录音机时暂停唤醒词与 AI 对话，退出后恢复

## 硬件要求

- Waveshare ESP32-S3-Touch-LCD-1.54 开发板（ESP32-S3、240×240 LCD、触摸、双麦、QMI8658 IMU、TF 卡槽）
- TF 卡（FAT 格式，固件不会自动格式化）：用于相册照片与录音的持久存储；不插卡时相册使用内置示例图，录音存临时内存

> 说明：仓库仍保留上游 xiaozhi-esp32 支持的其余板型代码与构建配置，但本次定制的桌面 UI 及新增应用仅针对 Waveshare ESP32-S3-Touch-LCD-1.54 适配和验证，其他板型未适配。

## 编译与烧录

环境要求与上游一致：**ESP-IDF v6.0.1 或更高版本**（推荐 `release/v6.1` 分支），ESP-IDF 5.x 不受支持。

```bash
# 1. 克隆并切换到定制分支
git clone -b feature/waveshare-lcd154-custom https://github.com/eggman777/xiaozhi-esp32-custom.git
cd xiaozhi-esp32-custom

# 2. 设置目标芯片
idf.py set-target esp32s3

# 3. 选择板型：Xiaozhi Assistant -> Board Type -> Waveshare ESP32-S3-Touch-LCD-1.54
idf.py menuconfig

# 4. 编译
idf.py build

# 5. 烧录并查看串口日志（Windows 下端口形如 COM3）
idf.py -p <PORT> flash monitor
```

- 首次编译会通过 IDF Component Manager 下载依赖组件（包含本分支新增的 `waveshare/qmi8658`），需要联网
- 板级编译参数已写入 `main/boards/waveshare/esp32-s3-touch-lcd-1.54/config.json`；`sdkconfig.defaults` 也已调整为性能优化编译、LVGL 10 ms 刷新周期和 1000 Hz FreeRTOS tick，无需手动修改
- 设备配网与后端服务配置与上游一致，参见 [xiaozhi 文档](https://docs.xiaozhi.me/)

## 目录结构（主要定制文件）

| 文件 | 说明 |
| --- | --- |
| `main/display/home_ui.cc/.h` | 桌面启动器，以及时钟、闹钟、番茄钟、水流互动、相册、录音机的界面与交互 |
| `main/display/voice_recorder.cc/.h` | 录音、Opus 编码存储、播放与语音命名 |
| `main/display/photo_album.cc/.h` | 相册存储（TF 卡双槽索引、旧 flash 迁移、渲染） |
| `main/display/album_upload.cc/.h` | 相册 Wi-Fi 网页管理 |
| `main/display/sd_storage.cc/.h` | TF 卡挂载与空间信息（相册、录音共用） |
| `main/display/eye_face.cc/.h` | 程序化双眼绘制与表情/注视动画 |
| `main/audio/sound_direction.cc/.h` | 双麦声源方向估计 |
| `main/boards/waveshare/esp32-s3-touch-lcd-1.54/` | 板级配置：QMI8658、TF 卡、显示与双眼集成 |
| `main/assets/photos/`、`main/assets/fonts/` | 内置示例照片与界面字体 |

## 已知限制

- 仅适配 Waveshare ESP32-S3-Touch-LCD-1.54
- 相册单张 JPEG 不超过 200 KB、总数不超过 1024 张；网页上传要求设备已连接 Wi-Fi
- 录音机的语音命名依赖联网与小智服务
- TF 卡需为 FAT 格式；开机初期若内存紧张，挂载会自动重试

## 致谢与许可

本项目基于 [78/xiaozhi-esp32](https://github.com/78/xiaozhi-esp32)，遵循 MIT 许可证，上游代码版权归原作者所有，详见 [LICENSE](LICENSE)。
上游原始 README 可在其 [GitHub 仓库](https://github.com/78/xiaozhi-esp32) 或本仓库的 `main` 分支中查看。
