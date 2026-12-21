/**
 * @file test_qos_profile_config.cpp
 * @brief Unit tests for af_core.qod.qos_profiles (configurable QoS profiles).
 */

#include <gtest/gtest.h>

#include <chrono>
#include <cstdio>
#include <fstream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include <yaml-cpp/yaml.h>

#include "qod/qod_session_manager.h"
#include "qod/qod_state_manager.h"
#include "qod/qos_profile_config.h"
#include "ue_state_manager.h"

using af::qod::check_profile_durations;
using af::qod::decode_qos_profiles;
using af::qod::gbr_mismatch_with_standard_5qi;
using af::qod::is_valid_profile_name;
using af::qod::load_qos_profiles;
using af::qod::n5_fields_dropped_by_override;
using af::qod::parse_bit_rate;
using af::qod::QosProfileConfigError;

namespace {

af::qod::ConfiguredQosProfiles decode(const std::string& yaml) {
    return decode_qos_profiles(YAML::Load(yaml));
}

// Asserts that decoding fails with a QosProfileConfigError that mentions `fragment`.
void expect_error(const char* yaml, const std::string& fragment) {
    try {
        decode(yaml);
        FAIL() << "expected an error containing \"" << fragment << "\"";
    } catch (const af::qod::QosProfileConfigError& e) {
        EXPECT_NE(std::string(e.what()).find(fragment), std::string::npos) << "error was: " << e.what();
    }
}

const char* kGbrProfile = R"(
QOS_L:
  5qi: 4
  gbr: true
  priority_level: 5
  packet_delay_budget: 300
  packet_error_rate: 1e-6
  guaranteed_ul: "2 Mbps"
  guaranteed_dl: "2 Mbps"
  max_ul: "5 Mbps"
  max_dl: "5 Mbps"
  max_duration: 600
)";

// Looks a profile up in the state manager; records a failure when missing.
af::common::qod::QosProfileMapping mapping_of(af::qod::QodStateManager& state, const std::string& name) {
    const auto mapping = state.get_qos_profile_mapping(name);
    if (!mapping) {
        ADD_FAILURE() << "no mapping for QoS profile " << name;
        return {};
    }
    return *mapping;
}

// Session manager over a state manager the test can register profiles in. No PCF is
// wired, so an accepted request comes back as a session marked UNAVAILABLE, while a
// rejected profile yields no session at all.
struct SessionFixture {
    explicit SessionFixture(const af::qod::QodSessionConfig& config = {})
        : manager(std::make_shared<UeStateManager>(), state, config) {}

    std::shared_ptr<af::qod::QodStateManager> state = std::make_shared<af::qod::QodStateManager>();
    af::qod::QodSessionManager manager;

    void configure(const std::string& yaml) {
        for (const auto& [name, profile] : decode(yaml)) {
            state->register_qos_profile(name, profile.mapping);
        }
    }

    std::optional<af::common::qod::QodSession> create(const std::string& profile,
                                                      std::chrono::seconds duration = std::chrono::seconds(120)) {
        af::common::qod::CreateSessionRequest request;
        request.qos_profile = profile;
        request.duration = duration;
        request.api_consumer_id = "unit-test";
        return manager.create_session(request);
    }
};

std::string write_temp(const char* name, const std::string& content) {
    const std::string path = ::testing::TempDir() + name;
    std::ofstream(path) << content;
    return path;
}

af::common::qod::QosProfileMapping mapping(int fiveqi, bool gbr) {
    af::common::qod::QosProfileMapping m{};
    m.fiveqi = fiveqi;
    m.is_gbr = gbr;
    return m;
}

} // namespace

TEST(QosProfileBitRate, ParsesTs29571Units) {
    EXPECT_DOUBLE_EQ(parse_bit_rate("64 Kbps").value_or(-1), 64e3);
    EXPECT_DOUBLE_EQ(parse_bit_rate("1.5 Mbps").value_or(-1), 1.5e6);
    EXPECT_DOUBLE_EQ(parse_bit_rate("10 Gbps").value_or(-1), 10e9);
    EXPECT_DOUBLE_EQ(parse_bit_rate("100 bps").value_or(-1), 100.0);
}

