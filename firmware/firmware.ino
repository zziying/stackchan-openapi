/*
 * StackChan HTTP API Firmware
 * Turns StackChan into a WiFi-controlled robot with HTTP endpoints
 * for face expressions, servo, camera, audio, and touch.
 *
 * Hardware: M5Stack StackChan (CoreS3 ESP32-S3)
 * All AI/ML runs on a host computer — this firmware is the "dumb terminal".
 *
 * API endpoints:
 *   GET /           — control panel
 *   GET /face       — set expression (neutral/happy/sad/angry/sleepy/doubt/love/eyeroll/shy),
 *                     or read the current face.json when called without expr
 *   POST /face      — replace the face with a face.json (?save=1 keeps it after a reboot)
 *   GET /servo      — move servos (yaw, pitch, speed)
 *   GET /camera     — capture JPEG photo
 *   GET /status     — device status JSON
 *   GET /home       — center servos
 *   GET /touch      — touch sensor readings
 *   GET /record     — record audio (WAV)
 *   GET /stream     — stream mic PCM to host via TCP
 *   GET /play       — play WAV or raw PCM from URL (streaming, any length)
 *   GET /say        — speak text via a TTS service, no host computer needed
 *   GET /speech     — display subtitle text
 *   GET /volume     — mic volume level
 */
#include <M5StackChan.h>
#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <esp_camera.h>
#include <ParamFace.h>   // from github.com/zziying/stackchan-face-editor, see README
#include <FFat.h>
#include <HTTPClient.h>
#include <NetworkClientSecure.h>

#include "config.h"
#include "default_face.h"
#include "love_face.h"
#include "pcm_stream.h"
#include "say_text.h"

// Defaults, so that a config.h from an older version still compiles (/say stays disabled)
#ifndef TTS_URL
#define TTS_URL ""
#endif
#ifndef TTS_HEADER_NAME
#define TTS_HEADER_NAME ""
#endif
#ifndef TTS_HEADER_VALUE
#define TTS_HEADER_VALUE ""
#endif
#ifndef TTS_BODY
#define TTS_BODY "{\"text\":\"{{text}}\"}"
#endif
#ifndef SAY_VOLUME
#define SAY_VOLUME 30
#endif


// The TLS handshake of /say runs on the loop task; the default 8K stack is tight
SET_LOOP_TASK_STACK_SIZE(16 * 1024);

// ============ Face ============
// The face is data: a face.json made with https://github.com/zziying/stackchan-face-editor.
// Boot order: FFat:/face.json (saved with POST /face?save=1), then the built-in default_face.h.
// It is rendered by its own task, so it keeps moving while /play, /record or /stream block loop().
paramface::ParamFace face;
M5Canvas faceCanvas(&M5.Display);
SemaphoreHandle_t faceMutex;   // guards face.load() and g_customExpr against the render task
String g_faceJson;             // the active face.json
bool flashFsOk = false;

// Expressions beyond the six in face.json ("love", "eyeroll", "shy"), drawn on top of the face.
// Rendered only while the face is Neutral, so they come back after a touch reaction.
String g_customExpr = "";

static inline uint16_t rgb565(int32_t c) {
  return ((c >> 8) & 0xF800) | ((c >> 5) & 0x07E0) | ((c >> 3) & 0x001F);
}

// Subtitle system (replaces the library's Balloon which is too small for CJK)
// Layout is done once in handleSpeech; render thread only reads static arrays.
const int SUB_MAX_LINES = 16;
char g_subLines[SUB_MAX_LINES][64];
int g_subLineChars[SUB_MAX_LINES];
volatile int g_subNLines = 0;
int g_subTotalChars = 0;
unsigned long g_speechStart = 0;
unsigned long g_speechDurMs = 0;

// UTF-8 line breaking: CJK (3 bytes) = 16px, ASCII = 8px, max line width 292px
static void buildSubtitle(const String &text) {
  g_subNLines = 0;
  memset(g_subLineChars, 0, sizeof(g_subLineChars));
  int li = 0, lineW = 0, lineLen = 0, total = 0;
  bool full = false;
  for (unsigned int i = 0; i + 1 <= text.length() && !full;) {
    uint8_t c = text[i];
    int clen = (c < 0x80) ? 1 : (c < 0xE0) ? 2 : (c < 0xF0) ? 3 : 4;
    if (i + clen > text.length()) break;
    int cw = (clen == 1) ? 8 : 16;
    if (lineW + cw > 292 || lineLen + clen > 60) {
      g_subLines[li][lineLen] = '\0';
      if (++li >= SUB_MAX_LINES) { full = true; break; }
      lineW = 0; lineLen = 0;
    }
    for (int k = 0; k < clen; k++) g_subLines[li][lineLen++] = text[i + k];
    g_subLineChars[li]++;
    total++;
    lineW += cw;
    i += clen;
  }
  if (!full) {
    g_subLines[li][lineLen] = '\0';
    li++;
  }
  g_subTotalChars = total;
  g_subNLines = (total > 0) ? li : 0;
}

// Show a subtitle (empty text clears it). durMs paces the paging; 0 = estimate from the text,
// because a stream has no known duration.
static void showSubtitle(const String &text, unsigned long durMs) {
  g_speechDurMs = durMs ? durMs : estimateSpeechMs(text);
  g_speechStart = millis();
  buildSubtitle(text);
}

// Bottom subtitle bar: 2 lines per page, auto-paging synced to speech duration
static void drawSubtitle(M5Canvas *spi, uint16_t fg) {
  int nLines = g_subNLines;
  if (nLines <= 0) return;
  int nPages = (nLines + 1) / 2;

  int page = nPages - 1;
  unsigned long durMs = g_speechDurMs;
  unsigned long elapsed = millis() - g_speechStart;
  unsigned long acc = 0;
  for (int p = 0; p < nPages; p++) {
    int pc = g_subLineChars[p * 2] + (p * 2 + 1 < nLines ? g_subLineChars[p * 2 + 1] : 0);
    acc += (unsigned long)pc * durMs / (g_subTotalChars ? g_subTotalChars : 1);
    if (elapsed < acc) { page = p; break; }
  }

  spi->fillRoundRect(6, 168, 308, 66, 10, 0);
  spi->drawRoundRect(6, 168, 308, 66, 10, fg);
  spi->drawRoundRect(7, 169, 306, 64, 9, fg);
  spi->setFont(&fonts::efontCN_16);
  spi->setTextSize(1);
  spi->setTextColor(fg);
  spi->setTextDatum(TL_DATUM);
  bool hasL2 = (page * 2 + 1 < nLines);
  if (!hasL2) {
    spi->drawString(g_subLines[page * 2], 14, 192);
  } else {
    spi->drawString(g_subLines[page * 2], 14, 178);
    spi->drawString(g_subLines[page * 2 + 1], 14, 202);
  }
  if (nPages > 1) {
    for (int p = 0; p < nPages && p < 8; p++) {
      int dx = 302 - (nPages - 1 - p) * 10;
      if (p == page) spi->fillCircle(dx, 227, 2, fg);
      else spi->drawCircle(dx, 227, 2, fg);
    }
  }
  spi->setFont(&fonts::Font0);
}

