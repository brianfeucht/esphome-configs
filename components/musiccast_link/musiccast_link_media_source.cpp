#include "musiccast_link_media_source.h"

#ifdef USE_ESP32

#include "esphome/core/helpers.h"
#include "esphome/core/log.h"

#include <esp_heap_caps.h>
#include <esp_http_client.h>
#include <esp_random.h>
#include <esp_timer.h>
#include <freertos/idf_additions.h>

#include <lwip/netdb.h>
#include <lwip/sockets.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace esphome::musiccast_link {

static const char *const TAG = "musiccast_link";

static constexpr char URI_PREFIX[] = "musiccast-link://";
static constexpr size_t RING_SIZE_PSRAM = 64 * 1024;
static constexpr size_t RING_SIZE_INTERNAL = 24 * 1024;
static constexpr size_t MAX_FRAMES = 4096;
static constexpr uint32_t NET_STACK = 8192;
static constexpr uint32_t DECODE_STACK = 8192;
static constexpr UBaseType_t NET_PRIORITY = 4;
static constexpr UBaseType_t DECODE_PRIORITY = 3;
static constexpr uint32_t WRITE_TIMEOUT_MS = 50;
static constexpr uint32_t NO_AUDIO_WARN_MS = 10000;
static constexpr int HTTP_TIMEOUT_MS = 5000;

static int64_t now_ms() { return esp_timer_get_time() / 1000; }

// ---------------------------------------------------------------- setup

