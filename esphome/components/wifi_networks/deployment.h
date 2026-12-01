#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace esphome::wifi_networks {

/// The most networks a deployment's list holds
static constexpr size_t DEPLOYMENT_MAX = 8;
static constexpr size_t DEPLOYMENT_SSID_SIZE = 33;
static constexpr size_t DEPLOYMENT_PASSWORD_SIZE = 64;
/// An ISO 8601 UTC time such as "2026-12-01T01:23:45Z", with room for fractional seconds
static constexpr size_t DEPLOYMENT_UPDATED_SIZE = 32;
static constexpr int DEPLOYMENT_DEFAULT_PRIORITY = 10;

/// A network from the deployment's list in the Worker; a higher priority is tried first.
struct DeploymentNetwork {
  char ssid[DEPLOYMENT_SSID_SIZE];
  char password[DEPLOYMENT_PASSWORD_SIZE];
  int8_t priority;
};

/// The deployment's networks, with the time the list was last changed ("" for never, or set over serial).
struct DeploymentList {
  uint8_t count;
  DeploymentNetwork networks[DEPLOYMENT_MAX];
  char updated[DEPLOYMENT_UPDATED_SIZE];
};

/// 1 to 32 bytes with no control characters
inline bool valid_deployment_ssid(const char *ssid, size_t length) {
  if (length == 0 || length >= DEPLOYMENT_SSID_SIZE)
    return false;
  for (size_t i = 0; i != length; i++) {
    const auto c = static_cast<unsigned char>(ssid[i]);
    if (c < 0x20 || c == 0x7F)
      return false;
  }
  return true;
}

/// Empty for an open network, or 8 to 63 printable ASCII characters
inline bool valid_deployment_password(const char *password, size_t length) {
  if (length == 0)
    return true;
  if (length < 8 || length >= DEPLOYMENT_PASSWORD_SIZE)
    return false;
  for (size_t i = 0; i != length; i++) {
    const auto c = static_cast<unsigned char>(password[i]);
    if (c < 0x20 || c > 0x7E)
      return false;
  }
  return true;
}

/// Appends a network to the list. Returns nullptr, or the reason it is refused.
inline const char *add_deployment_network(DeploymentList &list, const char *ssid, size_t ssid_length,
                                          const char *password, size_t password_length, int priority) {
  if (list.count >= DEPLOYMENT_MAX)
    return "the list is full";
  if (!valid_deployment_ssid(ssid, ssid_length))
    return "the SSID must be 1 to 32 bytes";
  if (!valid_deployment_password(password, password_length))
    return "the password must be empty or 8 to 63 printable characters";
  if (priority < -127 || priority > 127)
    return "the priority must be -127 to 127";
  DeploymentNetwork &network = list.networks[list.count++];
  network = {};
  memcpy(network.ssid, ssid, ssid_length);
  memcpy(network.password, password, password_length);
  network.priority = static_cast<int8_t>(priority);
  return nullptr;
}

/// Sets the list's stamp; false if it does not fit.
inline bool set_deployment_updated(DeploymentList &list, const char *updated) {
  const size_t length = strlen(updated);
  if (length >= DEPLOYMENT_UPDATED_SIZE)
    return false;
  memcpy(list.updated, updated, length + 1);
  return true;
}

/// ISO 8601 UTC times sort as strings
inline bool deployment_is_newer(const char *candidate, const char *held) { return strcmp(candidate, held) > 0; }

}  // namespace esphome::wifi_networks
