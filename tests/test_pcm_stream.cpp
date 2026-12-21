// Host-side tests for firmware/pcm_stream.h (plain C++, no Arduino).
// Compiled and run by test_firmware_host.py; failure = non-zero exit and one line on stderr.
#include "../firmware/pcm_stream.h"

#include <cstdio>
#include <cstdlib>
#include <vector>

#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) {                                                           \
      fprintf(stderr, "FAIL %s:%d  %s\n", __func__, __LINE__, #cond);        \
      exit(1);                                                               \
    }                                                                        \
  } while (0)

static const size_t CHUNK = 64;

struct Rig {
  int16_t storage[3][CHUNK];
  uint8_t env[32];
  std::vector<int16_t> out;
  std::vector<const int16_t*> ptrs;
  std::vector<size_t> sizes;
  uint32_t lastRate = 0;
  int failAfter = -1;  // emit() returns false from the Nth call on
  PcmChunker ck;

  static bool emit(void* c, const int16_t* d, size_t n, uint32_t rate) {
    Rig* r = (Rig*)c;
    if (r->failAfter >= 0 && (int)r->ptrs.size() >= r->failAfter) return false;
    r->out.insert(r->out.end(), d, d + n);
    r->ptrs.push_back(d);
    r->sizes.push_back(n);
    r->lastRate = rate;
    return true;
  }

  void begin(bool wav, uint32_t rate = 16000, int volQ8 = 256) {
    for (int i = 0; i < 3; i++) ck.bufs[i] = storage[i];
    ck.chunkSamples = CHUNK;
    ck.env = env;
    ck.envCap = sizeof(env);
    ck.envScale = 1000.0f;
    ck.ctx = this;
    ck.emit = emit;
    ck.begin(wav, rate, volQ8);
  }
};

static std::vector<uint8_t> toBytes(const std::vector<int16_t>& s) {
  std::vector<uint8_t> b(s.size() * 2);
  memcpy(b.data(), s.data(), b.size());
  return b;
}

static std::vector<int16_t> ramp(size_t n) {
  std::vector<int16_t> s(n);
  for (size_t i = 0; i < n; i++) s[i] = (int16_t)((i * 37) % 20000 - 10000);
  return s;
}

static void put32(std::vector<uint8_t>& b, uint32_t v) {
  for (int i = 0; i < 4; i++) b.push_back((v >> (8 * i)) & 0xFF);
}
static void put16(std::vector<uint8_t>& b, uint16_t v) {
  b.push_back(v & 0xFF);
  b.push_back(v >> 8);
}
static void putTag(std::vector<uint8_t>& b, const char* t) {
  for (int i = 0; i < 4; i++) b.push_back((uint8_t)t[i]);
}

// Includes an odd-sized junk chunk (afconvert writes FLLR, other tools write LIST)
static std::vector<uint8_t> makeWav(const std::vector<int16_t>& s, uint32_t rate,
                                    uint16_t channels = 1, uint16_t bits = 16,
                                    uint32_t dataSizeField = 0xDEADBEEF) {
  std::vector<uint8_t> b;
  putTag(b, "RIFF"); put32(b, 0); putTag(b, "WAVE");
  putTag(b, "fmt "); put32(b, 18);  // 18-byte fmt (with cbSize): the parser must only use the first 16
  put16(b, 1); put16(b, channels); put32(b, rate);
  put32(b, rate * channels * bits / 8); put16(b, channels * bits / 8); put16(b, bits);
  put16(b, 0);
  putTag(b, "LIST"); put32(b, 5);
  for (int i = 0; i < 5; i++) b.push_back('x');
  b.push_back(0);  // padding byte of the odd chunk
  putTag(b, "data");
  put32(b, dataSizeField == 0xDEADBEEF ? (uint32_t)(s.size() * 2) : dataSizeField);
  auto pcm = toBytes(s);
  b.insert(b.end(), pcm.begin(), pcm.end());
  return b;
}

static void feedInPieces(Rig& r, const std::vector<uint8_t>& b, const std::vector<size_t>& pieces) {
  size_t off = 0, k = 0;
  while (off < b.size()) {
    size_t n = pieces[k++ % pieces.size()];
    if (n > b.size() - off) n = b.size() - off;
    CHECK(r.ck.feed(b.data() + off, n));
    off += n;
  }
}

static void raw_pcm_survives_odd_sized_pieces() {
  Rig r; r.begin(false);
  auto src = ramp(1000);
  feedInPieces(r, toBytes(src), {1, 3, 7, 129, 2});
  CHECK(r.ck.finish());
  CHECK(r.out == src);
  CHECK(r.ck.totalSamples == 1000);
  CHECK(r.lastRate == 16000);
  for (size_t i = 0; i + 1 < r.sizes.size(); i++) CHECK(r.sizes[i] == CHUNK);
  CHECK(r.sizes.back() == 1000 % CHUNK);
  CHECK(r.ck.error == nullptr);
}

static void trailing_odd_byte_is_dropped() {
  Rig r; r.begin(false);
  auto b = toBytes(ramp(10));
  b.push_back(0x7F);
  CHECK(r.ck.feed(b.data(), b.size()));
  CHECK(r.ck.finish());
  CHECK(r.out == ramp(10));
}

