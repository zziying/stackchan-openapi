// Text helpers for /say. Templates, because the firmware passes Arduino String and the host
// tests (../tests/test_say_text.cpp) pass std::string: only length(), [] and += are used.
#pragma once
#include <stddef.h>
#include <stdint.h>

// Escape for use inside a JSON string literal (no surrounding quotes). UTF-8 passes through.
template <class S>
S jsonEscape(const S& s) {
  static const char HEX_DIGITS[] = "0123456789abcdef";
  S out;
  for (size_t i = 0; i < s.length(); i++) {
    uint8_t c = (uint8_t)s[i];
    switch (c) {
      case '"':  out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) {
          out += "\\u00";
          out += HEX_DIGITS[c >> 4];
          out += HEX_DIGITS[c & 0xF];
        } else {
          out += (char)c;
        }
    }
  }
  return out;
}

// For subtitles: drop audio tags such as [whispers] that are meant for the TTS only, then trim.
// If nothing is left (the text was only tags), return the original.
template <class S>
S stripAudioTags(const S& s) {
  S kept;
  size_t n = s.length();
  for (size_t i = 0; i < n;) {
    if (s[i] == '[') {
      size_t j = i + 1;
      while (j < n && s[j] != ']') j++;
      if (j < n && j > i + 1) { i = j + 1; continue; }  // only closed, non-empty brackets are tags
    }
    kept += (char)s[i++];
  }
  auto blank = [](char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; };
  size_t a = 0, b = kept.length();
  while (a < b && blank(kept[a])) a++;
  while (b > a && blank(kept[b - 1])) b--;
  S out;
  for (size_t k = a; k < b; k++) out += (char)kept[k];
  return out.length() ? out : s;
}

// A stream has no known duration, so subtitle paging is estimated from the text: 190ms per CJK
// character, 70ms per visible ASCII character, plus 300ms of padding.
// Measured with ElevenLabs v4: 7 characters = 1.76s, 50 characters = 9.52s.
template <class S>
unsigned long estimateSpeechMs(const S& s) {
  unsigned long ms = 0;
  for (size_t i = 0; i < s.length(); i++) {
    uint8_t c = (uint8_t)s[i];
    if (c >= 0xC0) ms += 190;                 // lead byte of a multi-byte character
    else if (c < 0x80 && c > ' ') ms += 70;   // continuation bytes and whitespace do not count
  }
  return ms ? ms + 300 : 0;
}