// ============ love / eyeroll / shy ============
// Positions follow the parts of the current face, so they also fit custom faces.

// Erase an eye; 6px margin for gaze and breathing movement
static void clearEye(M5Canvas *spi, const paramface::EyeParams &e, uint16_t bg) {
  int hw = (int)(e.width / 2) + 6, hh = (int)(e.height / 2) + 6;
  spi->fillRect((int)e.x - hw, (int)e.y - hh, hw * 2, hh * 2, bg);
}

// Two slanted blush lines below each eye, in palette.secondary
static void drawBlush(M5Canvas *spi, const paramface::EyeParams &e, uint16_t col) {
  int top = (int)(e.y + e.height / 2) + 8;
  for (int i = -1; i <= 1; i += 2) {
    int bx = (int)e.x + i * 9;
    for (int t = -1; t <= 1; t++)  // 3px thick
      spi->drawLine(bx - 5 + t, top + 12, bx + 5 + t, top, col);
  }
}

static void drawEyerollEye(M5Canvas *spi, int cx, int cy, uint16_t col, uint16_t bg) {
  int w = 36, h = 18;
  int x = cx - w / 2, y = cy - h / 2;
  spi->drawRect(x, y, w, h, col);
  spi->drawRect(x + 1, y + 1, w - 2, h - 2, col);
  spi->fillRect(cx - 5, y + 2, 10, 6, col);  // pupil at the top
}

static void drawCustomExpr(M5Canvas *spi) {
  const paramface::FaceParams &fp = face.effective();
  uint16_t col = rgb565(fp.palette.primary);
  uint16_t bg = rgb565(fp.palette.background);
  if (g_customExpr == "shy") {  // the face stays, only add blush
    uint16_t blush = rgb565(fp.palette.secondary);
    drawBlush(spi, fp.eyeL, blush);
    drawBlush(spi, fp.eyeR, blush);
    return;
  }
  clearEye(spi, fp.eyeL, bg);
  clearEye(spi, fp.eyeR, bg);
  if (g_customExpr == "love") {
    drawHeartEye(spi, (int)fp.eyeL.x, (int)fp.eyeL.y, HEART_SCALE, col);
    drawHeartEye(spi, (int)fp.eyeR.x, (int)fp.eyeR.y, HEART_SCALE, col);
    if (loveCoversMouth(face.driven().mouthOpen)) {
      int mx = (int)fp.mouth.x, my = (int)fp.mouth.y;
      spi->fillRect(mx - 24, my - 12, 48, 24, bg);
      spi->fillArc(mx, my - 19, 23, 25, 60, 120, col);
    }
  } else if (g_customExpr == "eyeroll") {
    drawEyerollEye(spi, (int)fp.eyeL.x, (int)fp.eyeL.y, col, bg);
    drawEyerollEye(spi, (int)fp.eyeR.x, (int)fp.eyeR.y, col, bg);
  }
}

// ============ Face Loading / Render Task ============

static bool applyFaceJson(const char *json, const char *src) {
  xSemaphoreTake(faceMutex, portMAX_DELAY);
  bool ok = face.load(json);
  xSemaphoreGive(faceMutex);
  if (ok) {
    g_faceJson = json;
    Serial.printf("Face loaded from %s\n", src);
  } else {
    Serial.printf("Face load from %s failed: %s\n", src, face.lastError());
  }
  return ok;
}

static void loadBootFace() {
  flashFsOk = FFat.begin(true);  // true = format on first use
  if (flashFsOk) {
    File f = FFat.open("/face.json", FILE_READ);
    if (f) {
      String content = f.readString();
      f.close();
      if (content.length() && applyFaceJson(content.c_str(), "FFat")) return;
    }
  }
  applyFaceJson(DEFAULT_FACE, "built-in default");
}

static void faceRenderTask(void *) {
  uint32_t last = millis();
  for (;;) {
    uint32_t now = millis();
    float dt = (float)(now - last);
    last = now;
    xSemaphoreTake(faceMutex, portMAX_DELAY);
    face.tick(dt);
    face.render(&faceCanvas);
    if (g_customExpr.length() && face.expression() == paramface::Expression::Neutral) {
      drawCustomExpr(&faceCanvas);
    }
    if (g_subNLines > 0) {
      drawSubtitle(&faceCanvas, rgb565(face.effective().palette.primary));
    }
    xSemaphoreGive(faceMutex);
    faceCanvas.pushSprite(0, 0);
    vTaskDelay(pdMS_TO_TICKS(33));  // ~30fps
  }
}

// StackChan camera pins (GC0308)
#define CAM_PIN_SIOD  12
#define CAM_PIN_SIOC  11
#define CAM_PIN_XCLK  -1
#define CAM_PIN_VSYNC 46
#define CAM_PIN_HREF  38
#define CAM_PIN_PCLK  45
#define CAM_PIN_D0    39
#define CAM_PIN_D1    40
#define CAM_PIN_D2    41
#define CAM_PIN_D3    42
#define CAM_PIN_D4    15
#define CAM_PIN_D5    16
#define CAM_PIN_D6    48
#define CAM_PIN_D7    47

WebServer server(80);

// ============ State ============

String currentExprName = "neutral";
paramface::Expression baseExpr = paramface::Expression::Neutral;
unsigned long touchExprTime = 0;
bool touchExprActive = false;

unsigned long httpExprTime = 0;
bool httpExprActive = false;

// Double-tap detection
unsigned long lastValidTap = 0;
const unsigned long DOUBLE_TAP_WINDOW = 800;

// Shake detection (BMI270 accelerometer)
bool imuReady = false;
float prevAccelMag = 1.0f;
int shakeCount = 0;
unsigned long lastShakeCheck = 0;
unsigned long lastShakeReaction = 0;
const unsigned long SHAKE_COOLDOWN = 5000;
const float SHAKE_THRESHOLD = 0.8f;

// ============ Audio ============

