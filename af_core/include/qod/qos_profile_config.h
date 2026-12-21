/**
 * @file qos_profile_config.h
 * @brief Operator-configurable QoS profile mappings (af_core.qod.qos_profiles).
 *
 * The AF ships with a built-in table that maps CAMARA qosProfile names
 * (QOS_E, QOS_S, QOS_M, QOS_L, premium, ...) to 5QI, priority and bitrates.
 * The optional `af_core.qod.qos_profiles` block of the AF configuration file
 * overrides entries of that table or adds new profile names:
 *
 * @code{.yaml}
 * af_core:
 *   qod:
 *     qos_profiles:
 *       QOS_L:
 *         5qi: 4
 *         gbr: true
 *         priority_level: 5
 *         guaranteed_ul: "2 Mbps"
 *         guaranteed_dl: "2 Mbps"
 *         max_ul: "5 Mbps"
 *         max_dl: "5 Mbps"
 *         max_duration: 28800
 * @endcode
 *
 * A configured profile replaces the built-in profile of the same name as a
 * whole; fields that are left out are not taken from the built-in entry.
 */

#pragma once

#include "common/models/qod/qod_session.h"

#include <chrono>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include <yaml-cpp/yaml.h>

namespace af {
namespace qod {

/**
 * @brief An error in the af_core.qod.qos_profiles block itself (as opposed to a
 * configuration file that cannot be read or parsed at all). The AF stops on it.
 */
class QosProfileConfigError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

/**
 * @brief One entry of af_core.qod.qos_profiles.
 */
struct ConfiguredQosProfile {
    af::common::qod::QosProfileMapping mapping{};
    /// Per-profile maximum session duration; falls back to the built-in or
    /// the global af_core.qod.max_session_duration when not set.
    std::optional<std::chrono::seconds> max_duration;
};

/// Profile name -> configured profile.
using ConfiguredQosProfiles = std::map<std::string, ConfiguredQosProfile>;

/**
 * @brief Decode and validate the `qos_profiles` map of the af_core.qod node.
 * @param qos_profiles_node The `qos_profiles` YAML node (may be undefined).
 * @return The configured profiles; empty when the node is undefined or null.
 * @throws QosProfileConfigError naming the offending profile and field when the
 *         block is malformed or a value is out of range.
 */
ConfiguredQosProfiles decode_qos_profiles(const YAML::Node& qos_profiles_node);

/**
 * @brief Read `af_core.qod.qos_profiles` from an AF configuration file.
 * @param config_path Path to the AF YAML configuration file.
 * @return The configured profiles (empty when the block is absent), or
 *         std::nullopt when the file cannot be read or is not valid YAML; that
 *         is reported by the general configuration loader, and the AF keeps its
 *         previous behaviour of starting with defaults.
 * @throws QosProfileConfigError when the qos_profiles block itself is invalid.
 */
std::optional<ConfiguredQosProfiles> load_qos_profiles(const std::string& config_path);

/**
 * @brief Check each configured max_duration against the global session limits.
 *
 * A per-profile max_duration below min_session_duration would make every
 * request for the profile fail; one above max_session_duration would exceed the
 * global cap, which is a hard limit for all profiles.
 * @throws QosProfileConfigError naming the profile.
 */
void check_profile_durations(const ConfiguredQosProfiles& profiles, std::chrono::seconds min_session_duration,
                             std::chrono::seconds max_session_duration);

/**
 * @brief Fields that change the N5 request and that a configured override of a
 * built-in profile leaves unset although the built-in profile sets them.
 *
 * A configured profile replaces the built-in one as a whole, so such a field is
 * no longer sent (e.g. no resPrio without priority_level).
 * @return Descriptions such as "priority_level (built-in: 2)"; empty if none.
 */
std::vector<std::string> n5_fields_dropped_by_override(const af::common::qod::QosProfileMapping& builtin,
                                                       const af::common::qod::QosProfileMapping& configured);

/**
 * @brief Whether a profile name follows the CAMARA QoD qosProfile format:
 * 3-256 characters out of letters, digits, '_', '.' and '-'.
 */
bool is_valid_profile_name(const std::string& name);

/**
 * @brief Compare a mapping's GBR flag with the resource type of a standardized 5QI.
 *
 * TS 23.501 Table 5.7.4-1 fixes the resource type (GBR, delay-critical GBR or
 * non-GBR) of the standardized 5QIs. A mismatch such as 5QI 7 (non-GBR) with
 * gbr: true is accepted by the AF but may be handled differently by the PCF,
 * SMF or RAN. Non-standardized 5QIs (e.g. operator-specific 128-254) are not checked.
 * @return A description of the mismatch, or std::nullopt when consistent or not standardized.
 */
std::optional<std::string> gbr_mismatch_with_standard_5qi(const af::common::qod::QosProfileMapping& mapping);

/**
 * @brief Check a TS 29.571 BitRate string such as "512 Kbps" or "1.5 Mbps".
 * @return The rate in bits per second, or std::nullopt when malformed.
 */
std::optional<double> parse_bit_rate(const std::string& value);

} // namespace qod
} // namespace af
