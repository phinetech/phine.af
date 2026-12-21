/**
 * @file qos_profile_config.cpp
 * @brief Loader and validation for af_core.qod.qos_profiles.
 */

#include "qod/qos_profile_config.h"

#include <regex>
#include <set>
#include <stdexcept>
#include <string>

namespace af {
namespace qod {
namespace {

const std::set<std::string> kKnownKeys = {
    "5qi",
    "gbr",
    "priority_level",
    "packet_delay_budget",
    "packet_error_rate",
    "max_data_burst_volume",
    "guaranteed_ul",
    "guaranteed_dl",
    "max_ul",
    "max_dl",
    "max_duration",
};

[[noreturn]] void fail(const std::string& profile, const std::string& message) {
    throw QosProfileConfigError("af_core.qod.qos_profiles." + profile + ": " + message);
}

template <typename T>
T read_scalar(const YAML::Node& node, const std::string& profile, const std::string& key, const char* expected) {
    try {
        return node.as<T>();
    } catch (const YAML::Exception&) {
        fail(profile, key + " must be " + expected);
    }
}

template <typename T>
std::optional<T> read_optional(const YAML::Node& profile_node, const std::string& profile, const std::string& key,
                               const char* expected) {
    const YAML::Node node = profile_node[key];
    if (!node || node.IsNull()) {
        return std::nullopt;
    }
    return read_scalar<T>(node, profile, key, expected);
}

std::optional<std::string> read_rate(const YAML::Node& profile_node, const std::string& profile,
                                     const std::string& key) {
    auto rate = read_optional<std::string>(profile_node, profile, key, "a string");
    if (!rate) {
        return rate;
    }
    const auto bps = parse_bit_rate(*rate);
    if (!bps) {
        fail(profile, key + " \"" + *rate + "\" is not a TS 29.571 BitRate (e.g. \"512 Kbps\", \"10 Mbps\")");
    }
    if (*bps <= 0.0) {
        fail(profile, key + " must be greater than 0");
    }
    return rate;
}

void check_not_above(const std::string& profile, const std::optional<std::string>& guaranteed,
                     const char* guaranteed_key, const std::optional<std::string>& max, const char* max_key) {
    if (!guaranteed || !max) {
        return;
    }
    const auto guaranteed_bps = parse_bit_rate(*guaranteed);
    const auto max_bps = parse_bit_rate(*max);
    if (guaranteed_bps && max_bps && *guaranteed_bps > *max_bps) {
        fail(profile,
             std::string(guaranteed_key) + " (" + *guaranteed + ") must not exceed " + max_key + " (" + *max + ")");
    }
}

ConfiguredQosProfile decode_profile(const std::string& profile, const YAML::Node& node) {
    if (!node.IsMap()) {
        fail(profile, "must be a map of QoS parameters");
    }

    for (const auto& entry : node) {
        const auto key = entry.first.as<std::string>();
        if (kKnownKeys.count(key) == 0) {
            fail(profile, "unknown key \"" + key + "\"");
        }
    }

    ConfiguredQosProfile result;
    auto& mapping = result.mapping;

    const auto fiveqi = read_optional<int>(node, profile, "5qi", "an integer");
    if (!fiveqi) {
        fail(profile, "5qi is required");
    }
    if (*fiveqi < 1 || *fiveqi > 255) {
        fail(profile, "5qi must be between 1 and 255");
    }
    mapping.fiveqi = *fiveqi;

    const auto gbr = read_optional<bool>(node, profile, "gbr", "true or false");
    if (!gbr) {
        fail(profile, "gbr is required (true or false)");
    }
    mapping.is_gbr = *gbr;

    // Sent on N5 as resPrio, which only has the values PRIO_1 to PRIO_16
    // (TS 29.514 ReservPriority).
    mapping.priority_level = read_optional<int>(node, profile, "priority_level", "an integer");
    if (mapping.priority_level && (*mapping.priority_level < 1 || *mapping.priority_level > 16)) {
        fail(profile, "priority_level must be between 1 and 16");
    }

    mapping.packet_delay_budget = read_optional<int>(node, profile, "packet_delay_budget", "an integer (ms)");
    if (mapping.packet_delay_budget && *mapping.packet_delay_budget <= 0) {
        fail(profile, "packet_delay_budget must be greater than 0");
    }

    mapping.packet_error_rate = read_optional<double>(node, profile, "packet_error_rate", "a number");
    if (mapping.packet_error_rate && (*mapping.packet_error_rate <= 0.0 || *mapping.packet_error_rate >= 1.0)) {
        fail(profile, "packet_error_rate must be between 0 and 1 (exclusive)");
    }

    mapping.max_data_burst_volume = read_optional<int>(node, profile, "max_data_burst_volume", "an integer (bytes)");
    if (mapping.max_data_burst_volume && *mapping.max_data_burst_volume <= 0) {
        fail(profile, "max_data_burst_volume must be greater than 0");
    }

    mapping.guaranteed_uplink_rate = read_rate(node, profile, "guaranteed_ul");
    mapping.guaranteed_downlink_rate = read_rate(node, profile, "guaranteed_dl");
    mapping.max_uplink_rate = read_rate(node, profile, "max_ul");
    mapping.max_downlink_rate = read_rate(node, profile, "max_dl");

    if (mapping.is_gbr) {
        if (!mapping.guaranteed_uplink_rate || !mapping.guaranteed_downlink_rate || !mapping.max_uplink_rate ||
            !mapping.max_downlink_rate) {
            fail(profile, "a GBR profile needs guaranteed_ul, guaranteed_dl, max_ul and max_dl");
        }
        check_not_above(profile, mapping.guaranteed_uplink_rate, "guaranteed_ul", mapping.max_uplink_rate, "max_ul");
        check_not_above(profile, mapping.guaranteed_downlink_rate, "guaranteed_dl", mapping.max_downlink_rate,
                        "max_dl");
    } else if (mapping.guaranteed_uplink_rate || mapping.guaranteed_downlink_rate) {
        fail(profile, "guaranteed_ul/guaranteed_dl are only allowed when gbr is true");
    }

    const auto max_duration = read_optional<long long>(node, profile, "max_duration", "an integer (seconds)");
    if (max_duration) {
        if (*max_duration <= 0) {
            fail(profile, "max_duration must be greater than 0");
        }
        result.max_duration = std::chrono::seconds(*max_duration);
    }

    return result;
}

} // namespace

std::optional<std::string> gbr_mismatch_with_standard_5qi(const af::common::qod::QosProfileMapping& mapping) {
    // TS 23.501 Table 5.7.4-1: resource type of the standardized 5QI values.
    static const std::set<int> kGbr = {1,  2,  3,  4,  65, 66, 67, 71, 72, 73, 74, 75, 76, // GBR
                                       82, 83, 84, 85, 86, 87, 88, 89, 90};                // delay-critical GBR
    static const std::set<int> kNonGbr = {5, 6, 7, 8, 9, 10, 69, 70, 79, 80};

    const bool standard_gbr = kGbr.count(mapping.fiveqi) > 0;
    const bool standard_non_gbr = kNonGbr.count(mapping.fiveqi) > 0;
    if (mapping.is_gbr && standard_non_gbr) {
        return "5QI " + std::to_string(mapping.fiveqi) + " is a non-GBR 5QI (TS 23.501 Table 5.7.4-1) but gbr is true";
    }
    if (!mapping.is_gbr && standard_gbr) {
        return "5QI " + std::to_string(mapping.fiveqi) + " is a GBR 5QI (TS 23.501 Table 5.7.4-1) but gbr is false";
    }
    return std::nullopt;
}

std::optional<double> parse_bit_rate(const std::string& value) {
    // TS 29.571 BitRate: "^\d+(\.\d+)? (bps|Kbps|Mbps|Gbps|Tbps)$"
    static const std::regex pattern(R"(^(\d+(?:\.\d+)?) (bps|Kbps|Mbps|Gbps|Tbps)$)");
    std::smatch match;
    if (!std::regex_match(value, match, pattern)) {
        return std::nullopt;
    }

    double rate = std::stod(match[1].str());
    const std::string unit = match[2].str();
    if (unit == "Kbps") {
        rate *= 1e3;
    } else if (unit == "Mbps") {
        rate *= 1e6;
    } else if (unit == "Gbps") {
        rate *= 1e9;
    } else if (unit == "Tbps") {
        rate *= 1e12;
    }
    return rate;
}

bool is_valid_profile_name(const std::string& name) {
    // CAMARA QoD API, QosProfileName: pattern ^[a-zA-Z0-9_.-]+$, 3 to 256 characters
    static const std::regex pattern(R"(^[a-zA-Z0-9_.-]{3,256}$)");
    return std::regex_match(name, pattern);
}

ConfiguredQosProfiles decode_qos_profiles(const YAML::Node& qos_profiles_node) {
    ConfiguredQosProfiles profiles;
    if (!qos_profiles_node || qos_profiles_node.IsNull()) {
        return profiles;
    }

    if (!qos_profiles_node.IsMap()) {
        throw QosProfileConfigError("af_core.qod.qos_profiles must be a map of profile name to QoS parameters");
    }

    try {
        for (const auto& entry : qos_profiles_node) {
            const auto name = entry.first.as<std::string>();
            if (!is_valid_profile_name(name)) {
                throw QosProfileConfigError("af_core.qod.qos_profiles: profile name \"" + name +
                                            "\" must be 3-256 characters of letters, digits, '_', '.' and '-'");
            }
            profiles[name] = decode_profile(name, entry.second);
        }
    } catch (const YAML::Exception& e) {
        // Anything yaml-cpp rejects inside the block is still an error of the block.
        throw QosProfileConfigError(std::string("af_core.qod.qos_profiles: ") + e.what());
    }

    return profiles;
}

std::optional<ConfiguredQosProfiles> load_qos_profiles(const std::string& config_path) {
    YAML::Node root;
    try {
        root = YAML::LoadFile(config_path);
    } catch (const YAML::Exception&) {
        // Unreadable or unparsable file: the general configuration loader reports it.
        return std::nullopt;
    }
    const YAML::Node af_core = root["af_core"];
    if (!af_core || !af_core.IsMap()) {
        return ConfiguredQosProfiles{};
    }
    const YAML::Node qod = af_core["qod"];
    if (!qod || !qod.IsMap()) {
        return ConfiguredQosProfiles{};
    }
    return decode_qos_profiles(qod["qos_profiles"]);
}

void check_profile_durations(const ConfiguredQosProfiles& profiles, std::chrono::seconds min_session_duration,
                             std::chrono::seconds max_session_duration) {
    for (const auto& [name, profile] : profiles) {
        if (!profile.max_duration) {
            continue;
        }
        const auto duration = profile.max_duration->count();
        if (*profile.max_duration < min_session_duration) {
            fail(name, "max_duration (" + std::to_string(duration) + " s) is below af_core.qod.min_session_duration (" +
                           std::to_string(min_session_duration.count()) + " s), so every request would be rejected");
        }
        if (*profile.max_duration > max_session_duration) {
            fail(name, "max_duration (" + std::to_string(duration) + " s) exceeds af_core.qod.max_session_duration (" +
                           std::to_string(max_session_duration.count()) + " s), the limit for all profiles");
        }
    }
}

std::vector<std::string> n5_fields_dropped_by_override(const af::common::qod::QosProfileMapping& builtin,
                                                       const af::common::qod::QosProfileMapping& configured) {
    std::vector<std::string> dropped;
    if (builtin.priority_level && !configured.priority_level) {
        dropped.push_back("priority_level (built-in: " + std::to_string(*builtin.priority_level) +
                          ", so no resPrio is sent)");
    }
    const auto check_rate = [&dropped](const char* key, const std::optional<std::string>& built,
                                       const std::optional<std::string>& conf) {
        if (built && !conf) {
            dropped.push_back(std::string(key) + " (built-in: " + *built + ")");
        }
    };
    if (configured.is_gbr) { // non-GBR profiles must not carry guaranteed rates
        check_rate("guaranteed_ul", builtin.guaranteed_uplink_rate, configured.guaranteed_uplink_rate);
        check_rate("guaranteed_dl", builtin.guaranteed_downlink_rate, configured.guaranteed_downlink_rate);
    }
    check_rate("max_ul", builtin.max_uplink_rate, configured.max_uplink_rate);
    check_rate("max_dl", builtin.max_downlink_rate, configured.max_downlink_rate);
    return dropped;
}

} // namespace qod
} // namespace af