void MusicCastLinkMediaSource::setup() {
  if (this->secret_ == nullptr) {
    this->mark_failed();
    return;
  }
  this->secret_ok_ = link_secret_matches(this->secret_) && link_self_test(this->secret_);
  if (!this->secret_ok_) {
    ESP_LOGE(TAG, "The Link secret doesn't match the known one; audio will not decrypt");
  }

  this->ring_ = xRingbufferCreateWithCaps(RING_SIZE_PSRAM, RINGBUF_TYPE_NOSPLIT, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (this->ring_ == nullptr)
    this->ring_ = xRingbufferCreate(RING_SIZE_INTERNAL, RINGBUF_TYPE_NOSPLIT);

  RAMAllocator<uint8_t> alloc;
  this->pcm_ = reinterpret_cast<int16_t *>(alloc.allocate(MAX_FRAMES * 4));
  this->rx_buf_ = alloc.allocate(MAX_DATAGRAM);
  this->assembler_ = make_unique<LinkAssembler>(this->secret_);

  if (this->ring_ == nullptr || this->pcm_ == nullptr || this->rx_buf_ == nullptr || !this->decoder_.init(MAX_FRAMES) ||
      !this->create_task_(net_task_, "mc_link_net", NET_STACK, NET_PRIORITY, &this->net_task_handle_) ||
      !this->create_task_(decode_task_, "mc_link_dec", DECODE_STACK, DECODE_PRIORITY, &this->decode_task_handle_)) {
    ESP_LOGE(TAG, "Failed to allocate buffers or tasks");
    this->mark_failed();
    return;
  }
}

bool MusicCastLinkMediaSource::create_task_(TaskFunction_t fn, const char *name, uint32_t stack, UBaseType_t prio,
                                            TaskHandle_t *handle) {
  if (this->task_stack_in_psram_) {
    if (xTaskCreatePinnedToCoreWithCaps(fn, name, stack, this, prio, handle, tskNO_AFFINITY,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) == pdPASS)
      return true;
  }
  return xTaskCreate(fn, name, stack, this, prio, handle) == pdPASS;
}

void MusicCastLinkMediaSource::dump_config() {
  ESP_LOGCONFIG(TAG,
                "MusicCast Link Media Source:\n"
                "  Secret: %s\n"
                "  Prebuffer: %u blocks\n"
                "  Max buffer: %u blocks\n"
                "  Task stacks in PSRAM: %s",
                this->secret_ok_ ? "OK" : "WRONG", this->prebuffer_blocks_, this->max_buffer_blocks_,
                YESNO(this->task_stack_in_psram_));
}

// ---------------------------------------------------------------- main loop side

bool MusicCastLinkMediaSource::can_handle(const std::string &uri) const { return uri.starts_with(URI_PREFIX); }

bool MusicCastLinkMediaSource::play_uri(const std::string &uri) {
  if (!this->is_ready() || this->is_failed() || !this->has_listener())
    return false;
  if (this->session_ || this->get_state() != media_source::MediaSourceState::IDLE) {
    ESP_LOGE(TAG, "Cannot play '%s': source is busy", uri.c_str());
    return false;
  }
  if (!uri.starts_with(URI_PREFIX))
    return false;

  std::string rest = uri.substr(sizeof(URI_PREFIX) - 1);
  while (!rest.empty() && rest.back() == '/')
    rest.pop_back();
  std::string zone = "main";
  size_t slash = rest.find('/');
  if (slash != std::string::npos) {
    zone = rest.substr(slash + 1);
    rest = rest.substr(0, slash);
  }
  if (rest.empty() || rest.size() > 63 || zone.empty() || zone.size() > 8 ||
      zone.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789") != std::string::npos ||
      rest.find_first_of("\"\\ ") != std::string::npos) {
    ESP_LOGE(TAG, "Invalid URI '%s'; use musiccast-link://<master>[/<zone>]", uri.c_str());
    return false;
  }
  this->master_ = rest;
  this->zone_ = zone;

  this->stop_ = false;
  this->paused_ = false;
  this->started_ = false;
  this->failed_ = false;
  this->overflows_ = 0;
  this->underruns_ = 0;
  this->decode_errors_ = 0;
  this->net_busy_ = true;
  this->decode_busy_ = true;
  this->session_ = true;
  ESP_LOGI(TAG, "Starting Link from %s (%s)", this->master_.c_str(), this->zone_.c_str());
  xTaskNotifyGive(this->net_task_handle_);
  xTaskNotifyGive(this->decode_task_handle_);
  return true;
}

void MusicCastLinkMediaSource::handle_command(media_source::MediaSourceCommand command) {
  switch (command) {
    case media_source::MediaSourceCommand::STOP:
      if (this->session_) {
        this->stop_ = true;
      } else {
        this->set_state_(media_source::MediaSourceState::IDLE);
      }
      break;
    case media_source::MediaSourceCommand::PAUSE:
      // A live stream can't pause: keep the group and drop audio until PLAY.
      if (this->get_state() == media_source::MediaSourceState::PLAYING) {
        this->paused_ = true;
        this->set_state_(media_source::MediaSourceState::PAUSED);
      }
      break;
    case media_source::MediaSourceCommand::PLAY:
      if (this->get_state() == media_source::MediaSourceState::PAUSED) {
        this->paused_ = false;
        this->set_state_(media_source::MediaSourceState::PLAYING);
      }
      break;
    default:
      break;
  }
}

void MusicCastLinkMediaSource::loop() {
  if (!this->session_)
    return;
  if (this->failed_ && this->get_state() != media_source::MediaSourceState::ERROR) {
    this->set_state_(media_source::MediaSourceState::ERROR);
  } else if (this->started_ && !this->stop_ && this->get_state() == media_source::MediaSourceState::IDLE) {
    this->set_state_(media_source::MediaSourceState::PLAYING);
  }
  if (!this->net_busy_ && !this->decode_busy_) {
    this->session_ = false;
    ESP_LOGI(TAG, "Link stopped");
    this->set_state_(media_source::MediaSourceState::IDLE);
  }
}

void MusicCastLinkMediaSource::on_shutdown() {
  if (this->session_)
    this->stop_ = true;  // the net task dissolves the group, so the master isn't left a server
}

bool MusicCastLinkMediaSource::teardown() { return !this->net_busy_; }

// ---------------------------------------------------------------- network task

void MusicCastLinkMediaSource::net_task_(void *arg) {
  auto *self = static_cast<MusicCastLinkMediaSource *>(arg);
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    self->run_session_();
    self->net_busy_ = false;
  }
}

void MusicCastLinkMediaSource::run_session_() {
  this->assembler_->reset();
  if (!this->open_sockets_()) {
    this->close_sockets_();
    this->failed_ = true;
    this->stop_ = true;
    return;
  }
  if (!this->start_distribution_()) {
    this->stop_distribution_();
    this->close_sockets_();
    this->failed_ = true;
    this->stop_ = true;
    return;
  }
  this->started_ = true;
  this->receive_loop_();
  this->stop_distribution_();
  this->close_sockets_();

  const LinkStats &s = this->assembler_->stats();
  ESP_LOGI(TAG,
           "Session stats: %" PRIu32 " packets, %" PRIu32 " blocks, %" PRIu32 " bad padding, %" PRIu32
           " dropped blocks, %" PRIu32 " buffer overflows, %" PRIu32 " underruns, %" PRIu32 " decode errors",
           s.packets, s.blocks, s.bad_padding, s.dropped_blocks, this->overflows_.load(), this->underruns_.load(),
           this->decode_errors_.load());
}

