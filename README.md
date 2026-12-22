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
arduino-cli lib install M5StackChan M5Unified M5GFX

# 下载捏脸器，固件用它的 ParamFace 库画脸
# Get the face editor; the firmware draws the face with its ParamFace library
git clone https://github.com/zziying/stackchan-face-editor ../stackchan-face-editor

# 配置 WiFi
# Configure WiFi
cp firmware/config.h.example firmware/config.h
# 编辑 config.h，填入你的 WiFi 名称、密码和 IP 设置（ESP32 只支持 2.4GHz WiFi）
# Edit config.h with your WiFi credentials and IP settings (ESP32 supports 2.4GHz WiFi only)

# 编译烧录
# Compile and upload
arduino-cli compile --fqbn m5stack:esp32:m5stack_cores3 --library ../stackchan-face-editor/lib/ParamFace firmware/
arduino-cli upload --fqbn m5stack:esp32:m5stack_cores3 --port /dev/cu.usbmodem* firmware/
```

### 2. 验证 / Verify

浏览器打开 `http://<StackChan的IP>/`，能看到控制面板就成功了。

Open `http://<stackchan-ip>/` in your browser. If you see the control panel, you're good.

### 3. 安装主机依赖 / Install Host Dependencies

装了 [uv](https://docs.astral.sh/uv/) 可以跳过这一步：用 `uv run --script host/xxx.py` 代替 `python host/xxx.py`，依赖会自动装好。

With [uv](https://docs.astral.sh/uv/) you can skip this step: use `uv run --script host/xxx.py` instead of `python host/xxx.py` and dependencies are installed automatically.

```bash
pip install opencv-python mediapipe numpy

# 可选：人脸身份识别
# Optional: face identity verification
pip install insightface onnxruntime

# 可选：语音合成
# Optional: text-to-speech
pip install edge-tts        # 免费TTS / free TTS
pip install requests        # ElevenLabs TTS 需要 / required for ElevenLabs TTS

# 可选：听写（另需 whisper.cpp 的 whisper-cli 和一个 GGML 模型）
# Optional: speech-to-text (also needs whisper-cli from whisper.cpp and a GGML model)
pip install webrtcvad-wheels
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

# 使用 ElevenLabs（需要 API key，在 .env 文件中配置）。边生成边播，约 1 秒出声
# Use ElevenLabs (requires an API key, configured in .env). Streamed: sound starts in about 1s
python host/speak.py --host <StackChan的IP> "你好世界"
```

`.env` 放在当前目录或 `host/` 下 / Put `.env` in the current directory or in `host/`:

```bash
ELEVEN_API_KEY=...
ELEVEN_VOICE_ID=...
```

### 6. 不开电脑也能说话 / Speak Without a Computer

在 `config.h` 里填好 `TTS_URL` 等几项（里面有 ElevenLabs 的例子）再烧录，固件就会自己去拿语音。之后手机上任何能发 HTTP 请求的 App 都能让它说话、换表情、转头，不需要电脑。

Fill in `TTS_URL` and friends in `config.h` (it contains an ElevenLabs example) before flashing, and the firmware fetches speech by itself. Any phone app that can send HTTP requests can then make it talk, change its face and turn its head, no computer needed.

```
http://<StackChan的IP>/say?text=你好&expr=happy
```

- TTS 服务要接受 JSON POST，并返回 16kHz 16-bit 单声道裸 PCM。返回 mp3 的服务不能直接用。
  The TTS service must accept a JSON POST and return raw 16kHz 16-bit mono PCM. Services that return mp3 won't work directly.
- API key 会存进固件，HTTPS 证书不做校验。请用有额度上限的 key。
  The API key is stored in the firmware and HTTPS certificates are not verified. Use a key with a spending limit.
- 用手机热点时要开 2.4GHz（iPhone 打开"最大兼容性"），`config.h` 里的 IP 设置也要改成热点的网段。
  On a phone hotspot, use 2.4GHz (on iPhone, turn on "Maximize Compatibility") and change the IP settings in `config.h` to the hotspot's subnet.

## HTTP API 接口 / HTTP API Reference

所有接口返回 JSON（`/camera` 返回 JPEG 图片）。

All endpoints return JSON (`/camera` returns a JPEG image).

| 接口 Endpoint | 方法 Method | 说明 Description |
|------|------|------|
| `/` | GET | 控制面板（HTML）<br>Control panel (HTML) |
| `/face?expr=<表情>` | GET | 设置表情：`neutral`、`happy`、`sad`、`angry`、`sleepy`、`doubt`、`love`、`eyeroll`、`shy`。30 秒后自动回 `neutral`，加 `hold=1` 则保持。不带 `expr` 时返回当前的 face.json<br>Set expression: `neutral`, `happy`, `sad`, `angry`, `sleepy`, `doubt`, `love`, `eyeroll`, `shy`. Returns to `neutral` after 30s unless `hold=1`. Without `expr`, returns the current face.json |
| `/face?save=1` | POST | 换脸，body 是 face.json（`Content-Type: application/json`）。不带 `save=1` 只到重启为止<br>Replace the face with the face.json in the body (`Content-Type: application/json`). Without `save=1` it lasts until reboot |
| `/servo?yaw=N&pitch=N&speed=N` | GET | 控制舵机。Yaw: -1280 到 1280，Pitch: 0 到 900，Speed: 0 到 1000<br>Move servos. Yaw: -1280 to 1280, Pitch: 0 to 900, Speed: 0 to 1000 |
| `/camera` | GET | 拍照，返回 JPEG（320x240）<br>Capture a JPEG photo (320x240) |
| `/status` | GET | 设备状态（电池、舵机位置、WiFi信号、运行时间）<br>Device status (battery, servo position, WiFi RSSI, uptime) |
| `/home` | GET | 舵机回到初始位置<br>Center servos to home position |
| `/touch` | GET | 触摸传感器读数（前、中、后）<br>Touch sensor readings (front, middle, back) |
| `/record?seconds=N` | GET | 录音，返回 WAV。可选：`vad=1` 语音活动检测，`led=0` 关LED<br>Record audio, returns WAV. Optional: `vad=1` voice activity detection, `led=0` hide LED |
| `/stream?port=N` | GET | 把麦克风 PCM 流推到主机 TCP 端口（16kHz mono int16）。主机断开即停<br>Stream mic PCM to a host TCP port (16kHz mono int16). Stops when the host disconnects |
| `/play?url=<url>` | GET | 边收边播，不限时长，支持唇形同步。默认是 WAV（16-bit 单声道）；`fmt=pcm&rate=16000` 播裸 PCM 流；`vol=0-100` 音量。播完才返回<br>Play while downloading, any length, with lip sync. WAV (16-bit mono) by default; `fmt=pcm&rate=16000` for a raw PCM stream; `vol=0-100` for volume. Returns when playback ends |
| `/say?text=<文字>` | GET | 固件直接调用 TTS 服务说话，带字幕（先在 `config.h` 配置 `TTS_URL`）。可选：`expr=<表情>`、`vol=0-100`<br>Speak via a TTS service, with subtitles (set `TTS_URL` in `config.h` first). Optional: `expr=<expression>`, `vol=0-100` |
| `/speech?text=<文字>` | GET | 显示字幕，`text` 留空清除。可选：`dur=<毫秒>` 配合语音自动翻页，不传则按字数估算<br>Display subtitles, empty `text` clears them. Optional: `dur=<ms>` paces the paging, estimated from the text if omitted |
| `/volume` | GET | 麦克风音量（RMS + 峰值）<br>Mic volume level (RMS + peak) |

## 换一张脸 / Change the Face

默认的脸是 `faces/ke_1am.json`。想换成自己的，用[网页捏脸器](https://github.com/zziying/stackchan-face-editor)捏一张，导出 face.json，不用重新烧录：

The default face is `faces/ke_1am.json`. To use your own, design one in the [web face editor](https://github.com/zziying/stackchan-face-editor), export the face.json and send it over. No re-flashing needed:

```bash
curl -X POST -H "Content-Type: application/json" --data-binary @my_face.json "http://<StackChan的IP>/face?save=1"
```

想换回默认的脸，把 `faces/ke_1am.json` 同样发过去。

To go back to the default, send `faces/ke_1am.json` the same way.

## 人脸检测原理 / How Face Detection Works

`find_face.py` 的工作流程：

How `find_face.py` works:

1. **检查当前朝向**，没找到就从上次找到人的位置开始，由近到远扫描 12 个预设角度，等舵机停稳再拍照
   **Check the current view**, then scan 12 preset angles outward from where the face was last found, waiting for the servos to settle before each photo
2. **检测人脸** —— MediaPipe。没有脸库时要连续两帧都有脸才算（防误检）
   **Detect** — MediaPipe. Without a face database, two frames in a row are required (avoids false positives)
3. **身份验证**（可选） —— 用 InsightFace ArcFace 与预存的 embedding 比对。脸被画面边缘切掉时常常认不出，所以会先转过去对正再认一次
   **Verify identity** (optional) — compare against a stored embedding with InsightFace ArcFace. A face cut off by the frame edge often fails, so it turns to center the face and checks again
4. **居中** —— 微调舵机，把人脸放到画面中央
   **Center** — nudge the servos until the face is in the middle of the frame
5. **输出** —— JSON 结果，包含置信度、位置、相似度
   **Output** — JSON result with confidence, position, and similarity score

认错人就调高 `--threshold`（默认 0.35）。想知道为什么没找到，加 `--trace <目录>`，会留下每一帧和判定原因（里面有人脸照片，注意保管）。

If it mistakes other people for you, raise `--threshold` (default 0.35). To see why a face was missed, add `--trace <dir>`: it keeps every frame and the reason it was rejected (these are photos of people, so handle with care).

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

### MCP（Claude Code 等 / Claude Code and other MCP clients）

装好 [uv](https://docs.astral.sh/uv/)，然后一行命令：

Install [uv](https://docs.astral.sh/uv/), then run one command:

```bash
claude mcp add stackchan -e STACKCHAN_HOST=<StackChan的IP> -- uv run --script /绝对路径/stackchan-openapi/host/mcp_server.py
```

其他 MCP 客户端 / Other MCP clients:

```json
{
  "mcpServers": {
    "stackchan": {
      "command": "uv",
      "args": ["run", "--script", "/absolute/path/to/stackchan-openapi/host/mcp_server.py"],
      "env": { "STACKCHAN_HOST": "192.168.0.162" }
    }
  }
}
```

| 工具 Tool | 说明 Description |
|------|------|
| `speak` | 说话，带字幕、口型和表情 / Talk, with subtitles, lip sync and an expression |
| `set_face` | 换表情 / Change the expression |
| `look` | 转头，单位是度 / Turn the head, in degrees |
| `take_photo` | 拍照，AI 直接看到图片 / Take a photo that the AI can see |
| `find_face` | 找人、对正、拍照 / Find a person, face them, take a photo |
| `listen` | 听一段话并转成文字 / Listen and transcribe |
| `status` | 电量、朝向、WiFi / Battery, head position, WiFi |

- MCP 服务在你的电脑上本地运行，电脑和 StackChan 要在同一个局域网。
  The server runs locally; your computer and StackChan must be on the same LAN.
- 可选环境变量：`STACKCHAN_FACE_DB`（`register_face.py` 生成的 .pkl，只找这个人）、`STACKCHAN_LANGUAGE`（听写语言，默认 `zh`）、`ELEVEN_API_KEY` / `ELEVEN_VOICE_ID`（不设就用免费的 edge-tts）。
  Optional environment variables: `STACKCHAN_FACE_DB` (a .pkl from `register_face.py`, to look for that person only), `STACKCHAN_LANGUAGE` (for `listen`, default `zh`), `ELEVEN_API_KEY` / `ELEVEN_VOICE_ID` (free edge-tts is used if unset).
- `find_face`、`speak`、`listen` 第一次用时要下载依赖，会慢一些。`listen` 另需 whisper-cli 和模型。
  `find_face`, `speak` and `listen` download their dependencies on first use, so the first call is slow. `listen` also needs whisper-cli and a model.

### 其他方式 / Anything Else

所有 Python 脚本都是独立的命令行工具，不依赖任何特定 AI 框架；直接发 HTTP 请求也能控制 StackChan 的一切。

All Python scripts are standalone command-line tools with no dependency on any AI framework, and plain HTTP requests are enough to control everything on the StackChan.

## 测试 / Tests

```bash
pip install pytest requests mcp webrtcvad-wheels
pytest tests
```

不需要设备 / No device needed.

## License

MIT
