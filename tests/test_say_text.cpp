// Host-side tests for firmware/say_text.h, using std::string in place of Arduino String.
#include "../firmware/say_text.h"

#include <cstdio>
#include <cstdlib>
#include <string>

#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) {                                                           \
      fprintf(stderr, "FAIL %s:%d  %s\n", __func__, __LINE__, #cond);        \
      exit(1);                                                               \
    }                                                                        \
  } while (0)

using std::string;

// The text goes inside a JSON string: unescaped quotes or control characters break the body
static void json_escape() {
  CHECK(jsonEscape(string("你好，我在呢。")) == "你好，我在呢。");  // UTF-8 passes through
  CHECK(jsonEscape(string("say \"hi\"")) == "say \\\"hi\\\"");
  CHECK(jsonEscape(string("a\\b")) == "a\\\\b");
  CHECK(jsonEscape(string("l1\nl2\tx\r")) == "l1\\nl2\\tx\\r");
  CHECK(jsonEscape(string("\x01z")) == "\\u0001z");
  CHECK(jsonEscape(string("")) == "");
}

// Audio tags such as [whispers] are for the TTS, not the subtitle
static void strip_audio_tags() {
  CHECK(stripAudioTags(string("[whispers] 过来。[laughs]")) == "过来。");
  CHECK(stripAudioTags(string("没有标签")) == "没有标签");
  CHECK(stripAudioTags(string("  前后空格  ")) == "前后空格");
  CHECK(stripAudioTags(string("[sighs]")) == "[sighs]");      // nothing left: keep the original
  CHECK(stripAudioTags(string("a [x] b")) == "a  b");
  CHECK(stripAudioTags(string("半个[没关")) == "半个[没关");  // unclosed is not a tag
}

// Measured with ElevenLabs v4: 7 characters = 1.76s, 50 characters = 9.52s
static void estimate_speech_ms() {
  unsigned long shortMs = estimateSpeechMs(string("你好，我在呢。"));
  CHECK(shortMs > 1400 && shortMs < 2100);
  unsigned long longMs = estimateSpeechMs(string(
      "今天外面有点冷，出门的时候记得多穿一件外套，路上小心一点，晚上回来我们再一起看看新的表情和动作怎么样。"));
  CHECK(longMs > 8500 && longMs < 10500);
  // a Latin letter is much shorter than a CJK character
  CHECK(estimateSpeechMs(string("hello")) < estimateSpeechMs(string("你好你好你")));
  CHECK(estimateSpeechMs(string("")) == 0);
}

int main() {
  json_escape();
  strip_audio_tags();
  estimate_speech_ms();
  printf("ok\n");
  return 0;
}