static int bind_udp(uint16_t port) {
  int s = lwip_socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  if (s < 0)
    return -1;
  int one = 1;
  lwip_setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
  struct sockaddr_in addr {};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(port);
  addr.sin_addr.s_addr = htonl(INADDR_ANY);
  if (lwip_bind(s, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) != 0) {
    lwip_close(s);
    return -1;
  }
  return s;
}

bool MusicCastLinkMediaSource::open_sockets_() {
  struct addrinfo hints {};
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_DGRAM;
  struct addrinfo *res = nullptr;
  if (lwip_getaddrinfo(this->master_.c_str(), nullptr, &hints, &res) != 0 || res == nullptr) {
    ESP_LOGE(TAG, "Can't resolve %s", this->master_.c_str());
    return false;
  }
  this->master_addr_ = reinterpret_cast<struct sockaddr_in *>(res->ai_addr)->sin_addr.s_addr;
  lwip_freeaddrinfo(res);

  // The address this device uses to reach the master is the one it must announce.
  int probe = lwip_socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
  struct sockaddr_in to {};
  to.sin_family = AF_INET;
  to.sin_port = htons(80);
  to.sin_addr.s_addr = this->master_addr_;
  struct sockaddr_in local {};
  socklen_t local_len = sizeof(local);
  bool ok = probe >= 0 && lwip_connect(probe, reinterpret_cast<struct sockaddr *>(&to), sizeof(to)) == 0 &&
            lwip_getsockname(probe, reinterpret_cast<struct sockaddr *>(&local), &local_len) == 0;
  if (probe >= 0)
    lwip_close(probe);
  if (!ok || local.sin_addr.s_addr == 0) {
    ESP_LOGE(TAG, "No route to %s", this->master_.c_str());
    return false;
  }
  memcpy(this->local_ip_bytes_, &local.sin_addr.s_addr, 4);
  snprintf(this->local_ip_, sizeof(this->local_ip_), "%u.%u.%u.%u", this->local_ip_bytes_[0], this->local_ip_bytes_[1],
           this->local_ip_bytes_[2], this->local_ip_bytes_[3]);
  get_mac_address_raw(this->mac_);

  this->ctrl_sock_ = bind_udp(CTRL_PORT);
  this->data_sock_ = bind_udp(DATA_PORT);
  this->timing_sock_ = bind_udp(TIMING_PORT);
  if (this->ctrl_sock_ < 0 || this->data_sock_ < 0 || this->timing_sock_ < 0) {
    ESP_LOGE(TAG, "Can't bind UDP ports %u, %u and %u", CTRL_PORT, DATA_PORT, TIMING_PORT);
    return false;
  }
  return true;
}

void MusicCastLinkMediaSource::close_sockets_() {
  for (int *s : {&this->ctrl_sock_, &this->data_sock_, &this->timing_sock_}) {
    if (*s >= 0)
      lwip_close(*s);
    *s = -1;
  }
}

