#pragma once

#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

namespace esphome::tracker_identity {

/// As the LoRa address registry allows: letters, digits and hyphens
static constexpr size_t REGISTRATION_SIZE = 16;
static constexpr size_t KEY_SIZE = 32;

/// The largest 24-bit aircraft address
static constexpr uint32_t MAX_FLARM_ADDRESS = 0xFFFFFE;

/**
 * A club identity has a LoRa address and key. A FLARM-only identity has neither (address 0): it gives only the
 * address sent on FLARM, with the registration, which may be empty, for the Bluetooth name.
 */
struct Identity {
  uint16_t address{0};
  uint8_t key[KEY_SIZE]{};
  char registration[REGISTRATION_SIZE + 1]{};
  /// The ICAO address sent on FLARM; 0 to take it from the registration
  uint32_t flarm_address{0};

  bool is_club() const { return this->address != 0; }
};

/// True for 1 to 16 letters, digits and hyphens
inline bool valid_registration(const std::string &registration) {
  const size_t length = registration.size();
  bool ok = length != 0 && length <= REGISTRATION_SIZE;
  for (size_t i = 0; i != length && ok; i++)
    ok = isalnum(static_cast<unsigned char>(registration[i])) || registration[i] == '-';
  return ok;
}

inline void copy_registration(const std::string &registration, Identity &identity) {
  for (size_t i = 0; i != registration.size(); i++)
    identity.registration[i] = char(toupper(static_cast<unsigned char>(registration[i])));
}

inline int hex_digit(char c) {
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'a' && c <= 'f')
    return c - 'a' + 10;
  if (c >= 'A' && c <= 'F')
    return c - 'A' + 10;
  return -1;
}

/// Splits \p args on spaces into at most \p size words; returns the count, or size + 1 if there are more
inline size_t split_words(const std::string &args, std::string *words, size_t size) {
  size_t count = 0;
  for (size_t i = 0; i < args.size();) {
    if (args[i] == ' ') {
      i++;
      continue;
    }
    const size_t space = args.find(' ', i);
    const size_t stop = space == std::string::npos ? args.size() : space;
    if (count == size)
      return size + 1;
    words[count++] = args.substr(i, stop - i);
    i = stop;
  }
  return count;
}

/// Parses the arguments of "SET <registration> <address in hex> <64 hex digits of key>" into \p identity. Returns
/// nullptr on success, or the reason to answer with.
inline const char *parse_set(const std::string &args, Identity &identity) {
  std::string words[3];
  if (split_words(args, words, 3) != 3)
    return "usage: SET <registration> <address> <key>";
  const std::string &registration = words[0], &address_text = words[1], &key_text = words[2];
  if (!valid_registration(registration))
    return "the registration must be 1 to 16 letters, digits and hyphens";
  if (address_text.empty() || address_text.size() > 4)
    return "the address must be 0001 to FFFE in hex";
  uint32_t address = 0;
  for (char c : address_text) {
    const int digit = hex_digit(c);
    if (digit < 0)
      return "the address must be 0001 to FFFE in hex";
    address = address << 4 | unsigned(digit);
  }
  if (address == 0 || address >= 0xFFFF)
    return "the address must be 0001 to FFFE in hex";
  if (key_text.size() != KEY_SIZE * 2)
    return "the key must be 64 hex digits";
  Identity parsed;
  for (size_t i = 0; i != KEY_SIZE; i++) {
    const int high = hex_digit(key_text[2 * i]), low = hex_digit(key_text[2 * i + 1]);
    if (high < 0 || low < 0)
      return "the key must be 64 hex digits";
    parsed.key[i] = uint8_t(high << 4 | low);
  }
  parsed.address = uint16_t(address);
  copy_registration(registration, parsed);
  identity = parsed;
  return nullptr;
}

/// Parses the arguments of "FLARM <address, 6 hex digits> [<registration>]" into a FLARM-only \p identity. Returns
/// nullptr on success, or the reason to answer with.
inline const char *parse_flarm(const std::string &args, Identity &identity) {
  std::string words[2];
  const size_t count = split_words(args, words, 2);
  if (count < 1 || count > 2)
    return "usage: FLARM <address> [<registration>]";
  const std::string &address_text = words[0], &registration = words[1];
  uint32_t address = 0;
  bool ok = address_text.size() == 6;
  for (size_t i = 0; i != address_text.size() && ok; i++) {
    const int digit = hex_digit(address_text[i]);
    ok = digit >= 0;
    address = address << 4 | unsigned(digit);
  }
  if (!ok || address == 0 || address > MAX_FLARM_ADDRESS)
    return "the address must be 000001 to FFFFFE in hex";
  if (count == 2 && !valid_registration(registration))
    return "the registration must be 1 to 16 letters, digits and hyphens";
  Identity parsed;
  parsed.flarm_address = address;
  copy_registration(registration, parsed);
  identity = parsed;
  return nullptr;
}

/// Parses the argument of "FLARMTX ON" or "FLARMTX OFF"; false if it is neither
inline bool parse_flarm_tx(const std::string &args, bool &enabled) {
  if (args == "ON" || args == "OFF") {
    enabled = args == "ON";
    return true;
  }
  return false;
}

/// The answer to "ID", with the address sent on FLARM (0 without FLARM). "set" is true for a club identity, and
/// "flarm_only" for a FLARM-only one. "flarm_tx", for a tracker that can send FLARM, is whether sending is turned on;
/// \p flarm_tx is negative for one that can't. The registration is only letters, digits and hyphens, so it needs no
/// escaping.
inline std::string id_line(const char *project, uint32_t build, const Identity *identity, const char *mac,
                           uint32_t flarm, int flarm_tx = -1) {
  char line[260];
  const bool club = identity != nullptr && identity->is_club();
  snprintf(line, sizeof(line),
           "ID {\"project\":\"%s\",\"build\":%lu,\"set\":%s,\"flarm_only\":%s,\"address\":%u,\"registration\":\"%s\","
           "\"mac\":\"%s\",\"flarm\":%lu%s}\r\n",
           project, (unsigned long) build, club ? "true" : "false", identity != nullptr && !club ? "true" : "false",
           club ? unsigned(identity->address) : 0u, identity != nullptr ? identity->registration : "", mac,
           (unsigned long) flarm,
           flarm_tx < 0 ? ""
           : flarm_tx   ? ",\"flarm_tx\":true"
                        : ",\"flarm_tx\":false");
  return line;
}

}  // namespace esphome::tracker_identity
