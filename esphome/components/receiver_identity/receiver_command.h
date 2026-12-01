#pragma once

#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>

namespace esphome::receiver_identity {

/// The secret of a receiver's device key in the Worker
static constexpr size_t KEY_LENGTH = 43;
static constexpr size_t MAX_URL_LENGTH = 120;

/// True for exactly 43 characters of base64url
inline bool valid_key(const std::string &key) {
  if (key.size() != KEY_LENGTH)
    return false;
  for (char c : key) {
    if (!isalnum(static_cast<unsigned char>(c)) && c != '_' && c != '-')
      return false;
  }
  return true;
}

/// True for an http:// or https:// address of at most 120 printable characters, with no spaces, quotes, backslashes
/// or trailing slash
inline bool valid_url(const std::string &url) {
  if (url.empty() || url.size() > MAX_URL_LENGTH || url.back() == '/')
    return false;
  size_t start;
  if (url.starts_with("https://")) {
    start = 8;
  } else if (url.starts_with("http://")) {
    start = 7;
  } else {
    return false;
  }
  if (url.size() == start)
    return false;
  for (char c : url) {
    if (c <= ' ' || c > '~' || c == '"' || c == '\\')
      return false;
  }
  return true;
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

inline int hex_digit(char c) {
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'a' && c <= 'f')
    return c - 'a' + 10;
  if (c >= 'A' && c <= 'F')
    return c - 'A' + 10;
  return -1;
}

/// Decodes two hex digits per byte; false if \p text is not that
inline bool decode_hex(const std::string &text, std::string &out) {
  if (text.size() % 2 != 0)
    return false;
  std::string decoded;
  for (size_t i = 0; i != text.size(); i += 2) {
    const int high = hex_digit(text[i]), low = hex_digit(text[i + 1]);
    if (high < 0 || low < 0)
      return false;
    decoded += static_cast<char>(high << 4 | low);
  }
  out = std::move(decoded);
  return true;
}

/// Parses the arguments of "KEY <secret> <worker_url>". Returns nullptr on success, or the reason to answer with.
inline const char *parse_key(const std::string &args, std::string &key, std::string &url) {
  std::string words[2];
  if (split_words(args, words, 2) != 2)
    return "usage: KEY <secret> <worker_url>";
  if (!valid_key(words[0]))
    return "the secret must be 43 characters of A-Z, a-z, 0-9, _ and -";
  if (!valid_url(words[1]))
    return "the URL must start with https:// or http://, be at most 120 characters, and not end with /";
  key = words[0];
  url = words[1];
  return nullptr;
}

/// Parses the arguments of "ADD <priority> <ssid as hex> <password as hex, or - for open>" (after "WIFI "). The
/// network itself is checked as it is added to the list. Returns nullptr on success, or the reason to answer with.
inline const char *parse_wifi_add(const std::string &args, int &priority, std::string &ssid, std::string &password) {
  std::string words[3];
  if (split_words(args, words, 3) != 3)
    return "usage: WIFI ADD <priority> <ssid hex> <password hex or ->";
  const std::string &number = words[0];
  char *end = nullptr;
  const int32_t value = static_cast<int32_t>(strtol(number.c_str(), &end, 10));
  if (number.empty() || number.size() > 4 || *end != '\0' || value < -127 || value > 127)
    return "the priority must be -127 to 127";
  std::string decoded_ssid, decoded_password;
  if (!decode_hex(words[1], decoded_ssid) || decoded_ssid.empty())
    return "the SSID must be hex, two digits per byte";
  if (words[2] != "-" && (!decode_hex(words[2], decoded_password) || decoded_password.empty()))
    return "the password must be hex, two digits per byte, or - for an open network";
  priority = static_cast<int>(value);
  ssid = std::move(decoded_ssid);
  password = std::move(decoded_password);
  return nullptr;
}

/// The answer to "ID". The URL is checked by valid_url(), so it needs no escaping.
inline std::string id_line(const char *project, uint32_t build, bool set, const char *url, const char *mac,
                           size_t networks) {
  char line[320];
  snprintf(line, sizeof(line),
           "ID {\"project\":\"%s\",\"build\":%lu,\"set\":%s,\"url\":\"%s\",\"mac\":\"%s\",\"networks\":%u}\r\n",
           project, (unsigned long) build, set ? "true" : "false", url, mac, unsigned(networks));
  return line;
}

}  // namespace esphome::receiver_identity
