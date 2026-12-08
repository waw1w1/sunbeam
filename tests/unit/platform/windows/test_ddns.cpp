/**
 * @file tests/unit/platform/windows/test_ddns.cpp
 * @brief Exercise the ddns-go adapter without modifying real DNS records.
 */

// test includes
#include "../../../tests_common.h"

#ifdef _WIN32
  // local includes
  #include <src/platform/windows/ddns.h>

namespace {
  /** @brief Return a valid UI submission with disposable credentials. */
  nlohmann::json profile_settings() {
    return nlohmann::json::parse(R"({
      "enabled":true,"interval":300,"cache":5,"resolver":"2606:4700:4700::1111",
      "dnsconf":[{
        "name":"home","ttl":600,"dns":{"name":"alidns","id":"test-id","secret":"test-secret"},
        "ipv4":{"enable":true,"gettype":"url","url":"https://4.ipw.cn","domains":["play.example.org"]},
        "ipv6":{"enable":true,"gettype":"netInterface","netinterface":"Ethernet","domains":["play.example.org"]}
      }]
    })");
  }
}  // namespace

TEST(DdnsTest, RetainsKeysOnlyForTheSameProviderAndSlot) {
  const auto saved = ddns::normalize(profile_settings(), {});
  auto ui = ddns::redact(saved);
  EXPECT_EQ(ui.dump().find("test-secret"), std::string::npos);
  EXPECT_EQ(ui.dump().find("test-id"), std::string::npos);
  EXPECT_EQ(ddns::normalize(ui, saved), saved);
  ui["dnsconf"][0]["dns"]["name"] = "cloudflare";
  EXPECT_THROW(ddns::normalize(ui, saved), std::invalid_argument);
  ui["dnsconf"][0]["dns"]["secret"] = "replacement";
  EXPECT_EQ(ddns::normalize(ui, saved)["dnsconf"][0]["dns"]["id"], "");
}

TEST(DdnsTest, FiltersUntrustedWorkerOptions) {
  auto input = profile_settings();
  input["webhook"] = {{"webhookurl", "http://localhost/"}};
  auto &ip = input["dnsconf"][0]["ipv4"];
  ip["cmd"] = "untrusted";
  auto clean = ddns::normalize(input, {});
  EXPECT_FALSE(clean.contains("webhook"));
  EXPECT_FALSE(clean["dnsconf"][0]["ipv4"].contains("cmd"));
  ip["gettype"] = "cmd";
  EXPECT_THROW(ddns::normalize(input, {}), std::invalid_argument);
  ip["gettype"] = "url";
  ip["url"] = "http://localhost/";
  EXPECT_THROW(ddns::normalize(input, {}), std::invalid_argument);
}

TEST(DdnsTest, RejectsInvalidRecordsAndCommandLineValues) {
  for (const auto *host : {"", "a..example.org", "-bad.example.org", "localhost", "a.b?x=1", "http://a.b"}) {
    auto input = profile_settings();
    input["dnsconf"][0]["ipv4"]["domains"] = {host};
    EXPECT_THROW(ddns::normalize(input, {}), std::invalid_argument);
  }
  auto input = profile_settings();
  input["resolver"] = "1.1.1.1 -u";
  EXPECT_THROW(ddns::normalize(input, {}), std::invalid_argument);
  input["resolver"] = "1.1.1.1";
  input["interval"] = 0;
  EXPECT_THROW(ddns::normalize(input, {}), std::invalid_argument);
  input["interval"] = 300;
  input["dnsconf"][0]["dns"]["name"] = "callback";
  EXPECT_THROW(ddns::normalize(input, {}), std::invalid_argument);
  input["dnsconf"] = nlohmann::json::array();
  EXPECT_THROW(ddns::normalize(input, {}), std::invalid_argument);
  input["enabled"] = false;
  input["on_change"] = false;
  EXPECT_EQ(ddns::normalize(input, {}), input);
}

TEST(DdnsTest, SupportsMultipleIndependentProfiles) {
  auto input = profile_settings();
  auto second = input["dnsconf"][0];
  second["ipv4"]["domains"] = {"*.example.org", "another.example.org"};
  second["dns"]["secret"] = "second";
  input["dnsconf"].push_back(second);
  auto saved = ddns::normalize(input, {});
  auto ui = ddns::redact(saved);
  ui["dnsconf"].erase(0);
  EXPECT_EQ(ddns::normalize(ui, saved)["dnsconf"][0], saved["dnsconf"][1]);
}

TEST(DdnsTest, MigratesOnlyAdapterSourcesAndKeepsExplicitOptOut) {
  auto input = profile_settings();
  EXPECT_EQ(ddns::normalize(input, {})["on_change"], false);
  input["dnsconf"][0]["ipv4"]["enable"] = false;
  EXPECT_EQ(ddns::normalize(input, {})["on_change"], true);
  input["on_change"] = false;
  EXPECT_EQ(ddns::normalize(input, {})["on_change"], false);
}

TEST(DdnsTest, CapsRetryDelay) {
  EXPECT_EQ(ddns::retry_delay(0).count(), 5);
  EXPECT_EQ(ddns::retry_delay(1).count(), 15);
  EXPECT_EQ(ddns::retry_delay(2).count(), 60);
  EXPECT_EQ(ddns::retry_delay(1000).count(), 300);
}
#endif
