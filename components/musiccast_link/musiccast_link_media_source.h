#pragma once

#include "esphome/core/defines.h"

#ifdef USE_ESP32

#include "esphome/components/audio/audio.h"
#include "esphome/components/media_source/media_source.h"
#include "esphome/core/component.h"

#include "link_decoder.h"
#include "link_protocol.h"

#include <freertos/FreeRTOS.h>
#include <freertos/ringbuf.h>
#include <freertos/task.h>

#include <atomic>
#include <memory>
#include <string>

namespace esphome::musiccast_link {

/// Receives a Yamaha MusicCast Link stream and plays it on a media player's pipeline.
///
/// URI: musiccast-link://<master>[/<zone>]  e.g. musiccast-link://192.168.1.40/zone2
/// Playing it makes <master> a Link group server with this device as its only
/// client; stopping it dissolves the group. Only HDMI and analog inputs are
/// distributed by the master.
class MusicCastLinkMediaSource final : public Component, public media_source::MediaSource {
 public:
  void setup() override;
  void loop() override;
  void dump_config() override;
  void on_shutdown() override;
  bool teardown() override;
  float get_setup_priority() const override { return setup_priority::AFTER_CONNECTION; }

  void set_secret(const char *secret) { this->secret_ = reinterpret_cast<const uint8_t *>(secret); }
  void set_task_stack_in_psram(bool v) { this->task_stack_in_psram_ = v; }
  void set_prebuffer_blocks(uint8_t v) { this->prebuffer_blocks_ = v; }
  void set_max_buffer_blocks(uint8_t v) { this->max_buffer_blocks_ = v; }

  // MediaSource
  bool play_uri(const std::string &uri) override;
  void handle_command(media_source::MediaSourceCommand command) override;
  bool can_handle(const std::string &uri) const override;

 protected:
  static void net_task_(void *arg);
  static void decode_task_(void *arg);
  void run_session_();
  void run_decoder_();
  bool start_distribution_();
  void stop_distribution_();
  bool yxc_(const char *path, const char *body);
  bool open_sockets_();
  void close_sockets_();
  void receive_loop_();
  void flush_ring_();
  bool create_task_(TaskFunction_t fn, const char *name, uint32_t stack, UBaseType_t prio, TaskHandle_t *handle);

  const uint8_t *secret_{nullptr};
  bool secret_ok_{false};
  bool task_stack_in_psram_{false};
  uint8_t prebuffer_blocks_{6};    // ~128 ms at 48 kHz before playback starts or resumes
  uint8_t max_buffer_blocks_{24};  // above this, drop a block (master clock running ahead)

  // Set on the main loop in play_uri() before the tasks are notified; read-only while a session runs.
  std::string master_;
  std::string zone_{"main"};
  char group_id_[33]{};
  char local_ip_[16]{};
  uint8_t local_ip_bytes_[4]{};
  uint8_t mac_[6]{};
  uint32_t master_addr_{0};  // network byte order

  TaskHandle_t net_task_handle_{nullptr};
  TaskHandle_t decode_task_handle_{nullptr};
  RingbufHandle_t ring_{nullptr};
  int ctrl_sock_{-1};
  int data_sock_{-1};
  int timing_sock_{-1};

  std::unique_ptr<LinkAssembler> assembler_;
  LinkDecoder decoder_;
  int16_t *pcm_{nullptr};
  uint8_t *rx_buf_{nullptr};

  // Main loop <-> tasks
  std::atomic<bool> stop_{false};
  std::atomic<bool> paused_{false};
  std::atomic<bool> net_busy_{false};
  std::atomic<bool> decode_busy_{false};
  std::atomic<bool> started_{false};
  std::atomic<bool> failed_{false};
  std::atomic<uint32_t> overflows_{0};
  std::atomic<uint32_t> underruns_{0};
  std::atomic<uint32_t> decode_errors_{0};
  bool session_{false};
};

}  // namespace esphome::musiccast_link

#endif  // USE_ESP32