TEST(QosProfileBitRate, RejectsMalformedRates) {
    EXPECT_FALSE(parse_bit_rate("10Mbps"));  // missing space
    EXPECT_FALSE(parse_bit_rate("10 mbps")); // wrong case
    EXPECT_FALSE(parse_bit_rate("10 MB/s"));
    EXPECT_FALSE(parse_bit_rate("fast"));
    EXPECT_FALSE(parse_bit_rate(""));
}

TEST(QosProfileConfig, MissingOrNullBlockYieldsNoProfiles) {
    EXPECT_TRUE(decode_qos_profiles(YAML::Node()).empty());
    EXPECT_TRUE(decode("~").empty());
}

TEST(QosProfileConfig, DecodesGbrProfile) {
    const auto profiles = decode(kGbrProfile);
    ASSERT_EQ(profiles.size(), 1u);
    const auto& p = profiles.at("QOS_L");
    EXPECT_EQ(p.mapping.fiveqi, 4);
    EXPECT_TRUE(p.mapping.is_gbr);
    EXPECT_EQ(p.mapping.priority_level, 5);
    EXPECT_EQ(p.mapping.packet_delay_budget, 300);
    EXPECT_DOUBLE_EQ(p.mapping.packet_error_rate.value_or(-1), 1e-6);
    EXPECT_EQ(p.mapping.guaranteed_uplink_rate, "2 Mbps");
    EXPECT_EQ(p.mapping.guaranteed_downlink_rate, "2 Mbps");
    EXPECT_EQ(p.mapping.max_uplink_rate, "5 Mbps");
    EXPECT_EQ(p.mapping.max_downlink_rate, "5 Mbps");
    EXPECT_EQ(p.max_duration, std::chrono::seconds(600));
}

TEST(QosProfileConfig, DecodesNonGbrProfileWithOnlyMaxRates) {
    const auto profiles = decode(R"(
best_effort:
  5qi: 9
  gbr: false
  max_dl: "20 Mbps"
)");
    const auto& p = profiles.at("best_effort");
    EXPECT_FALSE(p.mapping.is_gbr);
    EXPECT_FALSE(p.mapping.guaranteed_downlink_rate);
    EXPECT_EQ(p.mapping.max_downlink_rate, "20 Mbps");
    EXPECT_FALSE(p.max_duration);
}

TEST(QosProfileConfig, RejectsInvalidProfiles) {
    expect_error("QOS_X: 7", "must be a map");
    expect_error("QOS_X: {gbr: false}", "5qi is required");
    expect_error("QOS_X: {5qi: 9}", "gbr is required");
    expect_error("QOS_X: {5qi: 0, gbr: false}", "5qi must be between 1 and 255");
    expect_error("QOS_X: {5qi: nine, gbr: false}", "5qi must be an integer");
    expect_error("QOS_X: {5qi: 9, gbr: false, priority_level: 17}", "priority_level must be between 1 and 16");
    expect_error("QOS_X: {5qi: 9, gbr: false, fiveqi: 9}", "unknown key \"fiveqi\"");
    expect_error("QOS_X: {5qi: 9, gbr: false, max_dl: 10Mbps}", "not a TS 29.571 BitRate");
    expect_error("QOS_X: {5qi: 9, gbr: false, guaranteed_dl: 1 Mbps}", "only allowed when gbr is true");
    expect_error("QOS_X: {5qi: 1, gbr: true, max_ul: 1 Mbps, max_dl: 1 Mbps}", "a GBR profile needs");
    expect_error(R"(QOS_X: {5qi: 1, gbr: true, guaranteed_ul: 2 Mbps, guaranteed_dl: 1 Mbps,
                          max_ul: 1 Mbps, max_dl: 1 Mbps})",
                 "guaranteed_ul (2 Mbps) must not exceed max_ul (1 Mbps)");
    expect_error("QOS_X: {5qi: 9, gbr: false, max_duration: 0}", "max_duration must be greater than 0");
    expect_error("- QOS_X", "must be a map of profile name");
}