static const int RECORD_SAMPLE_RATE = 16000;
static const int RECORD_CHANNELS = 1;
static const int RECORD_BITS = 16;
bool micActive = false;
bool speakerActive = false;
// Three rotating playback buffers (PSRAM, allocated once at boot); pcm_stream.h explains why three
static const size_t PCM_CHUNK_SAMPLES = 3200;  // 0.2s @16kHz
static int16_t* g_pcmBufs[3] = {nullptr, nullptr, nullptr};

// ============ Lip Sync ============
// While receiving, the player records the loudness of every 20ms into a ring buffer;
// updateLipSync() reads the slot that matches the playback position.
bool g_lipSyncActive = false;
static const size_t LIP_ENV_CAP = 4096;  // 82s; playback lags behind writing by less than 1s
uint8_t g_lipEnv[LIP_ENV_CAP];
size_t g_lipEnvCount = 0;       // slots written (monotonic, index modulo LIP_ENV_CAP)
unsigned long g_lipStart = 0;   // when slot 0 became audible (realigned after an underrun)
unsigned long g_lipLastUpdate = 0;
const float LIP_RMS_SCALE = 1800.0f;

void startMic() {
  if (speakerActive) {
    while (M5.Speaker.isPlaying()) { delay(1); }
    M5.Speaker.end();
    speakerActive = false;
  }
  if (!micActive) {
    M5.Mic.begin();
    micActive = true;
  }
}

void startSpeaker() {
  if (micActive) {
    while (M5.Mic.isRecording()) { delay(1); }
    M5.Mic.end();
    micActive = false;
  }
  if (!speakerActive) {
    M5.Speaker.begin();
    M5.Speaker.setVolume(255);
    M5.Speaker.setChannelVolume(0, 255);
    speakerActive = true;
  }
}

// ============ PCM Stream Player (shared by /play and /say) ============
// HTTP body -> HTTPClient::writeToStream (handles chunked / Content-Length / read-until-close)
// -> PcmSink.write -> PcmChunker -> pcmEmit -> speaker queue. The body is never held in memory
// as a whole, so length is unlimited; playback slows the download to real time, and sound
// starts as soon as the first 0.2s of audio is in.

struct PcmPlayCtx {
  unsigned long t0 = 0;      // when the handler was entered
  bool started = false;
  size_t queued = 0;         // samples queued so far
  uint32_t firstAudioMs = 0;
};

static bool pcmEmit(void* c, const int16_t* data, size_t n, uint32_t rate) {
  PcmPlayCtx* p = (PcmPlayCtx*)c;
  if (!p->started) startSpeaker();
  // The speaker queue has two slots (playing + queued). Waiting here is what keeps the
  // rotating buffers from being overwritten while they play.
  unsigned long w = millis();
  while (M5.Speaker.isPlaying(0) >= 2) {
    if (millis() - w > 3000) return false;  // the speaker stopped consuming
    updateLipSync();  // loop() does not run during playback
    delay(1);
  }
  // If the network fell behind, the queue ran dry: realign lip sync to this chunk
  bool gap = p->started && M5.Speaker.isPlaying(0) == 0;
  M5.Speaker.playRaw(data, n, rate, false, 1, 0, false);
  if (!p->started || gap) {
    g_lipStart = millis() - (unsigned long)((uint64_t)p->queued * 1000 / rate);
    g_lipLastUpdate = 0;
  }
  if (!p->started) {
    p->started = true;
    p->firstAudioMs = millis() - p->t0;
  }
  g_lipSyncActive = true;
  p->queued += n;
  return true;
}

class PcmSink : public Stream {
 public:
  PcmChunker ck;
  PcmPlayCtx play;
  const char* stall = nullptr;

  void begin(bool wav, uint32_t rate, int volPct, unsigned long t0) {
    for (int i = 0; i < 3; i++) ck.bufs[i] = g_pcmBufs[i];
    ck.chunkSamples = PCM_CHUNK_SAMPLES;
    ck.ctx = &play;
    ck.emit = pcmEmit;
    ck.env = g_lipEnv;
    ck.envCap = LIP_ENV_CAP;
    ck.envScale = LIP_RMS_SCALE;
    ck.begin(wav, rate, volPct * 256 / 100);
    play = PcmPlayCtx();
    play.t0 = t0;
    g_lipEnvCount = 0;
    _lastProgress = millis();
  }

  size_t write(const uint8_t* data, size_t n) override {
    updateLipSync();
    if (n == 0) {
      // HTTPClient also calls with 0 bytes on read timeouts: give up after 10s without progress
      if (millis() - _lastProgress > 10000) { stall = "stream stalled"; setWriteError(); }
      return 0;
    }
    _lastProgress = millis();
    if (!ck.feed(data, n)) { setWriteError(); return 0; }
    g_lipEnvCount = ck.envCount;
    return n;
  }
  size_t write(uint8_t b) override { return write(&b, 1); }
  int available() override { return 0; }
  int read() override { return -1; }
  int peek() override { return -1; }

 private:
  unsigned long _lastProgress = 0;
};

// Play the body of a 200 response. wav=false means raw PCM (16-bit mono LE at `rate`).
static PlayStats playHttpBody(HTTPClient& http, bool wav, uint32_t rate, int volPct, unsigned long t0) {
  PlayStats st;
  if (!g_pcmBufs[0]) { st.error = "no audio buffers"; return st; }
  PcmSink sink;
  sink.begin(wav, rate, volPct, t0);
  int r = http.writeToStream(&sink);
  sink.ck.finish();
  g_lipEnvCount = sink.ck.envCount;
  st.samples = sink.ck.totalSamples;
  st.rate = sink.ck.rate;
  st.error = sink.ck.error ? sink.ck.error : sink.stall;
  st.httpErr = r < 0 ? r : 0;
  st.firstAudioMs = sink.play.firstAudioMs;
  return st;
}

// No sound at all is an error (400); cut off midway is 200 with "warn"
static void sendPlayResult(const PlayStats& st, const String& extra) {
  if (st.samples == 0) {
    server.send(400, "application/json",
      String("{\"error\":\"") + (st.error ? st.error : "no audio in response") +
      "\",\"http_err\":" + String(st.httpErr) + "}");
    return;
  }
  String json = "{\"ok\":true,\"streamed\":true,\"bytes\":" + String(st.samples * 2) +
    ",\"rate\":" + String(st.rate) +
    ",\"secs\":" + String((float)st.samples / st.rate, 2) +
    ",\"first_audio_ms\":" + String(st.firstAudioMs) + extra;
  if (st.error) json += String(",\"warn\":\"") + st.error + "\"";
  else if (st.httpErr) json += ",\"warn\":\"stream ended early\",\"http_err\":" + String(st.httpErr);
  server.send(200, "application/json", json + "}");
}

