// Bench only: fetches a URL to a file on the card, in a task of its own.
#pragma once
#include <cstdio>
#include <string>
#include <esp_crt_bundle.h>
#include <esp_http_client.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "esphome/core/log.h"

struct FetchJob {
  std::string url, path;
};

struct FetchOutput {
  FILE *file;
  bool written;
};

inline esp_err_t fetch_on_event(esp_http_client_event_t *event) {
  auto *output = static_cast<FetchOutput *>(event->user_data);
  if (event->event_id == HTTP_EVENT_ON_DATA && output->written &&
      fwrite(event->data, 1, event->data_len, output->file) != static_cast<size_t>(event->data_len))
    output->written = false;
  return ESP_OK;
}

inline void fetch_task(void *arg) {
  auto *job = static_cast<FetchJob *>(arg);
  const std::string temp = job->path + ".tmp";
  FetchOutput output{fopen(temp.c_str(), "wb"), true};
  bool good = false;
  int status = 0;
  if (output.file != nullptr) {
    esp_http_client_config_t config{};
    config.url = job->url.c_str();
    config.event_handler = fetch_on_event;
    config.user_data = &output;
    config.timeout_ms = 30000;
    config.crt_bundle_attach = esp_crt_bundle_attach;
    esp_http_client_handle_t client = esp_http_client_init(&config);
    good = esp_http_client_perform(client) == ESP_OK;
    status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    // A short write or a failed close leaves a truncated file, which must not replace the old one
    good = fclose(output.file) == 0 && output.written && good;
  }
  if (good && status == 200) {
    remove(job->path.c_str());
    good = rename(temp.c_str(), job->path.c_str()) == 0;
    // The logger's own function, as the log macros can't be used in a header
    esphome::esp_log_printf_(ESPHOME_LOG_LEVEL_INFO, "fetch", __LINE__, ESPHOME_LOG_FORMAT("%s: %s"), job->path.c_str(),
                             good ? LOG_STR_LITERAL("written") : LOG_STR_LITERAL("rename failed"));
  } else {
    remove(temp.c_str());
    esphome::esp_log_printf_(ESPHOME_LOG_LEVEL_WARN, "fetch", __LINE__, ESPHOME_LOG_FORMAT("%s: failed, HTTP %d%s"),
                             job->path.c_str(), status, output.written ? "" : LOG_STR_LITERAL(", write error"));
  }
  delete job;
  vTaskDelete(nullptr);
}

inline void fetch_file(const std::string &url, const std::string &path) {
  xTaskCreate(fetch_task, "fetch", 8192, new FetchJob{url, path}, 2, nullptr);
}
