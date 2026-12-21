// PCM byte stream of unknown length -> fixed-size chunks. Player core shared by /play and /say.
// Plain C++, no Arduino: unit-tested on the host by ../tests/test_pcm_stream.cpp.
//
// Bytes come in cut anywhere (HTTP chunks / TLS records are not sample-aligned) and go out as
// whole int16 mono chunks. Three buffers rotate because M5.Speaker.playRaw keeps a pointer
// instead of copying: at most two chunks are in use ("playing" + "queued"), the third is free
// to write. That only holds if emit() waits for a queue slot before returning.
#pragma once
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

struct PcmChunker {
  // ---- Set by the caller before begin() ----
  int16_t* bufs[3] = {nullptr, nullptr, nullptr};
  size_t chunkSamples = 0;
  void* ctx = nullptr;
  // A chunk is ready. Return false to abort (e.g. the playback queue is stuck)
  bool (*emit)(void* ctx, const int16_t* data, size_t samples, uint32_t rate) = nullptr;
  // Lip-sync envelope: one slot per 20ms, RMS of the played volume / envScale (0-255), ring buffer
  uint8_t* env = nullptr;
  size_t envCap = 0;
  float envScale = 1.0f;

  // ---- Results ----
  uint32_t rate = 16000;      // in WAV mode, taken from the fmt chunk
  const char* error = nullptr; // non-null = failed; every later feed() is refused
  size_t totalSamples = 0;    // samples handed to emit()
  size_t envCount = 0;        // envelope slots written (monotonic; index modulo envCap)

  void begin(bool wav, uint32_t pcmRate, int volQ8) {
    _state = wav ? ST_RIFF : ST_PCM;
    _need = wav ? 12 : 0;
    _have = 0;
    _skip = 0;
    _gotFmt = false;
    _dataLeft = 0;
    _bounded = false;
    _vol = volQ8;
    _cur = 0;
    _fill = 0;
    _hasCarry = false;
    _envSum = 0;
    _envN = 0;
    rate = pcmRate ? pcmRate : 16000;
    _envWin = rate / 50 ? rate / 50 : 1;
    error = nullptr;
    totalSamples = 0;
    envCount = 0;
  }

  bool feed(const uint8_t* p, size_t n) {
    if (error) return false;
    while (n > 0) {
      switch (_state) {
        case ST_RIFF:
        case ST_CHUNK_HDR:
        case ST_FMT: {
          size_t take = _need - _have;
          if (take > n) take = n;
          memcpy(_hdr + _have, p, take);
          _have += take; p += take; n -= take;
          if (_have == _need && !headerComplete()) return false;
          break;
        }
        case ST_SKIP: {
          size_t take = _skip < n ? (size_t)_skip : n;
          _skip -= take; p += take; n -= take;
          if (_skip == 0) expectChunkHeader();
          break;
        }
        case ST_PCM: {
          size_t take = n;
          if (_bounded && take > _dataLeft) take = (size_t)_dataLeft;
          if (!pcm(p, take)) return false;
          p += take; n -= take;
          if (_bounded) {
            _dataLeft -= take;
            if (_dataLeft == 0) _state = ST_DONE;
          }
          break;
        }
        case ST_DONE:
          return true;  // whatever follows the data chunk is not audio
      }
    }
    return true;
  }

  // End of stream: flush the partial last chunk. An unfinished header means it was not a WAV.
  bool finish() {
    if (error) return false;
    if (_state != ST_PCM && _state != ST_DONE) {
      error = "not a WAV or no data chunk";
      return false;
    }
    if (_envN > 0) pushEnv();
    return flushChunk();
  }

 private:
  enum State { ST_RIFF, ST_CHUNK_HDR, ST_FMT, ST_SKIP, ST_PCM, ST_DONE };
  State _state = ST_PCM;
  uint8_t _hdr[16];
  size_t _need = 0, _have = 0;
  uint32_t _skip = 0;
  bool _gotFmt = false;
  uint32_t _dataLeft = 0;
  bool _bounded = false;
  int _vol = 256;
  int _cur = 0;
  size_t _fill = 0;
  bool _hasCarry = false;
  uint8_t _carry = 0;
  uint64_t _envSum = 0;
  uint32_t _envN = 0, _envWin = 320;