TEST(QosProfileConfig, ErrorNamesTheProfile) {
    expect_error("QOS_E: {5qi: 1}", "af_core.qod.qos_profiles.QOS_E:");
}

TEST(QosProfileConfig, LoadsFromAfConfigFile) {
    const std::string path = ::testing::TempDir() + "qos_profiles_test.yaml";
    {
        std::ofstream out(path);
        out << "af_core:\n  qod:\n    max_session_duration: 86400\n    qos_profiles:\n";
        out << "      demo: {5qi: 9, gbr: false}\n";
    }
    const auto profiles = load_qos_profiles(path).value_or(af::qod::ConfiguredQosProfiles{});
    std::remove(path.c_str());
    ASSERT_EQ(profiles.size(), 1u);
    EXPECT_EQ(profiles.at("demo").mapping.fiveqi, 9);
}

TEST(QosProfileConfig, LoadWithoutBlockYieldsNoProfiles) {
    const std::string path = ::testing::TempDir() + "qos_profiles_absent.yaml";
    {
        std::ofstream out(path);
        out << "af_core:\n  qod:\n    max_session_duration: 86400\n";
    }
    const auto profiles = load_qos_profiles(path);
    std::remove(path.c_str());
    EXPECT_TRUE(profiles.has_value() && profiles->empty());
}

TEST(QosProfileConfig, ConfiguredProfileReplacesBuiltIn) {
    af::qod::QodStateManager state;
    EXPECT_EQ(mapping_of(state, "QOS_L").max_downlink_rate, "512 Kbps");

    for (const auto& [name, profile] : decode(kGbrProfile)) {
        state.register_qos_profile(name, profile.mapping);
    }

    const auto configured = mapping_of(state, "QOS_L");
    EXPECT_EQ(configured.max_downlink_rate, "5 Mbps");
    EXPECT_EQ(configured.guaranteed_downlink_rate, "2 Mbps");

    // Other built-in profiles are untouched.
    EXPECT_EQ(mapping_of(state, "QOS_E").fiveqi, 1);
}

TEST(QosProfileConfig, ConfiguredProfileAddsNewName) {
    af::qod::QodStateManager state;
    EXPECT_FALSE(state.get_qos_profile_mapping("demo"));
    for (const auto& [name, profile] : decode("demo: {5qi: 9, gbr: false, max_dl: 3 Mbps}")) {
        state.register_qos_profile(name, profile.mapping);
    }
    EXPECT_EQ(mapping_of(state, "demo").max_downlink_rate, "3 Mbps");
}

TEST(QosProfileSessions, UnknownProfileIsRejected) {
    SessionFixture f;
    EXPECT_FALSE(f.create("demo_best_effort").has_value());
}

TEST(QosProfileSessions, BuiltInProfileIsAccepted) {
    SessionFixture f;
    const auto session = f.create("premium");
    ASSERT_TRUE(session.has_value());
    EXPECT_EQ(session.value_or(af::common::qod::QodSession{}).qos_profile, "premium");
}

// Regression: a second hardcoded list of profile names used to reject configured names.
TEST(QosProfileSessions, ConfiguredNewProfileIsAccepted) {
    SessionFixture f;
    f.configure("demo_best_effort: {5qi: 9, gbr: false, max_dl: 20 Mbps}");
    const auto session = f.create("demo_best_effort").value_or(af::common::qod::QodSession{});
    EXPECT_EQ(session.qos_profile, "demo_best_effort");
    const auto used = session.qos_profile_mapping.value_or(af::common::qod::QosProfileMapping{});
    EXPECT_EQ(used.fiveqi, 9);
    EXPECT_EQ(used.max_downlink_rate, "20 Mbps");
}

