#include "link_decoder.h"
#include "link_protocol.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "wavpack.h"

namespace esphome::musiccast_link {

LinkDecoder::~LinkDecoder() { free(this->work_); }

bool LinkDecoder::init(size_t max_frames) {
  if (this->work_ != nullptr)
    return true;
  this->work_ = static_cast<int32_t *>(malloc(max_frames * 2 * sizeof(int32_t)));
  if (this->work_ == nullptr)
    return false;
  this->max_frames_ = max_frames;
  return true;
}

int LinkDecoder::decode(uint8_t type, const uint8_t *block, size_t len, int16_t *out, DecodedFormat &fmt,
                        const char **error) {
  if (error != nullptr)
    *error = this->error_;
  this->error_[0] = 0;

  if (type == TYPE_PCM) {
    // YXC "uncompressed": 16-bit little-endian stereo; the packet doesn't carry the rate.
    size_t frames = len / 4;
    if (frames > this->max_frames_)
      frames = this->max_frames_;
    for (size_t i = 0; i < frames * 2; i++)
      out[i] = int16_t(uint16_t(block[2 * i]) | (uint16_t(block[2 * i + 1]) << 8));
    fmt.sample_rate = 48000;
    fmt.channels = 2;
    return int(frames);
  }
  if (type != TYPE_WAVPACK || len < 32 || memcmp(block, "wvpk", 4) != 0) {
    snprintf(this->error_, sizeof(this->error_), "not a WavPack block (type %u)", type);
    return -1;
  }
  if (this->work_ == nullptr && !this->init())
    return -1;

  // Each WavPack block decodes on its own (its decorrelation state travels in the
  // block), so a lost packet costs only its own 1024 frames.
  WavpackContext *wpc = WavpackOpenRawDecoder(const_cast<uint8_t *>(block), int32_t(len), nullptr, 0, 0,
                                              this->error_, OPEN_2CH_MAX, 0);
  if (wpc == nullptr)
    return -1;

  int channels = WavpackGetReducedChannels(wpc);
  int bytes_per_sample = WavpackGetBytesPerSample(wpc);
  int mode = WavpackGetMode(wpc);
  fmt.sample_rate = WavpackGetSampleRate(wpc);
  fmt.channels = 2;
  if (channels < 1 || channels > 2 || (mode & MODE_FLOAT) || bytes_per_sample < 1 || bytes_per_sample > 4) {
    snprintf(this->error_, sizeof(this->error_), "unsupported format: %d ch, %d bytes, mode 0x%x", channels,
             bytes_per_sample, mode);
    WavpackCloseFile(wpc);
    return -1;
  }
  int shift = (bytes_per_sample - 2) * 8;  // to 16 bits; negative for 8-bit

  size_t total = 0;
  while (total < this->max_frames_) {
    uint32_t n = WavpackUnpackSamples(wpc, this->work_, uint32_t(this->max_frames_ - total));
    if (n == 0)
      break;
    for (uint32_t f = 0; f < n; f++) {
      int32_t l = this->work_[f * channels];
      int32_t r = channels == 2 ? this->work_[f * channels + 1] : l;
      if (shift > 0) {
        l >>= shift;
        r >>= shift;
      } else if (shift < 0) {
        l <<= -shift;
        r <<= -shift;
      }
      out[(total + f) * 2] = int16_t(l);
      out[(total + f) * 2 + 1] = int16_t(r);
    }
    total += n;
  }
  int errors = WavpackGetNumErrors(wpc);
  WavpackCloseFile(wpc);
  if (errors > 0 && total == 0) {
    snprintf(this->error_, sizeof(this->error_), "WavPack CRC error");
    return -1;
  }
  return int(total);
}

}  // namespace esphome::musiccast_link