void writeWavHeader(uint8_t* buf, uint32_t dataLen) {
  uint32_t fileSize = 36 + dataLen;
  buf[0]='R'; buf[1]='I'; buf[2]='F'; buf[3]='F';
  memcpy(buf+4, &fileSize, 4);
  buf[8]='W'; buf[9]='A'; buf[10]='V'; buf[11]='E';
  buf[12]='f'; buf[13]='m'; buf[14]='t'; buf[15]=' ';
  uint32_t fmtSize = 16;     memcpy(buf+16, &fmtSize, 4);
  uint16_t audioFmt = 1;     memcpy(buf+20, &audioFmt, 2);
  uint16_t channels = RECORD_CHANNELS; memcpy(buf+22, &channels, 2);
  uint32_t srate = RECORD_SAMPLE_RATE; memcpy(buf+24, &srate, 4);
  uint32_t byteRate = RECORD_SAMPLE_RATE * RECORD_CHANNELS * (RECORD_BITS/8);
  memcpy(buf+28, &byteRate, 4);
  uint16_t blockAlign = RECORD_CHANNELS * (RECORD_BITS/8);
  memcpy(buf+32, &blockAlign, 2);
  uint16_t bps = RECORD_BITS; memcpy(buf+34, &bps, 2);
  buf[36]='d'; buf[37]='a'; buf[38]='t'; buf[39]='a';
  memcpy(buf+40, &dataLen, 4);
}

// ============ Touch Callback ============

const int TOUCH_PORT = 7070;
const int VOICE_PORT = 7072;

void notifyCallback(const char* type, int port) {
  if (strlen(CALLBACK_HOST) == 0) return;  // no host configured: touch reactions stay local
  WiFiClient client;
  if (client.connect(CALLBACK_HOST, port)) {
    String body = String("{\"event\":\"touch\",\"type\":\"") + type + "\"}";
    client.println("POST /touch HTTP/1.1");
    client.printf("Host: %s\r\n", CALLBACK_HOST);
    client.println("Content-Type: application/json");
    client.printf("Content-Length: %d\r\n", body.length());
    client.println();
    client.print(body);
    client.stop();
  }
}

// ============ Camera ============

bool cameraReady = false;
String cameraError = "";

bool initCamera() {
  M5.In_I2C.release();

  camera_config_t config;
  config.pin_pwdn = -1;
  config.pin_reset = -1;
  config.pin_xclk = CAM_PIN_XCLK;
  config.pin_sccb_sda = CAM_PIN_SIOD;
  config.pin_sccb_scl = CAM_PIN_SIOC;
  config.pin_d7 = CAM_PIN_D7;
  config.pin_d6 = CAM_PIN_D6;
  config.pin_d5 = CAM_PIN_D5;
  config.pin_d4 = CAM_PIN_D4;
  config.pin_d3 = CAM_PIN_D3;
  config.pin_d2 = CAM_PIN_D2;
  config.pin_d1 = CAM_PIN_D1;
  config.pin_d0 = CAM_PIN_D0;
  config.pin_vsync = CAM_PIN_VSYNC;
  config.pin_href = CAM_PIN_HREF;
  config.pin_pclk = CAM_PIN_PCLK;
  config.xclk_freq_hz = 20000000;
  config.ledc_timer = LEDC_TIMER_0;
  config.ledc_channel = LEDC_CHANNEL_0;
  config.pixel_format = PIXFORMAT_RGB565;
  config.frame_size = FRAMESIZE_QVGA;
  config.jpeg_quality = 0;
  // fb_count=1 + GRAB_WHEN_EMPTY: capture on demand only.
  // With fb_count=2 + GRAB_LATEST the camera DMA streams 24/7 (30fps into
  // PSRAM even when idle), causing sporadic crashes/reboots under periodic
  // /camera polling (e.g. face tracking).
  config.fb_count = 1;
  config.fb_location = CAMERA_FB_IN_PSRAM;
  config.grab_mode = CAMERA_GRAB_WHEN_EMPTY;
  config.sccb_i2c_port = -1;

  esp_err_t err = esp_camera_init(&config);
  if (err != ESP_OK) {
    char buf[64];
    snprintf(buf, sizeof(buf), "esp_camera_init error: 0x%x (%s)", err, esp_err_to_name(err));
    cameraError = String(buf);
    return false;
  }
  cameraError = "none";
  return true;
}

// ============ HTTP Handlers ============

void handleRoot() {
  String html = "<html><head><title>StackChan API</title></head><body>";
  html += "<h1>StackChan HTTP API</h1>";
  html += "<h2>Face</h2>";
  html += "<a href='/face?expr=neutral'>Neutral</a> | ";
  html += "<a href='/face?expr=happy'>Happy</a> | ";
  html += "<a href='/face?expr=sad'>Sad</a> | ";
  html += "<a href='/face?expr=angry'>Angry</a> | ";
  html += "<a href='/face?expr=sleepy'>Sleepy</a> | ";
  html += "<a href='/face?expr=doubt'>Doubt</a> | ";
  html += "<a href='/face?expr=love'>Love</a> | ";
  html += "<a href='/face?expr=eyeroll'>Eyeroll</a> | ";
  html += "<a href='/face?expr=shy'>Shy</a>";
  html += "<h2>Servo</h2>";
  html += "<a href='/servo?yaw=0&pitch=450'>Center</a> | ";
  html += "<a href='/servo?yaw=600&pitch=450'>Look Left</a> | ";
  html += "<a href='/servo?yaw=-600&pitch=450'>Look Right</a>";
  html += "<h2>Camera</h2>";
  html += "<a href='/camera'>Capture</a>";
  html += "<h2>Voice</h2>";
  html += "<a href='/record?seconds=3'>Record 3s</a> | ";
  html += "<a href='/volume'>Volume</a>";
  html += "<p>/play?url=http://host/file.wav to play audio</p>";
  html += "<p>/say?text=hello to speak (needs TTS_URL in config.h)</p>";
  html += "<h2>Status</h2>";
  html += "<a href='/status'>Status</a>";
  html += "</body></html>";
  server.send(200, "text/html", html);
}

static const char* EXPR_ERROR =
  "{\"error\":\"unknown expression. options: neutral/happy/sad/angry/sleepy/doubt/love/eyeroll/shy\"}";