static void volume_scales_samples() {
  Rig r; r.begin(false, 16000, 77);  // about 0.3
  std::vector<int16_t> src = {10000, -10000, 0, 32767, -32768};
  auto b = toBytes(src);
  CHECK(r.ck.feed(b.data(), b.size()));
  CHECK(r.ck.finish());
  CHECK(r.out.size() == src.size());
  for (size_t i = 0; i < src.size(); i++) CHECK(r.out[i] == (int16_t)((src[i] * 77) / 256));
}

// playRaw keeps pointers: a new chunk must not reuse the playing or the queued buffer
static void emitted_buffer_is_never_one_of_the_previous_two() {
  Rig r; r.begin(false);
  auto b = toBytes(ramp(CHUNK * 10));
  CHECK(r.ck.feed(b.data(), b.size()));
  CHECK(r.ptrs.size() == 10);
  for (size_t i = 1; i < r.ptrs.size(); i++) {
    CHECK(r.ptrs[i] != r.ptrs[i - 1]);
    if (i >= 2) CHECK(r.ptrs[i] != r.ptrs[i - 2]);
  }
}

static void wav_header_parsed_byte_by_byte() {
  Rig r; r.begin(true);
  auto src = ramp(300);
  auto wav = makeWav(src, 24000);
  for (int i = 0; i < 9; i++) wav.push_back(0xEE);  // bytes after the data chunk are not audio
  feedInPieces(r, wav, {1});
  CHECK(r.ck.finish());
  CHECK(r.out == src);
  CHECK(r.lastRate == 24000);
  CHECK(r.ck.rate == 24000);
}

static void wav_with_unknown_data_size_streams_until_end() {
  for (uint32_t field : {0u, 0xFFFFFFFFu}) {
    Rig r; r.begin(true);
    auto src = ramp(200);
    feedInPieces(r, makeWav(src, 16000, 1, 16, field), {50});
    CHECK(r.ck.finish());
    CHECK(r.out == src);
  }
}

static void non_wav_is_rejected_without_playing() {
  Rig r; r.begin(true);
  const char* html = "<html><body>502 Bad Gateway</body></html>";
  CHECK(!r.ck.feed((const uint8_t*)html, strlen(html)));
  CHECK(r.ck.error != nullptr);
  CHECK(!r.ck.feed((const uint8_t*)html, 4));  // stays refused after an error
  CHECK(!r.ck.finish());
  CHECK(r.out.empty());
}

static void truncated_wav_header_is_an_error() {
  Rig r; r.begin(true);
  auto wav = makeWav(ramp(10), 16000);
  CHECK(r.ck.feed(wav.data(), 30));  // cut off inside the header
  CHECK(!r.ck.finish());
  CHECK(r.ck.error != nullptr);
  CHECK(r.out.empty());
}

static void non_mono16_wav_is_rejected() {
  {
    Rig r; r.begin(true);
    auto wav = makeWav(ramp(10), 16000, 2, 16);
    CHECK(!r.ck.feed(wav.data(), wav.size()));
    CHECK(r.out.empty());
  }
  {
    Rig r; r.begin(true);
    auto wav = makeWav(ramp(10), 16000, 1, 8);
    CHECK(!r.ck.feed(wav.data(), wav.size()));
    CHECK(r.out.empty());
  }
}

static void emit_failure_aborts() {
  Rig r; r.failAfter = 2; r.begin(false);
  auto b = toBytes(ramp(CHUNK * 5));
  CHECK(!r.ck.feed(b.data(), b.size()));
  CHECK(r.ck.error != nullptr);
  CHECK(r.ptrs.size() == 2);
}

// Lip-sync envelope: one slot per 20ms, measured on the played volume
static void envelope_tracks_loudness_per_20ms() {
  Rig r; r.begin(false, 1600);  // 20ms = 32 samples
  std::vector<int16_t> src;
  for (int i = 0; i < 64; i++) src.push_back(0);                       // 2 silent slots
  for (int i = 0; i < 64; i++) src.push_back(i % 2 ? 500 : -500);      // 2 half-loud slots
  for (int i = 0; i < 64; i++) src.push_back(i % 2 ? 5000 : -5000);    // 2 clipped slots
  auto b = toBytes(src);
  CHECK(r.ck.feed(b.data(), b.size()));
  CHECK(r.ck.finish());
  CHECK(r.ck.envCount == 6);
  CHECK(r.env[0] == 0 && r.env[1] == 0);
  CHECK(r.env[2] > 110 && r.env[2] < 140 && r.env[3] == r.env[2]);     // 500/1000*255
  CHECK(r.env[4] == 255 && r.env[5] == 255);
}

static void envelope_ring_wraps() {
  Rig r; r.begin(false, 1600);
  auto b = toBytes(ramp(32 * 40));  // 40 slots > envCap (32)
  CHECK(r.ck.feed(b.data(), b.size()));
  CHECK(r.ck.envCount == 40);
}

int main() {
  raw_pcm_survives_odd_sized_pieces();
  trailing_odd_byte_is_dropped();
  volume_scales_samples();
  emitted_buffer_is_never_one_of_the_previous_two();
  wav_header_parsed_byte_by_byte();
  wav_with_unknown_data_size_streams_until_end();
  non_wav_is_rejected_without_playing();
  truncated_wav_header_is_an_error();
  non_mono16_wav_is_rejected();
  emit_failure_aborts();
  envelope_tracks_loudness_per_20ms();
  envelope_ring_wraps();
  printf("ok\n");
  return 0;
}
