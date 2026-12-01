#include <gtest/gtest.h>

#include "esphome/components/receiver_identity/receiver_command.h"

namespace esphome::receiver_identity::testing {

static const char *const KEY = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJ0123_-6";

TEST(ReceiverCommand, Key) {
  std::string key, url;
  ASSERT_EQ(parse_key(std::string(KEY) + " https://wgc-flights.control-j.com", key, url), nullptr);
  EXPECT_EQ(key, KEY);
  EXPECT_EQ(url, "https://wgc-flights.control-j.com");
  ASSERT_EQ(parse_key(std::string(KEY) + " http://192.168.1.131:8787", key, url), nullptr);
  EXPECT_EQ(url, "http://192.168.1.131:8787");
}

TEST(ReceiverCommand, KeyRejects) {
  std::string key = "old", url = "old";
  EXPECT_NE(parse_key(KEY, key, url), nullptr);
  EXPECT_NE(parse_key(std::string(KEY) + "x https://a.b", key, url), nullptr);
  EXPECT_NE(parse_key(std::string(KEY).replace(0, 1, "+") + " https://a.b", key, url), nullptr);
  EXPECT_NE(parse_key(std::string(KEY) + " https://a.b/", key, url), nullptr);
  EXPECT_NE(parse_key(std::string(KEY) + " ftp://a.b", key, url), nullptr);
  EXPECT_NE(parse_key(std::string(KEY) + " https://", key, url), nullptr);
  EXPECT_NE(parse_key(std::string(KEY) + " https://a\"b", key, url), nullptr);
  EXPECT_NE(parse_key(std::string(KEY) + " https://" + std::string(113, 'a'), key, url), nullptr);
  EXPECT_NE(parse_key(std::string(KEY) + " https://a.b x", key, url), nullptr);
  EXPECT_EQ(key, "old");
  EXPECT_EQ(url, "old");
}

TEST(ReceiverCommand, UrlOfTheLongestLength) {
  EXPECT_TRUE(valid_url("https://" + std::string(112, 'a')));
  EXPECT_FALSE(valid_url(""));
}

TEST(ReceiverCommand, WifiAdd) {
  int priority;
  std::string ssid, password;
  ASSERT_EQ(parse_wifi_add("10 574743 7365637265743132", priority, ssid, password), nullptr);
  EXPECT_EQ(priority, 10);
  EXPECT_EQ(ssid, "WGC");
  EXPECT_EQ(password, "secret12");
  ASSERT_EQ(parse_wifi_add("-127 4F70656E -", priority, ssid, password), nullptr);
  EXPECT_EQ(priority, -127);
  EXPECT_EQ(ssid, "Open");
  EXPECT_EQ(password, "");
}

TEST(ReceiverCommand, WifiAddRejects) {
  int priority = 1;
  std::string ssid = "old", password = "old";
  EXPECT_NE(parse_wifi_add("10 574743", priority, ssid, password), nullptr);
  EXPECT_NE(parse_wifi_add("128 574743 -", priority, ssid, password), nullptr);
  EXPECT_NE(parse_wifi_add("1x 574743 -", priority, ssid, password), nullptr);
  EXPECT_NE(parse_wifi_add("10 57474 -", priority, ssid, password), nullptr);
  EXPECT_NE(parse_wifi_add("10 5747GG -", priority, ssid, password), nullptr);
  EXPECT_NE(parse_wifi_add("10 - -", priority, ssid, password), nullptr);
  EXPECT_NE(parse_wifi_add("10 574743 736", priority, ssid, password), nullptr);
  EXPECT_NE(parse_wifi_add("10 574743 - x", priority, ssid, password), nullptr);
  EXPECT_EQ(priority, 1);
  EXPECT_EQ(ssid, "old");
}

TEST(ReceiverCommand, IdLine) {
  EXPECT_EQ(id_line("glider-receiver", 7, true, "https://a.b", "AA:BB", 3),
            "ID {\"project\":\"glider-receiver\",\"build\":7,\"set\":true,\"url\":\"https://a.b\",\"mac\":\"AA:BB\","
            "\"networks\":3}\r\n");
  EXPECT_EQ(id_line("glider-receiver", 7, false, "", "AA:BB", 0),
            "ID {\"project\":\"glider-receiver\",\"build\":7,\"set\":false,\"url\":\"\",\"mac\":\"AA:BB\","
            "\"networks\":0}\r\n");
}

}  // namespace esphome::receiver_identity::testing