bool MusicCastLinkMediaSource::yxc_(const char *path, const char *body) {
  char url[160];
  snprintf(url, sizeof(url), "http://%s/YamahaExtendedControl/v1/%s", this->master_.c_str(), path);
  esp_http_client_config_t cfg{};
  cfg.url = url;
  cfg.timeout_ms = HTTP_TIMEOUT_MS;
  cfg.method = body != nullptr ? HTTP_METHOD_POST : HTTP_METHOD_GET;
  cfg.disable_auto_redirect = true;
  esp_http_client_handle_t client = esp_http_client_init(&cfg);
  if (client == nullptr)
    return false;
  size_t body_len = body != nullptr ? strlen(body) : 0;
  if (body != nullptr)
    esp_http_client_set_header(client, "Content-Type", "application/json");

  bool ok = false;
  char resp[256];
  int got = 0;
  esp_err_t err = esp_http_client_open(client, int(body_len));
  if (err == ESP_OK) {
    if (body_len == 0 || esp_http_client_write(client, body, int(body_len)) == int(body_len)) {
      esp_http_client_fetch_headers(client);
      int status = esp_http_client_get_status_code(client);
      int n;
      while (got < int(sizeof(resp)) - 1 && (n = esp_http_client_read(client, resp + got, sizeof(resp) - 1 - got)) > 0)
        got += n;
      resp[got] = 0;
      // {"response_code":0}: 0 is success
      const char *rc = strstr(resp, "\"response_code\"");
      int code = -1;
      if (rc != nullptr && (rc = strchr(rc, ':')) != nullptr)
        code = atoi(rc + 1);
      ok = status == 200 && code == 0;
      if (!ok)
        ESP_LOGW(TAG, "%s: HTTP %d, response_code %d", path, status, code);
    }
  } else {
    ESP_LOGW(TAG, "%s: %s", path, esp_err_to_name(err));
  }
  esp_http_client_cleanup(client);
  return ok;
}

bool MusicCastLinkMediaSource::start_distribution_() {
  uint8_t rnd[16];
  esp_fill_random(rnd, sizeof(rnd));
  for (int i = 0; i < 16; i++)
    snprintf(this->group_id_ + 2 * i, 3, "%02x", rnd[i]);

  char body[192];
  snprintf(body, sizeof(body), R"({"group_id":"%s","zone":["%s"],"type":"add","client_list":["%s"]})",
           this->group_id_, this->zone_.c_str(), this->local_ip_);
  if (!this->yxc_("dist/setServerInfo", body))
    return false;
  // Must be a GET with ?num=; a POST with a JSON body returns response_code 4.
  if (!this->yxc_("dist/startDistribution?num=1", nullptr))
    return false;
  ESP_LOGI(TAG, "Group formed on %s, this device %s; waiting for the hello", this->master_.c_str(), this->local_ip_);
  return true;
}

void MusicCastLinkMediaSource::stop_distribution_() {
  if (this->group_id_[0] == 0)
    return;
  char body[192];
  this->yxc_("dist/stopDistribution?num=9", nullptr);
  snprintf(body, sizeof(body), R"({"group_id":"%s","zone":["%s"],"type":"remove","client_list":["%s"]})",
           this->group_id_, this->zone_.c_str(), this->local_ip_);
  this->yxc_("dist/setServerInfo", body);
  // Without this the master stays "role: server" with an empty client list.
  this->yxc_("dist/setServerInfo", R"({"group_id":""})");
  this->group_id_[0] = 0;
}

void MusicCastLinkMediaSource::receive_loop_() {
  int64_t started = now_ms();
  int64_t last_audio = 0;
  bool warned = false;
  int maxfd = std::max(this->ctrl_sock_, std::max(this->data_sock_, this->timing_sock_));

  while (!this->stop_) {
    fd_set fds;
    FD_ZERO(&fds);
    FD_SET(this->ctrl_sock_, &fds);
    FD_SET(this->data_sock_, &fds);
    FD_SET(this->timing_sock_, &fds);
    struct timeval tv {
      0, 100000
    };
    int r = lwip_select(maxfd + 1, &fds, nullptr, nullptr, &tv);
    if (r < 0) {
      ESP_LOGE(TAG, "select failed: %d", errno);
      break;
    }

    if (r > 0 && FD_ISSET(this->ctrl_sock_, &fds)) {
      struct sockaddr_in from {};
      socklen_t from_len = sizeof(from);
      int n = lwip_recvfrom(this->ctrl_sock_, this->rx_buf_, MAX_DATAGRAM, 0, reinterpret_cast<struct sockaddr *>(&from),
                            &from_len);
      // Reply from this socket to the hello's (ephemeral) source port.
      if (n > 0 && from.sin_addr.s_addr == this->master_addr_ &&
          make_hello_reply(this->rx_buf_, size_t(n), this->mac_, this->local_ip_bytes_)) {
        lwip_sendto(this->ctrl_sock_, this->rx_buf_, n, 0, reinterpret_cast<struct sockaddr *>(&from), from_len);
        ESP_LOGI(TAG, "Answered the master's hello");
      }
    }

    if (r > 0 && FD_ISSET(this->data_sock_, &fds)) {
      struct sockaddr_in from {};
      socklen_t from_len = sizeof(from);
      int n = lwip_recvfrom(this->data_sock_, this->rx_buf_, MAX_DATAGRAM, 0, reinterpret_cast<struct sockaddr *>(&from),
                            &from_len);
      if (n > 0 && from.sin_addr.s_addr == this->master_addr_ && this->assembler_->feed(this->rx_buf_, size_t(n))) {
        if (last_audio == 0)
          ESP_LOGI(TAG, "Receiving audio");
        last_audio = now_ms();
        const std::vector<uint8_t> &block = this->assembler_->block();
        if (!this->paused_) {
          void *item = nullptr;
          if (xRingbufferSendAcquire(this->ring_, &item, block.size() + 1, 0) == pdTRUE) {
            auto *p = static_cast<uint8_t *>(item);
            p[0] = this->assembler_->block_type();
            memcpy(p + 1, block.data(), block.size());
            xRingbufferSendComplete(this->ring_, item);
          } else {
            this->overflows_++;
          }
        }
      }
    }

    if (r > 0 && FD_ISSET(this->timing_sock_, &fds)) {
      // 40-byte clock packets; not decoded yet, so there's no drift correction.
      lwip_recv(this->timing_sock_, this->rx_buf_, MAX_DATAGRAM, 0);
    }

    if (!warned && last_audio == 0 && now_ms() - started > NO_AUDIO_WARN_MS) {
      ESP_LOGW(TAG, "No audio from %s yet. Link only carries HDMI and analog inputs, not network sources",
               this->master_.c_str());
      warned = true;
    }
  }
}

