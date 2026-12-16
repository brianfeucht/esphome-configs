#pragma once

// MusicCast Link receive path that doesn't depend on ESPHome: packet parsing,
// key derivation, AES-128-CBC decryption and fragment reassembly. Kept free of
// ESPHome headers so it builds and tests on a PC as well as on the ESP32.
//
// Protocol: https://github.com/brianfeucht/MusicCastResearch (docs/protocol-notes.md,
// scripts/link_decrypt.py). The 128-byte Link secret is not in this repository;
// it comes from the device's secrets.yaml.

#include <cstddef>
#include <cstdint>
#include <vector>

namespace esphome::musiccast_link {

static constexpr size_t LINK_SECRET_LEN = 128;
static constexpr uint16_t CTRL_PORT = 51300;   // hello / hello reply
static constexpr uint16_t DATA_PORT = 51301;   // MCST audio
static constexpr uint16_t TIMING_PORT = 51306; // 40-byte timing packets (not decoded)
static constexpr size_t HELLO_LEN = 34;
static constexpr size_t MAX_DATAGRAM = 2048;
static constexpr size_t MAX_BLOCK = 16384;     // reassembled block limit

static constexpr uint8_t TYPE_PCM = 1;
static constexpr uint8_t TYPE_WAVPACK = 2;

// SHA-256 of the 128 secret bytes, to tell a mistyped secret from a protocol change.
extern const uint8_t LINK_SECRET_SHA256[32];

/// mac(k, a || b): HMAC-SHA256 variant with 32-byte pads that hashes the key again
/// after the inner pad. Not RFC 2104. b may be null.
void link_mac(const uint8_t k[16], const uint8_t *a, size_t alen, const uint8_t *b, size_t blen, uint8_t out[32]);

/// Session key: V = mac(seed, S || mac(seed, S)); key = V[16..31].
void link_key(const uint8_t *secret, const uint8_t seed[16], uint8_t key[16]);

/// AES-128-CBC decryption with a key set once per session. Uses PSA crypto on
/// ESP-IDF 6+ (mbedtls 4 dropped the legacy API) and legacy mbedtls elsewhere.
class AesCbcDecryptor {
 public:
  AesCbcDecryptor();
  ~AesCbcDecryptor();
  AesCbcDecryptor(const AesCbcDecryptor &) = delete;
  AesCbcDecryptor &operator=(const AesCbcDecryptor &) = delete;

  bool set_key(const uint8_t key[16]);
  /// Decrypts n bytes (a multiple of 16) from in to out.
  bool decrypt(const uint8_t iv[16], const uint8_t *in, size_t n, uint8_t *out);

 protected:
  void *impl_;
};

/// Decrypts one encrypted payload (seed || IV || ciphertext) with the session's
/// key. Returns the plaintext length, or -1 on a bad size or bad PKCS#7 padding.
/// out holds at least len - 32 bytes.
int link_decrypt_fragment(const uint8_t *payload, size_t len, AesCbcDecryptor &aes, uint8_t *out);

/// True if secret hashes to LINK_SECRET_SHA256.
bool link_secret_matches(const uint8_t *secret);

/// Runs the key derivation test vector from the research notes.
bool link_self_test(const uint8_t *secret);

/// Builds the hello reply in place: opcode 0x0004, our MAC and IPv4.
/// Returns false if pkt isn't a hello.
bool make_hello_reply(uint8_t *pkt, size_t len, const uint8_t mac[6], const uint8_t ipv4[4]);

struct LinkStats {
  uint32_t packets{0};
  uint32_t duplicates{0};
  uint32_t malformed{0};
  uint32_t control{0};         // class 0x0001 session/control packets (not audio)
  uint32_t bad_padding{0};
  uint32_t dropped_blocks{0};  // lost fragments, orphans, oversize
  uint32_t blocks{0};
  uint32_t sessions{0};        // distinct seeds seen
};

/// Turns MCST datagrams from UDP 51301 into complete decrypted blocks.
class LinkAssembler {
 public:
  explicit LinkAssembler(const uint8_t *secret) : secret_(secret) {}

  /// Feeds one datagram. Returns true when it completed a block; read it with
  /// block() / block_type() before the next call.
  bool feed(const uint8_t *pkt, size_t len);

  const std::vector<uint8_t> &block() const { return this->block_; }
  uint8_t block_type() const { return this->block_type_; }
  const LinkStats &stats() const { return this->stats_; }
  void reset();

 protected:
  const uint8_t *secret_;
  uint8_t last_[MAX_DATAGRAM];
  size_t last_len_{0};
  uint8_t seed_[16]{};
  AesCbcDecryptor aes_;
  bool have_key_{false};
  uint8_t frag_[MAX_DATAGRAM];
  std::vector<uint8_t> block_;
  bool pending_{false};
  uint8_t block_type_{0};
  LinkStats stats_;
};

}  // namespace esphome::musiccast_link
