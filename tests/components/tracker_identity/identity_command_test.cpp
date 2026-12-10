#include <gtest/gtest.h>

#include <cstring>

#include "esphome/components/tracker_identity/identity_command.h"

namespace esphome::tracker_identity::testing {

static const char *const KEY = "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f";

TEST(IdentityCommand, Set) {
  Identity identity;
  ASSERT_EQ(parse_set(std::string("vh-gew 1234 ") + KEY, identity), nullptr);
  EXPECT_TRUE(identity.is_club());
  EXPECT_EQ(identity.address, 0x1234);
  EXPECT_EQ(identity.flarm_address, 0u);
  EXPECT_STREQ(identity.registration, "VH-GEW");
  EXPECT_EQ(identity.key[31], 0x1F);
}

TEST(IdentityCommand, SetRejects) {
  Identity identity;
  EXPECT_NE(parse_set("VH-GEW 1234", identity), nullptr);
  EXPECT_NE(parse_set(std::string("VH-GEW 0 ") + KEY, identity), nullptr);
  EXPECT_NE(parse_set(std::string("VH_GEW 1234 ") + KEY, identity), nullptr);
  EXPECT_NE(parse_set(std::string("VH-GEW 1234 ") + KEY + " x", identity), nullptr);
}

TEST(IdentityCommand, Flarm) {
  Identity identity;
  ASSERT_EQ(parse_flarm("7c1fd7 vh-gkp", identity), nullptr);
  EXPECT_FALSE(identity.is_club());
  EXPECT_EQ(identity.flarm_address, 0x7C1FD7u);
  EXPECT_STREQ(identity.registration, "VH-GKP");
  ASSERT_EQ(parse_flarm("ABCDEF", identity), nullptr);
  EXPECT_EQ(identity.flarm_address, 0xABCDEFu);
  EXPECT_STREQ(identity.registration, "");
}

TEST(IdentityCommand, FlarmRejects) {
  Identity identity;
  EXPECT_NE(parse_flarm("", identity), nullptr);
  EXPECT_NE(parse_flarm("12345", identity), nullptr);
  EXPECT_NE(parse_flarm("1234567", identity), nullptr);
  EXPECT_NE(parse_flarm("000000", identity), nullptr);
  EXPECT_NE(parse_flarm("FFFFFF", identity), nullptr);
  EXPECT_NE(parse_flarm("12345G", identity), nullptr);
  EXPECT_NE(parse_flarm("123456 VH_GKP", identity), nullptr);
  EXPECT_NE(parse_flarm("123456 VH-GKP x", identity), nullptr);
}

TEST(IdentityCommand, IdLine) {
  Identity club;
  ASSERT_EQ(parse_set(std::string("VH-GEW 1234 ") + KEY, club), nullptr);
  EXPECT_EQ(id_line("glider-htit", 7, &club, "AA", 0x7C1A2B),
            "ID {\"project\":\"glider-htit\",\"build\":7,\"set\":true,\"flarm_only\":false,\"address\":4660,"
            "\"registration\":\"VH-GEW\",\"mac\":\"AA\",\"flarm\":8133163}\r\n");
  Identity flarm;
  ASSERT_EQ(parse_flarm("7C1FD7 VH-GKP", flarm), nullptr);
  EXPECT_EQ(id_line("glider-htit", 7, &flarm, "AA", 0x7C1FD7),
            "ID {\"project\":\"glider-htit\",\"build\":7,\"set\":false,\"flarm_only\":true,\"address\":0,"
            "\"registration\":\"VH-GKP\",\"mac\":\"AA\",\"flarm\":8134615}\r\n");
  EXPECT_EQ(id_line("glider-htit", 7, nullptr, "AA", 0),
            "ID {\"project\":\"glider-htit\",\"build\":7,\"set\":false,\"flarm_only\":false,\"address\":0,"
            "\"registration\":\"\",\"mac\":\"AA\",\"flarm\":0}\r\n");
  EXPECT_EQ(id_line("glider-htit", 7, nullptr, "AA", 0xAABBCC, 0),
            "ID {\"project\":\"glider-htit\",\"build\":7,\"set\":false,\"flarm_only\":false,\"address\":0,"
            "\"registration\":\"\",\"mac\":\"AA\",\"flarm\":11189196,\"flarm_tx\":false}\r\n");
}

TEST(IdentityCommand, FlarmTx) {
  bool enabled = false;
  ASSERT_TRUE(parse_flarm_tx("ON", enabled));
  EXPECT_TRUE(enabled);
  ASSERT_TRUE(parse_flarm_tx("OFF", enabled));
  EXPECT_FALSE(enabled);
  EXPECT_FALSE(parse_flarm_tx("on", enabled));
  EXPECT_FALSE(parse_flarm_tx("", enabled));
}

}  // namespace esphome::tracker_identity::testing