TEST(QosProfileSessions, OverriddenBuiltInProfileUsesConfiguredValues) {
    SessionFixture f;
    f.configure(kGbrProfile); // QOS_L with 5 Mbps MBR
    const auto session = f.create("QOS_L").value_or(af::common::qod::QodSession{});
    const auto used = session.qos_profile_mapping.value_or(af::common::qod::QosProfileMapping{});
    EXPECT_EQ(used.max_downlink_rate, "5 Mbps");
    EXPECT_EQ(used.guaranteed_downlink_rate, "2 Mbps");
}

TEST(QosProfileGbrCheck, FlagsNonGbr5qiConfiguredAsGbr) {
    const auto mismatch = gbr_mismatch_with_standard_5qi(mapping(7, true));
    ASSERT_TRUE(mismatch.has_value());
    EXPECT_NE(mismatch.value_or("").find("5QI 7 is a non-GBR 5QI"), std::string::npos);
}

TEST(QosProfileGbrCheck, FlagsGbr5qiConfiguredAsNonGbr) {
    const auto mismatch = gbr_mismatch_with_standard_5qi(mapping(1, false));
    ASSERT_TRUE(mismatch.has_value());
    EXPECT_NE(mismatch.value_or("").find("5QI 1 is a GBR 5QI"), std::string::npos);
}

TEST(QosProfileGbrCheck, AcceptsConsistentAndNonStandardized5qis) {
    EXPECT_FALSE(gbr_mismatch_with_standard_5qi(mapping(1, true)));   // GBR
    EXPECT_FALSE(gbr_mismatch_with_standard_5qi(mapping(85, true)));  // delay-critical GBR
    EXPECT_FALSE(gbr_mismatch_with_standard_5qi(mapping(9, false)));  // non-GBR
    EXPECT_FALSE(gbr_mismatch_with_standard_5qi(mapping(200, true))); // operator-specific
    EXPECT_FALSE(gbr_mismatch_with_standard_5qi(mapping(200, false)));
}

// --- Config file handling: only errors in the qos_profiles block are fatal -----------------

TEST(QosProfileConfigFile, MissingFileIsNotAQosProfileError) {
    EXPECT_FALSE(load_qos_profiles("/nonexistent/af.yaml").has_value());
}

TEST(QosProfileConfigFile, SyntaxErrorOutsideTheBlockIsNotAQosProfileError) {
    const auto path =
        write_temp("qos_profiles_syntax.yaml", "af_core:\n  qod: {}\npcf_handler:\n  enabled: true\n   x: [\n");
    const auto profiles = load_qos_profiles(path);
    std::remove(path.c_str());
    EXPECT_FALSE(profiles.has_value());
}

TEST(QosProfileConfigFile, InvalidBlockIsAQosProfileError) {
    const auto path =
        write_temp("qos_profiles_invalid.yaml", "af_core:\n  qod:\n    qos_profiles:\n      demo: {gbr: true}\n");
    EXPECT_THROW(load_qos_profiles(path), QosProfileConfigError);
    std::remove(path.c_str());
}

// --- Names and rates ------------------------------------------------------------------------

TEST(QosProfileNames, FollowCamaraFormat) {
    EXPECT_TRUE(is_valid_profile_name("QOS_E"));
    EXPECT_TRUE(is_valid_profile_name("hd-video.v2"));
    EXPECT_FALSE(is_valid_profile_name("ab"));         // too short
    EXPECT_FALSE(is_valid_profile_name("my profile")); // space
    EXPECT_FALSE(is_valid_profile_name(std::string(257, 'a')));
    expect_error("\"my profile\": {5qi: 9, gbr: false}", "profile name \"my profile\"");
}

TEST(QosProfileRates, ZeroIsRejected) {
    expect_error("demo: {5qi: 9, gbr: false, max_dl: 0 Mbps}", "max_dl must be greater than 0");
    expect_error(
        "demo: {5qi: 1, gbr: true, guaranteed_ul: 0 Kbps, guaranteed_dl: 1 Mbps, max_ul: 1 Mbps, "
        "max_dl: 1 Mbps}",
        "guaranteed_ul must be greater than 0");
}