static bool parseExprName(const String &expr, paramface::Expression &e, String &custom) {
  using paramface::Expression;
  custom = "";
  if (expr == "neutral") e = Expression::Neutral;
  else if (expr == "happy") e = Expression::Happy;
  else if (expr == "sad") e = Expression::Sad;
  else if (expr == "angry") e = Expression::Angry;
  else if (expr == "sleepy") e = Expression::Sleepy;
  else if (expr == "doubt") e = Expression::Doubt;
  else if (expr == "love" || expr == "eyeroll" || expr == "shy") { e = Expression::Neutral; custom = expr; }
  else return false;
  return true;
}

// Set an expression. It reverts to neutral after 30 seconds unless hold is set.
// Returns false if unknown.
static bool setHttpExpr(const String &expr, bool hold = false) {
  paramface::Expression e;
  String custom;
  if (!parseExprName(expr, e, custom)) return false;
  xSemaphoreTake(faceMutex, portMAX_DELAY);
  face.setExpression(e);
  g_customExpr = custom;
  xSemaphoreGive(faceMutex);
  baseExpr = e;
  currentExprName = expr;
  touchExprActive = false;
  httpExprActive = (expr != "neutral" && !hold);
  httpExprTime = millis();
  return true;
}

// GET /face?expr=NAME sets an expression (&hold=1: no automatic return to neutral);
// GET /face returns the current face.json;
// POST /face replaces the face (?save=1 stores it in flash).
// CORS is open so that the web face editor can push over WiFi.
void handleFace() {
  server.sendHeader("Access-Control-Allow-Origin", "*");
  if (!server.hasArg("expr")) {
    server.send(200, "application/json", g_faceJson);
    return;
  }
  String expr = server.arg("expr");
  if (!setHttpExpr(expr, server.arg("hold") == "1")) {
    server.send(400, "application/json", EXPR_ERROR);
    return;
  }
  server.send(200, "application/json", "{\"ok\":true,\"expr\":\"" + expr + "\"}");
}

void handleFaceOptions() {  // CORS preflight
  server.sendHeader("Access-Control-Allow-Origin", "*");
  server.sendHeader("Access-Control-Allow-Methods", "GET, POST, OPTIONS");
  server.sendHeader("Access-Control-Allow-Headers", "Content-Type");
  server.send(204, "text/plain", "");
}

void handleFacePost() {
  server.sendHeader("Access-Control-Allow-Origin", "*");
  String body = server.arg("plain");
  if (!body.length()) {
    server.send(400, "application/json", "{\"error\":\"empty body, expect face.json\"}");
    return;
  }
  if (!applyFaceJson(body.c_str(), "http")) {
    server.send(400, "application/json",
      String("{\"error\":\"") + face.lastError() + "\"}");
    return;
  }
  bool saved = false;
  if (server.arg("save") == "1" && flashFsOk) {
    File f = FFat.open("/face.json", FILE_WRITE);
    if (f) {
      size_t n = f.print(body);
      f.close();
      saved = (n == (size_t)body.length());
    }
  }
  server.send(200, "application/json",
    String("{\"ok\":true,\"bytes\":") + body.length() +
    ",\"saved\":" + (saved ? "true" : "false") + "}");
}

void handleServo() {
  int yaw = server.hasArg("yaw") ? server.arg("yaw").toInt() : 0;
  int pitch = server.hasArg("pitch") ? server.arg("pitch").toInt() : 450;
  int speed = server.hasArg("speed") ? server.arg("speed").toInt() : 500;
  yaw = constrain(yaw, -1280, 1280);
  pitch = constrain(pitch, 0, 900);
  speed = constrain(speed, 0, 1000);
  M5StackChan.Motion.move(yaw, pitch, speed);
  server.send(200, "application/json",
    "{\"ok\":true,\"yaw\":" + String(yaw) +
    ",\"pitch\":" + String(pitch) +
    ",\"speed\":" + String(speed) + "}");
}

void handleCamera() {
  if (!cameraReady) {
    server.send(503, "application/json", "{\"error\":\"camera not ready\"}");
    return;
  }
  camera_fb_t* old = esp_camera_fb_get();
  if (old) esp_camera_fb_return(old);
  delay(150);  // let the sensor capture a fresh frame after the flush
  camera_fb_t* fb = esp_camera_fb_get();
  if (!fb) {
    server.send(500, "application/json", "{\"error\":\"capture failed\"}");
    return;
  }
  uint8_t* jpg_buf = NULL;
  size_t jpg_len = 0;
  bool converted = frame2jpg(fb, 80, &jpg_buf, &jpg_len);
  esp_camera_fb_return(fb);
  if (!converted || !jpg_buf) {
    server.send(500, "application/json", "{\"error\":\"jpeg conversion failed\"}");
    return;
  }
  server.sendHeader("Content-Disposition", "inline; filename=capture.jpg");
  server.send_P(200, "image/jpeg", (const char*)jpg_buf, jpg_len);
  free(jpg_buf);
}

void handleStatus() {
  float voltage = M5StackChan.getBatteryVoltage();
  float current = M5StackChan.getBatteryCurrent();
  auto angles = M5StackChan.Motion.getCurrentAngles();
  String json = "{";
  json += "\"battery_v\":" + String(voltage, 2);
  json += ",\"battery_ma\":" + String(current, 2);
  json += ",\"yaw\":" + String(angles.x);
  json += ",\"pitch\":" + String(angles.y);
  json += ",\"camera\":" + String(cameraReady ? "true" : "false");
  json += ",\"camera_err\":\"" + cameraError + "\"";
  json += ",\"expr\":\"" + currentExprName + "\"";
  json += ",\"uptime_s\":" + String(millis() / 1000);
  json += ",\"ip\":\"" + WiFi.localIP().toString() + "\"";
  json += ",\"rssi\":" + String(WiFi.RSSI());
  json += "}";
  server.send(200, "application/json", json);
}

void handleHome() {
  M5StackChan.Motion.goHome();
  server.send(200, "application/json", "{\"ok\":true}");
}

void handleTouch() {
  auto intensities = M5StackChan.TouchSensor.getIntensities();
  String json = "{";
  json += "\"front\":" + String(intensities[0]);
  json += ",\"middle\":" + String(intensities[1]);
  json += ",\"back\":" + String(intensities[2]);
  json += ",\"pressed\":" + String(M5StackChan.TouchSensor.isPressed() ? "true" : "false");
  json += "}";
  server.send(200, "application/json", json);
}

// ============ Audio Handlers ============

