#include "link_protocol.h"

#include <cstring>

#if defined(ESP_PLATFORM)
#include <esp_idf_version.h>
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(6, 0, 0)
#define LINK_USE_PSA
#endif
#endif

#ifdef LINK_USE_PSA
// mbedtls 4 (ESP-IDF 6) has only the PSA API; ESP-IDF runs psa_crypto_init() at startup.
#include <psa/crypto.h>
#else
#include "mbedtls/aes.h"
#include "mbedtls/sha256.h"
#endif

namespace esphome::musiccast_link {

namespace {

constexpr size_t HEADER_LEN = 0x78;  // 120 bytes; the payload starts here
constexpr uint32_t FLAG_ENCRYPTED = 0x01000000;
constexpr uint32_t FLAG_FIRST = 0x40000000;
constexpr uint32_t FLAG_LAST = 0x80000000;
constexpr uint16_t CLASS_AUDIO = 0x0002;

uint16_t be16(const uint8_t *p) { return (uint16_t(p[0]) << 8) | p[1]; }
uint32_t be32(const uint8_t *p) { return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3]; }

class Sha256 {
 public:
#ifdef LINK_USE_PSA
  Sha256() { psa_hash_setup(&this->op_, PSA_ALG_SHA_256); }
  ~Sha256() { psa_hash_abort(&this->op_); }
  void update(const uint8_t *d, size_t n) { psa_hash_update(&this->op_, d, n); }
  void finish(uint8_t out[32]) {
    size_t len = 0;
    psa_hash_finish(&this->op_, out, 32, &len);
  }

 protected:
  psa_hash_operation_t op_ = PSA_HASH_OPERATION_INIT;
#else
  Sha256() {
    mbedtls_sha256_init(&this->ctx_);
    mbedtls_sha256_starts(&this->ctx_, 0);
  }
  ~Sha256() { mbedtls_sha256_free(&this->ctx_); }
  void update(const uint8_t *d, size_t n) { mbedtls_sha256_update(&this->ctx_, d, n); }
  void finish(uint8_t out[32]) { mbedtls_sha256_finish(&this->ctx_, out); }

 protected:
  mbedtls_sha256_context ctx_;
#endif
};

}  // namespace

#ifdef LINK_USE_PSA
struct AesImpl {
  psa_key_id_t key{0};
};

AesCbcDecryptor::AesCbcDecryptor() : impl_(new AesImpl()) {}
AesCbcDecryptor::~AesCbcDecryptor() {
  auto *impl = static_cast<AesImpl *>(this->impl_);
  if (impl->key != 0)
    psa_destroy_key(impl->key);
  delete impl;
}

bool AesCbcDecryptor::set_key(const uint8_t key[16]) {
  auto *impl = static_cast<AesImpl *>(this->impl_);
  if (impl->key != 0) {
    psa_destroy_key(impl->key);
    impl->key = 0;
  }
  psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
  psa_set_key_type(&attr, PSA_KEY_TYPE_AES);
  psa_set_key_bits(&attr, 128);
  psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_DECRYPT);
  psa_set_key_algorithm(&attr, PSA_ALG_CBC_NO_PADDING);
  return psa_import_key(&attr, key, 16, &impl->key) == PSA_SUCCESS;
}

bool AesCbcDecryptor::decrypt(const uint8_t iv[16], const uint8_t *in, size_t n, uint8_t *out) {
  auto *impl = static_cast<AesImpl *>(this->impl_);
  if (impl->key == 0)
    return false;
  psa_cipher_operation_t op = PSA_CIPHER_OPERATION_INIT;
  size_t olen = 0, flen = 0;
  bool ok = psa_cipher_decrypt_setup(&op, impl->key, PSA_ALG_CBC_NO_PADDING) == PSA_SUCCESS &&
            psa_cipher_set_iv(&op, iv, 16) == PSA_SUCCESS &&
            psa_cipher_update(&op, in, n, out, n, &olen) == PSA_SUCCESS &&
            psa_cipher_finish(&op, out + olen, n - olen, &flen) == PSA_SUCCESS && olen + flen == n;
  psa_cipher_abort(&op);
  return ok;
}
#else
struct AesImpl {
  mbedtls_aes_context ctx;
  bool have_key{false};
};