  static uint32_t le32(const uint8_t* b) {
    return (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
  }
  static uint16_t le16(const uint8_t* b) { return (uint16_t)(b[0] | (b[1] << 8)); }

  void expectChunkHeader() { _state = ST_CHUNK_HDR; _need = 8; _have = 0; }

  bool fail(const char* why) { error = why; return false; }

  bool headerComplete() {
    if (_state == ST_RIFF) {
      if (memcmp(_hdr, "RIFF", 4) != 0 || memcmp(_hdr + 8, "WAVE", 4) != 0) return fail("not a WAV");
      expectChunkHeader();
      return true;
    }
    if (_state == ST_CHUNK_HDR) {
      uint32_t size = le32(_hdr + 4);
      if (memcmp(_hdr, "fmt ", 4) == 0) {
        if (size < 16) return fail("bad fmt chunk");
        _skip = size - 16 + (size & 1);
        _state = ST_FMT; _need = 16; _have = 0;
      } else if (memcmp(_hdr, "data", 4) == 0) {
        if (!_gotFmt) return fail("WAV data before fmt");
        _bounded = (size != 0 && size != 0xFFFFFFFFu);  // WAVs written as a stream do not know their length
        _dataLeft = size;
        _state = ST_PCM;
      } else {
        _skip = size + (size & 1);  // RIFF chunks are padded to even sizes
        if (_skip == 0) expectChunkHeader(); else _state = ST_SKIP;
      }
      return true;
    }
    // ST_FMT
    uint16_t format = le16(_hdr), channels = le16(_hdr + 2), bits = le16(_hdr + 14);
    if ((format != 1 && format != 0xFFFE) || channels != 1 || bits != 16) {
      return fail("unsupported WAV (need 16-bit mono PCM)");
    }
    rate = le32(_hdr + 4);
    if (rate == 0) return fail("bad WAV sample rate");
    _envWin = rate / 50 ? rate / 50 : 1;
    _gotFmt = true;
    if (_skip == 0) expectChunkHeader(); else _state = ST_SKIP;
    return true;
  }

  bool pcm(const uint8_t* p, size_t n) {
    size_t i = 0;
    if (_hasCarry && n > 0) {
      if (!sample((int16_t)(_carry | (p[0] << 8)))) return false;
      _hasCarry = false;
      i = 1;
    }
    for (; i + 1 < n; i += 2) {
      if (!sample((int16_t)(p[i] | (p[i + 1] << 8)))) return false;
    }
    if (i < n) { _carry = p[i]; _hasCarry = true; }
    return true;
  }

  bool sample(int16_t s) {
    int32_t v = _vol == 256 ? s : ((int32_t)s * _vol) / 256;
    bufs[_cur][_fill++] = (int16_t)v;
    _envSum += (uint64_t)((int64_t)v * v);
    if (++_envN == _envWin) pushEnv();
    return _fill < chunkSamples || flushChunk();
  }

  void pushEnv() {
    if (env && envCap) {
      float r = sqrtf((float)_envSum / (float)_envN) / envScale;
      env[envCount % envCap] = r >= 1.0f ? 255 : (uint8_t)(r * 255.0f);
    }
    envCount++;
    _envSum = 0;
    _envN = 0;
  }

  bool flushChunk() {
    if (_fill == 0) return true;
    if (!emit(ctx, bufs[_cur], _fill, rate)) return fail("playback aborted");
    totalSamples += _fill;
    _cur = (_cur + 1) % 3;
    _fill = 0;
    return true;
  }
};

// Outcome of one playback; the JSON replies of /play and /say are built from it
struct PlayStats {
  size_t samples = 0;
  uint32_t rate = 16000;
  const char* error = nullptr;  // format or playback error
  int httpErr = 0;              // negative HTTPClient code (e.g. stream cut off), 0 = received in full
  uint32_t firstAudioMs = 0;    // from entering the handler to the first queued chunk
};
