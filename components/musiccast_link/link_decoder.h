#pragma once

// Decodes one MusicCast Link audio block (WavPack, or raw PCM) to interleaved
// 16-bit PCM. Free of ESPHome headers so it also builds and tests on a PC.

#include <cstddef>
#include <cstdint>

namespace esphome::musiccast_link {

struct DecodedFormat {
  uint32_t sample_rate{0};
  uint8_t channels{0};
};

class LinkDecoder {
 public:
  ~LinkDecoder();

  /// Allocates the work buffers. max_frames bounds the frames per block (Link sends 1024).
  bool init(size_t max_frames = 4096);

  /// Decodes a block. Returns the number of frames written to out (16-bit,
  /// interleaved, at most max_frames * channels samples), or -1 on error.
  /// fmt is filled from the block. error, if given, receives a short message.
  int decode(uint8_t type, const uint8_t *block, size_t len, int16_t *out, DecodedFormat &fmt,
             const char **error = nullptr);

  size_t max_frames() const { return this->max_frames_; }

 protected:
  int32_t *work_{nullptr};
  size_t max_frames_{0};
  char error_[80]{};
};

}  // namespace esphome::musiccast_link