AesCbcDecryptor::AesCbcDecryptor() : impl_(new AesImpl()) { mbedtls_aes_init(&static_cast<AesImpl *>(this->impl_)->ctx); }
AesCbcDecryptor::~AesCbcDecryptor() {
  auto *impl = static_cast<AesImpl *>(this->impl_);
  mbedtls_aes_free(&impl->ctx);
  delete impl;
}

bool AesCbcDecryptor::set_key(const uint8_t key[16]) {
  auto *impl = static_cast<AesImpl *>(this->impl_);
  impl->have_key = mbedtls_aes_setkey_dec(&impl->ctx, key, 128) == 0;
  return impl->have_key;
}

bool AesCbcDecryptor::decrypt(const uint8_t iv[16], const uint8_t *in, size_t n, uint8_t *out) {
  auto *impl = static_cast<AesImpl *>(this->impl_);
  uint8_t iv_copy[16];
  memcpy(iv_copy, iv, 16);  // the CBC call overwrites the IV
  return impl->have_key && mbedtls_aes_crypt_cbc(&impl->ctx, MBEDTLS_AES_DECRYPT, n, iv_copy, in, out) == 0;
}
#endif

const uint8_t LINK_SECRET_SHA256[32] = {
    0x54, 0xc6, 0x9c, 0x0d, 0xb9, 0x27, 0x1e, 0x07, 0x7d, 0x48, 0x45, 0x69, 0x32, 0xdb, 0x38, 0x57,
    0x18, 0x9b, 0xd3, 0x8f, 0x64, 0xb2, 0x6e, 0x03, 0xad, 0x46, 0x22, 0x07, 0x56, 0x3c, 0xa3, 0x65,
};

void link_mac(const uint8_t k[16], const uint8_t *a, size_t alen, const uint8_t *b, size_t blen, uint8_t out[32]) {
  uint8_t ipad[32], opad[32], inner[32];
  for (int i = 0; i < 32; i++) {
    uint8_t kb = i < 16 ? k[i] : 0;
    ipad[i] = kb ^ 0x36;
    opad[i] = kb ^ 0x5c;
  }
  {
    Sha256 h;
    h.update(ipad, 32);
    h.update(k, 16);
    if (a != nullptr && alen != 0)
      h.update(a, alen);
    if (b != nullptr && blen != 0)
      h.update(b, blen);
    h.finish(inner);
  }
  Sha256 h;
  h.update(opad, 32);
  h.update(inner, 32);
  h.finish(out);
}

void link_key(const uint8_t *secret, const uint8_t seed[16], uint8_t key[16]) {
  uint8_t t[32], v[32];
  link_mac(seed, secret, LINK_SECRET_LEN, nullptr, 0, t);
  link_mac(seed, secret, LINK_SECRET_LEN, t, 32, v);
  memcpy(key, v + 16, 16);
}

int link_decrypt_fragment(const uint8_t *payload, size_t len, AesCbcDecryptor &aes, uint8_t *out) {
  if (len < 48 || (len - 32) % 16 != 0)
    return -1;
  size_t n = len - 32;
  if (!aes.decrypt(payload + 16, payload + 32, n, out))
    return -1;
  uint8_t pad = out[n - 1];
  if (pad < 1 || pad > 16)
    return -1;
  for (size_t i = n - pad; i < n; i++) {
    if (out[i] != pad)
      return -1;
  }
  return int(n - pad);
}

bool link_secret_matches(const uint8_t *secret) {
  uint8_t digest[32];
  Sha256 h;
  h.update(secret, LINK_SECRET_LEN);
  h.finish(digest);
  return memcmp(digest, LINK_SECRET_SHA256, 32) == 0;
}

bool link_self_test(const uint8_t *secret) {
  // First packet of the research repo's reference capture.
  static const uint8_t SEED[16] = {0x92, 0x0c, 0x56, 0x9e, 0x9e, 0x04, 0x60, 0x67,
                                   0x42, 0x6a, 0xa9, 0xb0, 0xa8, 0xde, 0xa1, 0x41};
  static const uint8_t KEY[16] = {0xbe, 0x30, 0xa7, 0x57, 0xdb, 0x6a, 0xcc, 0x46,
                                  0x38, 0x3f, 0x18, 0x4c, 0x5b, 0x43, 0x20, 0x00};
  uint8_t key[16];
  link_key(secret, SEED, key);
  return memcmp(key, KEY, 16) == 0;
}

