# StackChan HTTP API

把 [StackChan](https://github.com/stack-chan/stack-chan) 变成一个通过 WiFi HTTP 接口控制的机器人。所有 AI/ML 计算在主机电脑上运行——ESP32 只负责硬件控制。

Turn your [StackChan](https://github.com/stack-chan/stack-chan) into a robot controlled over a WiFi HTTP API. All AI/ML computation runs on a host computer — the ESP32 only handles the hardware.

## 架构 / Architecture

```
主机电脑 Host (Mac/PC/RPi)              StackChan (ESP32-S3)
┌───────────────────────┐               ┌────────────────────┐
│                       │               │                    │
│  你的 AI/应用/脚本      │─── HTTP ────▶ │  HTTP API 服务器    │
│  Your AI/App/Script   │               │  HTTP API Server   │
│                       │               │                    │
│  find_face.py         │◀── JPEG ────  │  摄像头 Camera      │
│  (MediaPipe +         │─── 舵机 ───▶   │  舵机 Servos        │
│   InsightFace)        │─── 音频 ───▶   │  扬声器 Speaker     │
│                       │◀── 音频 ────   │  麦克风 Mic         │
│  face_tracker.py      │─── 表情 ───▶   │  表情屏 Display     │
│  speak.py             │               │  触摸 Touch         │
│                       │               │                    │
└───────────────────────┘               └────────────────────┘
```

**为什么这样设计？** ESP32 跑不了 ML 模型，但硬件很好（摄像头、舵机、麦克风、扬声器、触摸）。通过 HTTP 暴露所有硬件能力，你可以在主机上用任何语言/框架/AI 来控制它。

**Why this design?** The ESP32 can't run ML models, but its hardware is great (camera, servos, mic, speaker, touch). By exposing everything over HTTP, you can control it from the host with any language, framework, or AI.

## 硬件 / Hardware

- M5Stack StackChan 套件（CoreS3 ESP32-S3）/ M5Stack StackChan Kit (CoreS3 ESP32-S3)
  - GC0308 摄像头、双麦克风、扬声器 / GC0308 camera, dual microphones, speaker
  - 2个舵机（水平 ±128°、垂直 0-90°）/ 2x servos (yaw ±128°, pitch 0-90°)
  - 触摸传感器（头顶3区电容触摸）/ Touch sensors (3-zone capacitive, top of head)
  - 2.0寸彩色显示屏（320x240）/ 2.0" color display (320x240)

## 快速开始 / Quick Start

### 1. 烧录固件 / Flash the Firmware

```bash
# 安装 arduino-cli 和 M5Stack 板支持
# Install arduino-cli and M5Stack board support
brew install arduino-cli   # macOS
arduino-cli core install m5stack:esp32

# 配置 WiFi
# Configure WiFi
cp firmware/config.h.example firmware/config.h
# 编辑 config.h，填入你的 WiFi 名称、密码和 IP 设置
# Edit config.h with your WiFi credentials and IP settings

# 编译烧录
# Compile and upload
arduino-cli compile --fqbn m5stack:esp32:m5stack_cores3 firmware/
arduino-cli upload --fqbn m5stack:esp32:m5stack_cores3 --port /dev/cu.usbmodem* firmware/
```

### 2. 验证 / Verify

浏览器打开 `http://<StackChan的IP>/`，能看到控制面板就成功了。

Open `http://<stackchan-ip>/` in your browser. If you see the control panel, you're good.

### 3. 安装主机依赖 / Install Host Dependencies

```bash
pip install opencv-python mediapipe numpy

# 可选：人脸身份识别
# Optional: face identity verification
pip install insightface onnxruntime

# 可选：语音合成
# Optional: text-to-speech
pip install edge-tts        # 免费TTS / free TTS
pip install requests        # ElevenLabs TTS 需要 / required for ElevenLabs TTS
```

### 4. 人脸查找 / Find a Face

```bash
# 检测任意人脸
# Detect any face
python host/find_face.py --host <StackChan的IP>

# 带身份识别（只找特定的人）
# With identity verification (find a specific person only)
python host/register_face.py 照片1.jpg 照片2.jpg -o my_face.pkl
python host/find_face.py --host <StackChan的IP> --face-db my_face.pkl

# 持续人脸追踪
# Continuous face tracking
python host/face_tracker.py --host <StackChan的IP>
```

### 5. 语音合成 / Text-to-Speech

```bash
# 使用免费的 edge-tts
# Use the free edge-tts
python host/speak.py --edge --host <StackChan的IP> "你好世界"

# 使用 ElevenLabs（需要 API key，在 .env 文件中配置）
# Use ElevenLabs (requires an API key, configured in .env)
python host/speak.py --host <StackChan的IP> "你好世界"
```

## HTTP API 接口 / HTTP API Reference

所有接口返回 JSON（`/camera` 返回 JPEG 图片）。

All endpoints return JSON (`/camera` returns a JPEG image).

| 接口 Endpoint | 方法 Method | 说明 Description |
|------|------|------|
| `/` | GET | 控制面板（HTML）<br>Control panel (HTML) |
| `/face?expr=<表情>` | GET | 设置表情：`neutral`、`happy`、`sad`、`angry`、`sleepy`、`doubt`、`love`、`eyeroll`<br>Set expression: `neutral`, `happy`, `sad`, `angry`, `sleepy`, `doubt`, `love`, `eyeroll` |
| `/servo?yaw=N&pitch=N&speed=N` | GET | 控制舵机。Yaw: -1280 到 1280，Pitch: 0 到 900，Speed: 0 到 1000<br>Move servos. Yaw: -1280 to 1280, Pitch: 0 to 900, Speed: 0 to 1000 |
| `/camera` | GET | 拍照，返回 JPEG（320x240）<br>Capture a JPEG photo (320x240) |
| `/status` | GET | 设备状态（电池、舵机位置、WiFi信号、运行时间）<br>Device status (battery, servo position, WiFi RSSI, uptime) |
| `/home` | GET | 舵机回到初始位置<br>Center servos to home position |
| `/touch` | GET | 触摸传感器读数（前、中、后）<br>Touch sensor readings (front, middle, back) |
| `/record?seconds=N` | GET | 录音，返回 WAV。可选：`vad=1` 语音活动检测，`led=0` 关LED<br>Record audio, returns WAV. Optional: `vad=1` voice activity detection, `led=0` hide LED |
| `/stream?port=N` | GET | 把麦克风 PCM 流推到主机 TCP 端口（16kHz mono int16）。主机断开即停<br>Stream mic PCM to a host TCP port (16kHz mono int16). Stops when the host disconnects |
| `/play?url=<url>` | GET | 从 URL 拉取并播放 WAV（最大 2MB ≈ 62秒），支持唇形同步<br>Fetch and play a WAV from URL (max 2MB ≈ 62s), with lip sync |
| `/speech?text=<文字>` | GET | 显示字幕。可选：`dur=<毫秒>` 配合语音自动翻页<br>Display subtitles. Optional: `dur=<ms>` auto-paging synced to speech |
| `/volume` | GET | 麦克风音量（RMS + 峰值）<br>Mic volume level (RMS + peak) |

## 人脸检测原理 / How Face Detection Works

`find_face.py` 的工作流程：

How `find_face.py` works:

1. **检查当前朝向** —— 拍两帧双重确认（防误检）
   **Check current position** — take 2 frames for double confirmation (avoids false positives)
2. **没找到** —— 扫描 12 个预设舵机角度，逐个拍照检测
   **If no face** — scan 12 preset servo angles, capturing and detecting at each
3. **身份验证**（可选） —— 用 InsightFace ArcFace 将检测到的人脸与预存的 embedding 做余弦相似度比对
   **Identity verification** (optional) — compare the detected face against a stored embedding via InsightFace ArcFace cosine similarity
4. **居中** —— 比例控制器微调舵机，把人脸放到画面中央
   **Center** — a proportional controller fine-tunes the servos to center the face in frame
5. **输出** —— JSON 结果，包含置信度、位置、相似度
   **Output** — JSON result with confidence, position, and similarity score

`face_tracker.py` 持续运行，两种模式：

`face_tracker.py` runs continuously, in one of two modes:

- **Lazy**（默认）：每 3-10 秒看一眼，大幅移动才转头。安静不扰人。
  **Lazy** (default): checks every 3-10 seconds, only turns on large movement. Quiet and unobtrusive.
- **Active**：每 0.3 秒检测一次，紧跟人脸。响应快但舵机声音大。
  **Active**: detects every 0.3 seconds, tight tracking. Responsive, but the servos are noisy.

## 注意事项 / Notes

- **GC0308 摄像头**：没有硬件 JPEG 编码器，用 RGB565 → 软件 JPEG 转换。画质低（0.3MP）但做人脸检测够用。
  **GC0308 camera**: no hardware JPEG encoder; uses RGB565 → software JPEG conversion. Low quality (0.3MP) but sufficient for face detection.
- **麦克风和扬声器共用 I2S 总线**：半双工，不能同时录音和播放。
  **Mic and speaker share the I2S bus**: half-duplex — cannot record and play at the same time.
- **macOS 用户**：Python `socket` 连局域网设备可能报 `Errno 65`。项目里的 `curl_session.py` 通过 curl 子进程绕过了这个问题。
  **macOS users**: Python `socket` may throw `Errno 65` when connecting to LAN devices. The included `curl_session.py` works around this via a curl subprocess.
- **WiFi 睡眠已关闭**：固件里禁用了 WiFi 省电模式，避免空闲后首次连接超时。
  **WiFi sleep is disabled** in the firmware to avoid first-request timeouts after idle.
- **WAV 转换**：macOS 用 `afconvert`，Linux 需要安装 `ffmpeg`。
  **WAV conversion**: macOS uses `afconvert`; Linux needs `ffmpeg` installed.

## 接入你的 AI / Integrating with Your AI

所有 Python 脚本都是独立的命令行工具，不依赖任何特定 AI 框架。想接 Claude Code 的话，把脚本包成 MCP 工具就行；接别的 AI 也一样，发 HTTP 请求就能控制 StackChan 的一切。

All Python scripts are standalone command-line tools with no dependency on any AI framework. To integrate with Claude Code, wrap the scripts as MCP tools; for any other AI, plain HTTP requests are all it takes to control everything on the StackChan.

## License

MIT