static const uint32_t MAX_RECORD_SAMPLES = RECORD_SAMPLE_RATE * 15;
static const uint32_t MAX_RECORD_BYTES = MAX_RECORD_SAMPLES * sizeof(int16_t);
static const uint32_t MAX_WAV_BYTES = 44 + MAX_RECORD_BYTES;
static int16_t* audioBuffer = NULL;
static uint8_t* wavBuffer = NULL;

void initAudioBuffers() {
  audioBuffer = (int16_t*)heap_caps_malloc(MAX_RECORD_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  wavBuffer = (uint8_t*)heap_caps_malloc(MAX_WAV_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  for (int i = 0; i < 3; i++) {
    g_pcmBufs[i] = (int16_t*)heap_caps_malloc(PCM_CHUNK_SAMPLES * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  }
  if (!g_pcmBufs[1] || !g_pcmBufs[2]) g_pcmBufs[0] = nullptr;  // all three or none; the player checks [0]
  Serial.printf("Audio buffers: audio=%p wav=%p pcm=%p\n", audioBuffer, wavBuffer, g_pcmBufs[0]);
}

unsigned long lastRecordEnd = 0;
const unsigned long RECORD_COOLDOWN = 500;

float chunkRMS(int16_t* buf, int len) {
  int64_t sum = 0;
  for (int i = 0; i < len; i++) sum += (int64_t)buf[i] * buf[i];
  return sqrt((float)sum / len);
}

void handleRecord() {
  if (millis() - lastRecordEnd < RECORD_COOLDOWN) {
    server.send(429, "application/json", "{\"error\":\"cooldown\"}");
    return;
  }
  if (!audioBuffer || !wavBuffer) {
    server.send(500, "application/json", "{\"error\":\"audio buffers not initialized\"}");
    return;
  }

  int seconds = server.hasArg("seconds") ? server.arg("seconds").toInt() : 3;
  seconds = constrain(seconds, 1, 15);
  bool useVad = server.hasArg("vad") && server.arg("vad") == "1";
  bool showLed = !server.hasArg("led") || server.arg("led") != "0";

  uint32_t maxSamples = RECORD_SAMPLE_RATE * seconds;

  if (showLed) M5StackChan.showRgbColor(0, 60, 0);
  startMic();
  delay(100);

  const int chunkSize = 1600;
  uint32_t recorded = 0;
  int silenceChunks = 0;
  bool speechDetected = false;
  const int SILENCE_THRESHOLD = 150;
  const int SPEECH_THRESHOLD = 200;
  const int SILENCE_NEEDED = 30;

  while (recorded < maxSamples) {
    int n = min((uint32_t)chunkSize, maxSamples - recorded);
    M5.Mic.record(audioBuffer + recorded, n, RECORD_SAMPLE_RATE);
    recorded += n;

    if (useVad) {
      float rms = chunkRMS(audioBuffer + recorded - n, n);
      if (!speechDetected) {
        if (rms > SPEECH_THRESHOLD) speechDetected = true;
      } else {
        if (rms < SILENCE_THRESHOLD) {
          silenceChunks++;
          if (silenceChunks >= SILENCE_NEEDED) break;
        } else {
          silenceChunks = 0;
        }
      }
    }
  }

  M5.Mic.end();
  micActive = false;
  if (showLed) M5StackChan.showRgbColor(0, 0, 0);

  uint32_t dataLen = recorded * sizeof(int16_t);
  uint32_t wavLen = 44 + dataLen;
  writeWavHeader(wavBuffer, dataLen);
  memcpy(wavBuffer + 44, audioBuffer, dataLen);

  server.sendHeader("Content-Disposition", "inline; filename=recording.wav");
  server.send_P(200, "audio/wav", (const char*)wavBuffer, wavLen);
  lastRecordEnd = millis();
}

// GET /play?url=http://host/audio[&fmt=pcm][&rate=16000][&vol=0-100]
// The body is a WAV (16-bit mono, rate from its header) or, with fmt=pcm, raw PCM at `rate`.
// Replies once everything was fed to the speaker (about the length of the audio); the delay
// until sound starts is first_audio_ms in the reply.
void handlePlay() {
  unsigned long t0 = millis();
  if (!server.hasArg("url")) {
    server.send(400, "application/json", "{\"error\":\"url parameter required. Usage: /play?url=http://host/file.wav\"}");
    return;
  }

  String url = server.arg("url");

  HTTPClient http;
  http.begin(url);
  http.setTimeout(10000);
  int httpCode = http.GET();
  if (httpCode != 200) {
    http.end();
    server.send(502, "application/json",
      "{\"error\":\"fetch failed\",\"url\":\"" + url + "\",\"code\":" + String(httpCode) + "}");
    return;
  }

  bool pcm = server.arg("fmt") == "pcm";
  uint32_t rate = server.hasArg("rate") ? (uint32_t)server.arg("rate").toInt() : 16000;
  int vol = server.hasArg("vol") ? constrain((int)server.arg("vol").toInt(), 0, 100) : 100;
  PlayStats st = playHttpBody(http, !pcm, rate, vol, t0);
  http.end();
  sendPlayResult(st, "");
}

// GET /say?text=...[&expr=happy][&vol=0-100]
// Fetches speech straight from the TTS service configured in config.h (TTS_URL, TTS_HEADER_*,
// TTS_BODY). It must accept a JSON POST and return raw 16kHz mono int16 LE PCM.
// HTTPS certificates are not verified. Expression and subtitle appear once audio arrives.
void handleSay() {
  unsigned long t0 = millis();
  String text = server.arg("text");
  if (text.length() == 0) {
    server.send(400, "application/json", "{\"error\":\"text parameter required. Usage: /say?text=hello\"}");
    return;
  }
  String url = TTS_URL;
  if (url.length() == 0) {
    server.send(502, "application/json", "{\"error\":\"tts not configured (set TTS_URL in config.h)\"}");
    return;
  }
  paramface::Expression exprEnum;
  String exprCustom;
  if (server.hasArg("expr") && !parseExprName(server.arg("expr"), exprEnum, exprCustom)) {
    server.send(400, "application/json", EXPR_ERROR);
    return;
  }

  String body = TTS_BODY;
  body.replace("{{text}}", jsonEscape(text));

  NetworkClientSecure tls;
  NetworkClient tcp;
  HTTPClient http;
  bool begun;
  if (url.startsWith("https://")) {
    tls.setInsecure();
    begun = http.begin(tls, url);
  } else {
    begun = http.begin(tcp, url);
  }
  if (!begun) {
    server.send(502, "application/json", "{\"error\":\"bad TTS_URL\"}");
    return;
  }
  http.setConnectTimeout(8000);
  http.setTimeout(15000);
  const char* wanted[] = {"Content-Type"};
  http.collectHeaders(wanted, 1);
  http.addHeader("Content-Type", "application/json");
  if (strlen(TTS_HEADER_NAME) && strlen(TTS_HEADER_VALUE)) http.addHeader(TTS_HEADER_NAME, TTS_HEADER_VALUE);

  int code = http.POST(body);
  unsigned long ttfb = millis() - t0;
  String ctype = http.header("Content-Type");
  ctype.toLowerCase();
  // Refuse anything but raw PCM: an mp3 played as PCM is loud noise
  bool isPcm = ctype.length() == 0 || ctype.startsWith("audio/pcm") || ctype.startsWith("audio/l16") ||
               ctype.startsWith("audio/raw") || ctype.startsWith("application/octet-stream");
  if (code != 200 || !isPcm) {
    String detail = code <= 0 ? HTTPClient::errorToString(code)
                  : code != 200 ? http.getString().substring(0, 200)
                  : "expected raw PCM, got " + ctype;
    http.end();
    server.send(502, "application/json",
      "{\"error\":\"tts request failed\",\"code\":" + String(code) +
      ",\"ttfb_ms\":" + String(ttfb) + ",\"detail\":\"" + jsonEscape(detail) + "\"}");
    return;
  }

  if (server.hasArg("expr")) setHttpExpr(server.arg("expr"));
  showSubtitle(stripAudioTags(text), 0);

  int vol = server.hasArg("vol") ? constrain((int)server.arg("vol").toInt(), 0, 100) : SAY_VOLUME;
  PlayStats st = playHttpBody(http, false, 16000, vol, t0);
  http.end();

  // Let the last queued chunks finish before clearing the subtitle
  unsigned long w = millis();
  while (M5.Speaker.isPlaying() && millis() - w < 2000) { updateLipSync(); delay(5); }
  showSubtitle("", 0);
  sendPlayResult(st, ",\"ttfb_ms\":" + String(ttfb));
}

// Stream mic PCM to a host via TCP (for real-time STT): to CALLBACK_HOST if configured,
// otherwise to whoever sent this request
void handleStream() {
  int port = server.hasArg("port") ? server.arg("port").toInt() : 7073;
  String host = CALLBACK_HOST;
  if (host.length() == 0) host = server.client().remoteIP().toString();
  WiFiClient client;
  if (!client.connect(host.c_str(), port)) {
    server.send(502, "application/json", "{\"error\":\"stream connect failed\"}");
    return;
  }
  client.setNoDelay(true);

  bool showLed = !server.hasArg("led") || server.arg("led") != "0";
  if (showLed) M5StackChan.showRgbColor(0, 60, 0);
  startMic();
  delay(100);

  static int16_t chunk[1600];
  size_t sentBytes = 0;
  unsigned long t0 = millis();

  while (client.connected() && millis() - t0 < 120000) {
    M5.Mic.record(chunk, 1600, RECORD_SAMPLE_RATE);
    size_t off = 0;
    bool dead = false;
    while (off < sizeof(chunk)) {
      size_t n = client.write(((const uint8_t*)chunk) + off, sizeof(chunk) - off);
      if (n == 0) { dead = true; break; }
      off += n;
    }
    sentBytes += off;
    if (dead) break;
  }
  client.stop();
  M5.Mic.end();
  micActive = false;
  if (showLed) M5StackChan.showRgbColor(0, 0, 0);

  server.send(200, "application/json",
    "{\"ok\":true,\"bytes\":" + String(sentBytes) +
    ",\"secs\":" + String(sentBytes / 32000.0, 1) + "}");
}

void handleSpeech() {
  String text = server.arg("text");
  showSubtitle(text, server.hasArg("dur") ? (unsigned long)server.arg("dur").toInt() : 0);
  server.send(200, "application/json",
    "{\"ok\":true,\"text\":\"" + jsonEscape(text) + "\"}");
}

void handleVolume() {
  const int sampleCount = 1600;
  int16_t* buf = (int16_t*)malloc(sampleCount * sizeof(int16_t));
  if (!buf) {
    server.send(500, "application/json", "{\"error\":\"malloc failed\"}");
    return;
  }

  startMic();
  M5.Mic.record(buf, sampleCount, RECORD_SAMPLE_RATE);

  int64_t sumSq = 0;
  int16_t peak = 0;
  for (int i = 0; i < sampleCount; i++) {
    int16_t s = buf[i];
    sumSq += (int64_t)s * s;
    if (abs(s) > peak) peak = abs(s);
  }
  free(buf);

  float rms = sqrt((float)sumSq / sampleCount);

  server.send(200, "application/json",
    "{\"rms\":" + String(rms, 1) +
    ",\"peak\":" + String(peak) +
    ",\"threshold_suggestion\":" + String((int)(rms * 2)) + "}");
}

// ============ Lip Sync Update ============
// Called from loop() and from the player, which blocks loop() while it runs

void updateLipSync() {
  if (!g_lipSyncActive) return;
  if (!M5.Speaker.isPlaying()) {
    g_lipSyncActive = false;
    face.setMouthOpenOverride(false);
    return;
  }
  if (millis() - g_lipLastUpdate < 40) return;
  g_lipLastUpdate = millis();
  size_t idx = (millis() - g_lipStart) / 20;
  if (idx < g_lipEnvCount) {
    face.setMouthOpenOverride(true, g_lipEnv[idx % LIP_ENV_CAP] / 255.0f);
  }
}

// ============ Setup & Loop ============

void setup() {
  Serial.begin(115200);
  M5StackChan.begin();

  M5StackChan.Display().setTextSize(2);
  M5StackChan.Display().setTextColor(TFT_WHITE, TFT_BLACK);
  M5StackChan.Display().clear();
  M5StackChan.Display().setCursor(10, 10);
  M5StackChan.Display().println("Starting up...");

  // WiFi with static IP
  IPAddress staticIP(STATIC_IP);
  IPAddress gateway(GATEWAY_IP);
  IPAddress subnet(SUBNET_MASK);
  IPAddress dnsIP(DNS_IP);
  WiFi.config(staticIP, gateway, subnet, dnsIP);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  WiFi.setSleep(false);
  M5StackChan.Display().print("WiFi");
  int attempts = 0;
  while (WiFi.status() != WL_CONNECTED && attempts < 30) {
    delay(500);
    M5StackChan.Display().print(".");
    attempts++;
  }
  if (WiFi.status() == WL_CONNECTED) {
    M5StackChan.Display().println(" OK");
    M5StackChan.Display().print("IP: ");
    M5StackChan.Display().println(WiFi.localIP().toString());
  } else {
    M5StackChan.Display().println(" FAIL");
  }

  if (MDNS.begin(MDNS_NAME)) {
    MDNS.addService("http", "tcp", 80);
  }

  faceMutex = xSemaphoreCreateMutex();
  initAudioBuffers();
  M5StackChan.Display().println(audioBuffer ? "Audio OK" : "Audio FAIL");

  M5StackChan.Display().print("Camera...");
  cameraReady = initCamera();
  M5StackChan.Display().println(cameraReady ? " OK" : " FAIL");

  imuReady = M5.Imu.isEnabled();
  M5StackChan.Display().println(imuReady ? "IMU OK" : "IMU N/A");

  server.on("/", handleRoot);
  server.on("/face", HTTP_GET, handleFace);
  server.on("/face", HTTP_POST, handleFacePost);
  server.on("/face", HTTP_OPTIONS, handleFaceOptions);
  server.on("/servo", handleServo);
  server.on("/camera", handleCamera);
  server.on("/status", handleStatus);
  server.on("/home", handleHome);
  server.on("/touch", handleTouch);
  server.on("/record", handleRecord);
  server.on("/stream", handleStream);
  server.on("/play", handlePlay);
  server.on("/say", handleSay);
  server.on("/volume", handleVolume);
  server.on("/speech", handleSpeech);
  server.begin();

  M5StackChan.Display().println("Server started!");
  delay(1500);

  faceCanvas.setColorDepth(16);
  faceCanvas.createSprite(M5.Display.width(), M5.Display.height());
  loadBootFace();
  xTaskCreatePinnedToCore(faceRenderTask, "face", 8192, nullptr, 1, nullptr, 1);

  M5StackChan.Motion.goHome(300);
}

void loop() {
  M5StackChan.update();
  server.handleClient();

  // WiFi auto-reconnect
  static unsigned long lastWifiCheck = 0;
  if (millis() - lastWifiCheck > 30000) {
    lastWifiCheck = millis();
    if (WiFi.status() != WL_CONNECTED) {
      WiFi.disconnect();
      WiFi.reconnect();
    }
  }

  if (millis() < 5000) { delay(10); return; }

  // Shake detection
  if (imuReady && millis() - lastShakeCheck > 50) {
    lastShakeCheck = millis();
    float ax = 0, ay = 0, az = 0;
    M5.Imu.getAccelData(&ax, &ay, &az);
    float mag = sqrtf(ax*ax + ay*ay + az*az);
    float delta = fabsf(mag - prevAccelMag);
    prevAccelMag = mag;

    if (delta > SHAKE_THRESHOLD) {
      shakeCount++;
    } else if (shakeCount > 0) {
      shakeCount--;
    }

    if (shakeCount >= 3 && millis() - lastShakeReaction > SHAKE_COOLDOWN) {
      lastShakeReaction = millis();
      shakeCount = 0;
      face.setExpression(paramface::Expression::Doubt);
      touchExprActive = true;
      touchExprTime = millis();
      M5StackChan.showRgbColor(255, 255, 0);
      M5StackChan.Motion.move(400, 450, 500);
      delay(200);
      M5StackChan.showRgbColor(0, 255, 255);
      M5StackChan.Motion.move(-400, 450, 500);
      delay(200);
      M5StackChan.showRgbColor(255, 0, 255);
      M5StackChan.Motion.move(200, 450, 500);
      delay(200);
      M5StackChan.showRgbColor(0, 0, 0);
      M5StackChan.Motion.goHome(300);
      notifyCallback("shake", TOUCH_PORT);
    }
  }

  // Touch reactions
  bool swiped = false;
  if (M5StackChan.TouchSensor.wasSwipedForward()) {
    swiped = true;
    face.setExpression(paramface::Expression::Happy);
    touchExprActive = true;
    touchExprTime = millis();
    M5StackChan.showRgbColor(255, 50, 50);
    M5StackChan.Motion.movePitch(600, 400);
    delay(300);
    M5StackChan.Motion.movePitch(300, 400);
    delay(300);
    M5StackChan.showRgbColor(0, 0, 0);
    notifyCallback("pet", TOUCH_PORT);
  }
  if (M5StackChan.TouchSensor.wasSwipedBackward()) {
    swiped = true;
    face.setExpression(paramface::Expression::Doubt);
    touchExprActive = true;
    touchExprTime = millis();
    notifyCallback("pet_reverse", TOUCH_PORT);
  }
  if (!swiped && M5StackChan.TouchSensor.wasPressed()) {
    int hits = 0;
    for (int i = 0; i < 5; i++) {
      delay(8);
      M5StackChan.update();
      if (M5StackChan.TouchSensor.isPressed()) hits++;
    }
    if (hits >= 3) {
      unsigned long now = millis();
      if (lastValidTap > 0 && (now - lastValidTap) < DOUBLE_TAP_WINDOW) {
        lastValidTap = 0;
        face.setExpression(paramface::Expression::Happy);
        touchExprActive = true;
        touchExprTime = millis();
        M5StackChan.showRgbColor(255, 100, 100);
        delay(50);
        M5StackChan.showRgbColor(0, 0, 0);
        notifyCallback("tap", TOUCH_PORT);
      } else {
        lastValidTap = now;
        M5StackChan.showRgbColor(50, 50, 100);
        delay(50);
        M5StackChan.showRgbColor(0, 0, 0);
      }
    }
  }

  // Screen touch
  static bool screenWasTouched = false;
  M5.update();
  auto t = M5.Touch.getDetail();
  if (t.wasPressed() && !screenWasTouched) {
    screenWasTouched = true;
    face.setExpression(paramface::Expression::Happy);
    touchExprActive = true;
    touchExprTime = millis();
    notifyCallback("screen_tap", VOICE_PORT);
  }
  if (t.wasReleased()) {
    screenWasTouched = false;
  }

  updateLipSync();

  // Reset touch expression after 3 seconds
  if (touchExprActive && (millis() - touchExprTime > 3000)) {
    touchExprActive = false;
    face.setExpression(baseExpr);
  }

  // Reset HTTP expression after 30 seconds
  if (httpExprActive && (millis() - httpExprTime > 30000)) {
    httpExprActive = false;
    baseExpr = paramface::Expression::Neutral;
    currentExprName = "neutral";
    xSemaphoreTake(faceMutex, portMAX_DELAY);
    g_customExpr = "";
    face.setExpression(paramface::Expression::Neutral);
    xSemaphoreGive(faceMutex);
  }

  delay(10);
}