// --- Durations against the global limits ----------------------------------------------------

TEST(QosProfileDurations, MustLieWithinGlobalLimits) {
    using std::chrono::seconds;
    const auto below = decode("demo: {5qi: 9, gbr: false, max_duration: 30}");
    const auto above = decode("demo: {5qi: 9, gbr: false, max_duration: 90000}");
    const auto within = decode("demo: {5qi: 9, gbr: false, max_duration: 600}");
    EXPECT_THROW(check_profile_durations(below, seconds(60), seconds(86400)), QosProfileConfigError);
    EXPECT_THROW(check_profile_durations(above, seconds(60), seconds(86400)), QosProfileConfigError);
    EXPECT_NO_THROW(check_profile_durations(within, seconds(60), seconds(86400)));
}

TEST(QosProfileDurations, GlobalMaximumCapsBuiltInProfileLimits) {
    af::qod::QodSessionConfig config;
    config.max_session_duration = std::chrono::seconds(600); // built-in premium limit is 12 h
    SessionFixture f(config);
    EXPECT_TRUE(f.create("premium", std::chrono::seconds(600)).has_value());
    EXPECT_FALSE(f.create("premium", std::chrono::seconds(1200)).has_value());
}

// --- Partial overrides and the GBR check over all profiles ----------------------------------

TEST(QosProfileOverride, ReportsN5FieldsDroppedFromBuiltIn) {
    af::qod::QodStateManager state;
    const auto builtin = mapping_of(state, "QOS_E");
    const auto partial = decode(R"(QOS_E: {5qi: 1, gbr: true, guaranteed_ul: 1 Mbps, guaranteed_dl: 1 Mbps,
                                           max_ul: 2 Mbps, max_dl: 2 Mbps})");
    const auto dropped = n5_fields_dropped_by_override(builtin, partial.at("QOS_E").mapping);
    ASSERT_EQ(dropped.size(), 1u);
    EXPECT_NE(dropped.front().find("priority_level (built-in: 2, so no resPrio is sent)"), std::string::npos);
}

TEST(QosProfileOverride, CompleteOverrideDropsNothing) {
    af::qod::QodStateManager state;
    const auto builtin = mapping_of(state, "premium");
    const auto full = decode(R"(premium: {5qi: 7, gbr: true, priority_level: 6, guaranteed_ul: 2 Mbps,
                                          guaranteed_dl: 2 Mbps, max_ul: 5 Mbps, max_dl: 5 Mbps})");
    EXPECT_TRUE(n5_fields_dropped_by_override(builtin, full.at("premium").mapping).empty());
}

TEST(QosProfileOverride, NonGbrOverrideOfGbrProfileOnlyReportsMaxRates) {
    af::qod::QodStateManager state;
    const auto builtin = mapping_of(state, "QOS_L");
    const auto non_gbr = decode("QOS_L: {5qi: 9, gbr: false, priority_level: 5, max_dl: 1 Mbps}");
    const auto dropped = n5_fields_dropped_by_override(builtin, non_gbr.at("QOS_L").mapping);
    ASSERT_EQ(dropped.size(), 1u);
    EXPECT_NE(dropped.front().find("max_ul"), std::string::npos);
}

TEST(QosProfileGbrCheck, BuiltInProfilesAreListedAndChecked) {
    af::qod::QodStateManager state;
    std::vector<std::string> mismatched;
    for (const auto& name : state.qos_profile_names()) {
        if (gbr_mismatch_with_standard_5qi(mapping_of(state, name))) {
            mismatched.push_back(name);
        }
    }
    // The built-in premium (5QI 7) and enterprise (5QI 8) are GBR profiles on non-GBR 5QIs.
    EXPECT_EQ(mismatched, (std::vector<std::string>{"enterprise", "premium"}));
}