bool make_hello_reply(uint8_t *pkt, size_t len, const uint8_t mac[6], const uint8_t ipv4[4]) {
  if (len != HELLO_LEN || pkt[0] != 0x00 || pkt[1] != 0x02)
    return false;
  pkt[1] = 0x04;  // 0x0004 is the reply that makes the master stream
  memcpy(pkt + 4, mac, 6);
  memcpy(pkt + 22, ipv4, 4);
  return true;
}

void LinkAssembler::reset() {
  this->last_len_ = 0;
  this->have_key_ = false;
  this->pending_ = false;
  this->block_.clear();
}

bool LinkAssembler::feed(const uint8_t *pkt, size_t len) {
  // Every packet is sent twice in a row.
  if (len == this->last_len_ && memcmp(pkt, this->last_, len) == 0) {
    this->stats_.duplicates++;
    return false;
  }
  if (len <= sizeof(this->last_)) {
    memcpy(this->last_, pkt, len);
    this->last_len_ = len;
  } else {
    this->last_len_ = 0;
  }
  this->stats_.packets++;

  if (len < HEADER_LEN || memcmp(pkt, "MCST", 4) != 0) {
    this->stats_.malformed++;
    return false;
  }
  if (be16(pkt + 0x08) != CLASS_AUDIO) {
    this->stats_.control++;  // the master sends a few of these per session
    return false;
  }
  uint32_t flags = be32(pkt + 0x0C);
  size_t plen = be16(pkt + 0x38);
  uint8_t type = pkt[0x3E];
  const uint8_t *payload = pkt + HEADER_LEN;
  if (HEADER_LEN + plen > len) {
    this->stats_.malformed++;
    return false;
  }

  const uint8_t *frag;
  size_t frag_len;
  if (flags & FLAG_ENCRYPTED) {
    if (plen < 48) {
      this->stats_.malformed++;
      this->pending_ = false;
      return false;
    }
    if (!this->have_key_ || memcmp(payload, this->seed_, 16) != 0) {
      memcpy(this->seed_, payload, 16);
      uint8_t key[16];
      link_key(this->secret_, this->seed_, key);
      this->have_key_ = this->aes_.set_key(key);
      this->stats_.sessions++;
    }
    int n = link_decrypt_fragment(payload, plen, this->aes_, this->frag_);
    if (n < 0) {
      this->stats_.bad_padding++;
      this->pending_ = false;  // a lost fragment spoils the whole block
      return false;
    }
    frag = this->frag_;
    frag_len = size_t(n);
  } else {
    frag = payload;  // only non-audio types are sent in the clear
    frag_len = plen;
  }

  if (flags & FLAG_FIRST) {
    if (this->pending_)
      this->stats_.dropped_blocks++;
    this->block_.clear();
    this->pending_ = true;
    this->block_type_ = type;
  } else if (!this->pending_) {
    this->stats_.dropped_blocks++;  // orphan fragment
    return false;
  }
  if (this->block_.size() + frag_len > MAX_BLOCK) {
    this->stats_.dropped_blocks++;
    this->pending_ = false;
    return false;
  }
  this->block_.insert(this->block_.end(), frag, frag + frag_len);
  if (!(flags & FLAG_LAST))
    return false;
  this->pending_ = false;
  if (this->block_type_ == TYPE_WAVPACK) {
    // Fragments carry no sequence number, so a lost middle fragment shows up only as
    // a block shorter than its header says: "wvpk", then the size of the rest (LE).
    const uint8_t *b = this->block_.data();
    size_t n = this->block_.size();
    if (n < 32 || memcmp(b, "wvpk", 4) != 0 ||
        (uint32_t(b[4]) | (uint32_t(b[5]) << 8) | (uint32_t(b[6]) << 16) | (uint32_t(b[7]) << 24)) + 8 != n) {
      this->stats_.dropped_blocks++;
      return false;
    }
  }
  this->stats_.blocks++;
  return true;
}

}  // namespace esphome::musiccast_link