// ---------------------------------------------------------------- decode task

void MusicCastLinkMediaSource::decode_task_(void *arg) {
  auto *self = static_cast<MusicCastLinkMediaSource *>(arg);
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    self->run_decoder_();
    self->decode_busy_ = false;
  }
}

void MusicCastLinkMediaSource::flush_ring_() {
  size_t size;
  void *item;
  while ((item = xRingbufferReceive(this->ring_, &size, 0)) != nullptr)
    vRingbufferReturnItem(this->ring_, item);
}

void MusicCastLinkMediaSource::run_decoder_() {
  this->flush_ring_();
  bool buffering = true;
  uint32_t logged_errors = 0;

  while (!this->stop_) {
    if (this->paused_) {
      this->flush_ring_();
      buffering = true;
      vTaskDelay(pdMS_TO_TICKS(20));
      continue;
    }
    UBaseType_t waiting = 0;
    vRingbufferGetInfo(this->ring_, nullptr, nullptr, nullptr, nullptr, &waiting);
    if (buffering) {
      // Build a cushion against network jitter before feeding the speaker.
      if (waiting < this->prebuffer_blocks_) {
        vTaskDelay(pdMS_TO_TICKS(10));
        continue;
      }
      buffering = false;
    }

    size_t size = 0;
    auto *item = static_cast<uint8_t *>(xRingbufferReceive(this->ring_, &size, pdMS_TO_TICKS(100)));
    if (item == nullptr) {
      this->underruns_++;
      buffering = true;
      continue;
    }
    if (waiting > this->max_buffer_blocks_) {
      // The master's clock is ahead of ours and the backlog keeps growing: skip a block.
      vRingbufferReturnItem(this->ring_, item);
      this->overflows_++;
      continue;
    }

    DecodedFormat fmt;
    const char *error = nullptr;
    int frames = size > 1 ? this->decoder_.decode(item[0], item + 1, size - 1, this->pcm_, fmt, &error) : -1;
    vRingbufferReturnItem(this->ring_, item);
    if (frames <= 0) {
      if (this->decode_errors_++ < 5 || ++logged_errors % 100 == 0)
        ESP_LOGW(TAG, "Dropped a block: %s", error != nullptr && *error ? error : "empty");
      continue;
    }

    audio::AudioStreamInfo info(16, 2, fmt.sample_rate);
    const auto *data = reinterpret_cast<const uint8_t *>(this->pcm_);
    size_t len = size_t(frames) * 4, off = 0;
    while (off < len && !this->stop_ && !this->paused_)
      off += this->write_output(data + off, len - off, WRITE_TIMEOUT_MS, info);
  }
  this->flush_ring_();
}

}  // namespace esphome::musiccast_link

#endif  // USE_ESP32
