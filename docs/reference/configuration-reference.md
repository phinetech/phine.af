# Configuration reference

## Logging schema

Two schemas exist across the config files in this repository:

- **Modern (parsed today):** per-component `logging:` block with
  `level`, `console_output` (bool), `file_output` (bool), `file_path`.
  Decoded by [`common/config/src/af_typed_config.cpp`](../../common/config/src/af_typed_config.cpp).
  **Caveat:** `file_output`/`file_path` are parsed but not yet wired to a
  spdlog file sink — components log to stdout regardless. Tracked in
  issue **#13** ([TECH DEBT] Restore and enhance logging infrastructure).
- **Legacy (kept for reference, not parsed):** top-level `logging:` block
  with `level`, `file`, `console`, `max_size_mb`, `max_files`. Present in
  `config/af_config.yaml`, `config/components/*.yaml`, the trailing block
  of `config/af.yaml`, and some `docker-compose/conf/*.yaml` files. These
  values are ignored at runtime.

## `config/af.yaml` (bundled AF)

- `af_core.logging.level`
- `af_core.logging.console_output`
- `af_core.logging.file_output` *(parsed, not wired — see #13)*
- `af_core.logging.file_path` *(parsed, not wired — see #13)*
- `af_core.communication.kind` / `.listen.host` / `.listen.port` / `.timeout_ms`
- `af_core.qod.max_session_duration` / `.min_session_duration` / `.session_cleanup_interval` / `.unavailable_session_ttl` / `.enable_notifications` / `.api_base_url`
- `af_core.qod.qos_profiles.<name>.*` — optional qosProfile → 5QI/GBR/MBR mapping, see [QoS profiles](#qos-profiles)
- `pcf_handler.enabled`
- `pcf_handler.pcf.base_url` / `.use_tls` / `.api_version`
- `pcf_handler.logging.*` (same shape as `af_core.logging.*`)
- `pcf_handler.communication.*`
- `nef_handler.enabled` / `udr_handler.enabled` — reserved for future handlers
- `metrics.enabled` / `.port` / `.path`

## QoS profiles

The CAMARA `qosProfile` of a `POST /sessions` request is turned into the QoS
that the AF requests from the PCF on N5 (`Npcf_PolicyAuthorization`). The AF
has a built-in table for this mapping. The optional `af_core.qod.qos_profiles`
block overrides entries of that table or adds new profile names:

```yaml
af_core:
  qod:
    qos_profiles:
      QOS_L:                    # overrides the built-in QOS_L
        5qi: 4
        gbr: true
        priority_level: 5
        guaranteed_ul: "2 Mbps"
        guaranteed_dl: "2 Mbps"
        max_ul: "5 Mbps"
        max_dl: "5 Mbps"
        max_duration: 28800
      demo_best_effort:         # a new profile name clients can request
        5qi: 9
        gbr: false
        max_dl: "20 Mbps"
```

A configured profile replaces the built-in profile of the same name as a
whole: fields that are left out are **not** taken from the built-in entry.
When an override leaves out a field that changes the N5 request and that the
built-in profile sets (`priority_level`, the guaranteed or maximum rates), the
AF logs a warning at startup, e.g. that no `resPrio` is sent any more.

Profile names follow the CAMARA `qosProfile` format: 3–256 characters out of
letters, digits, `_`, `.` and `-`.

Every configured profile is logged at startup. An invalid `qos_profiles` block
stops the AF with an error naming the profile and field. A configuration file
that cannot be read or parsed at all is reported like before and does not stop
the standalone AF Core (it starts with defaults and the built-in profiles).

If `gbr` contradicts the resource type of a standardized 5QI (TS 23.501
Table 5.7.4-1), e.g. `5qi: 7` (non-GBR) with `gbr: true`, the AF logs a warning
at startup but uses the profile as configured: the PCF, SMF or RAN may treat
such a QoS flow differently. The check covers every active profile, the
built-in ones included; non-standardized 5QIs (e.g. operator-specific 128–254)
are not checked. The built-in `premium` (5QI 7) and `enterprise` (5QI 8)
profiles are such GBR profiles on non-GBR 5QIs, so their warning shows up
unless they are overridden with a consistent combination.

| Key | Required | Meaning | Sent on N5 (media component) |
|---|---|---|---|
| `5qi` | yes | 5G QoS Identifier, 1–255 | `qosReference` (as a string, e.g. `"7"`); also selects `desMaxLatency` |
| `gbr` | yes | GBR (`true`) or non-GBR (`false`) profile | decides whether `mirBw*` is sent |
| `priority_level` | no | 1–16 | `resPrio` (`PRIO_1`…`PRIO_16`) |
| `packet_delay_budget` | no | ms | — (informational) |
| `packet_error_rate` | no | e.g. `1e-6` | — (informational) |
| `max_data_burst_volume` | no | bytes | — (informational) |
| `guaranteed_ul` / `guaranteed_dl` | GBR: yes, non-GBR: not allowed | GBR, TS 29.571 BitRate (`"512 Kbps"`, `"10 Mbps"`), greater than 0 | `mirBwUl` / `mirBwDl` (and `minDesBwUl/Dl`) |
| `max_ul` / `max_dl` | GBR: yes, non-GBR: optional | MBR, TS 29.571 BitRate, greater than 0 and ≥ the guaranteed rate | `marBwUl` / `marBwDl` (and `maxSuppBwUl/Dl`) |
| `max_duration` | no | longest session for this profile, s; between `min_session_duration` and `max_session_duration` | — (checked by the AF). Without it, the built-in limit below or `max_session_duration` applies |

`af_core.qod.max_session_duration` is a hard cap for every profile: a built-in
limit above it (see the table below) is cut down to it, and a configured
`max_duration` outside `min_session_duration`…`max_session_duration` stops the
AF at startup.

What the PCF does with the request is up to the PCF; the AF decides neither
the final 5QI nor the ARP. The two PCFs used with phine.af behave as follows
(checked in their source code):

| Sent on N5 | OAI PCF (`develop`) | free5gc PCF (free5gc v4.1.0, `pcf` v1.4.0) |
|---|---|---|
| `qosReference` (`5qi`) | Looked up in the presets under `pcf.local_policy.qos_reference_path`. If one matches, its 5QI, MBR, GBR and ARP replace everything the AF requested. Otherwise it is not used: the 5QI is derived from `desMaxLatency` and whether a GBR was requested (table below). | **Ignored.** The 5QI comes from `medType`: `AUDIO` → 1, `VIDEO`/`APPLICATION` → 2, others → 9 (`internal/util/pcc_rule.go`). |
| `resPrio` (`priority_level`) | **Ignored**; ARP priority level is always 8 (`DEFAULT_ARP_PRIORITY_LEVEL`, resPrio mapping is a TODO). | **Ignored**; ARP priority level is always 8 (`CreateQosData(…, 8)`, `TODO: use real arp`). |
| `marBw*` / `mirBw*` (rates) | Used as MBR / GBR when no preset matches. A flow is GBR when `mirBw*` is sent, i.e. when `gbr: true`. | Used for 5QI 1–4 only. With the media types the AF sends the 5QI is always 1 or 2, so the rates always apply. |

Two request fields are not taken from the mapping but derived by the AF:

- **`desMaxLatency`** from the configured `5qi`: 1–2 → 100 ms, 3–4 → 50 ms,
  5–9 → 300 ms, any other 5QI → not sent
  (`southbound/pcf_handler/src/qod_pcf_handler.cpp`).
- **`medType`** from the profile **name**: `QOS_E`/`voice` → `AUDIO`,
  `QOS_S`/`video` → `VIDEO`, everything else → `APPLICATION` (same file).

Resulting 5QI of the QoS flow when the OAI PCF has no matching preset:

| Configured `5qi` | `desMaxLatency` | `gbr: true` | `gbr: false` |
|---|---|---|---|
| 1–2 | 100 ms | 2 | 7 |
| 3–4 | 50 ms | 3 | 7 |
| 5–9 | 300 ms | 4 | 6 |
| other | — | 9 | 9 |

So with the OAI PCF and no presets, the built-in `premium` (`5qi: 7`, GBR)
becomes a 5QI 4 flow. With the free5gc PCF the profile **name** decides the
5QI (1 for `QOS_E`/`voice`, otherwise 2), and only the rates of a profile
take effect. Sending the configured 5QI through to the QoS flow needs either
matching OAI presets or PCF changes; making `medType` configurable per profile
is a follow-up (it needs a new field in `QosProfileMapping` in the `common`
submodule).

### Built-in profiles

Defined in [`af_core/src/qod/qod_state_manager.cpp`](../../af_core/src/qod/qod_state_manager.cpp)
(mappings) and [`af_core/src/qod/qod_session_manager.cpp`](../../af_core/src/qod/qod_session_manager.cpp)
(maximum durations).

| Profile | 5QI | Type | Priority | GBR UL / DL | MBR UL / DL | Delay budget | Error rate | Max duration |
|---|---|---|---|---|---|---|---|---|
| `QOS_E` | 1 | GBR | 2 | 64 / 64 Kbps | 128 / 128 Kbps | 100 ms | 1e-3 | 1 h |
| `QOS_S` | 2 | GBR | 4 | 384 / 384 Kbps | 512 / 512 Kbps | 150 ms | 1e-3 | 2 h |
| `QOS_M` | 3 | GBR | 3 | 512 / 512 Kbps | 1024 / 1024 Kbps | 50 ms | 1e-3 | 4 h |
| `QOS_L` | 4 | GBR | 5 | 256 / 256 Kbps | 512 / 512 Kbps | 300 ms | 1e-6 | 8 h |
| `voice` | 1 | GBR | 2 | 64 / 64 Kbps | 128 / 128 Kbps | 100 ms | 1e-3 | 2 h |
| `video` | 2 | GBR | 4 | 1024 / 2048 Kbps | 2048 / 4096 Kbps | 150 ms | 1e-3 | 4 h |
| `game` | 3 | GBR | 3 | 512 / 512 Kbps | 1024 / 1024 Kbps | 50 ms | 1e-3 | 8 h |
| `data` | 9 | non-GBR | 9 | — | — | 300 ms | 1e-6 | 24 h |
| `premium` | 7 | GBR | 6 | 5 / 5 Mbps | 10 / 10 Mbps | 100 ms | 1e-3 | 12 h |
| `enterprise` | 8 | GBR | 7 | 1 / 1 Gbps | 10 / 10 Gbps | 300 ms | 1e-6 | 8 h |

## `af_core/config/af_core.yaml`

- `af_core.pcf_base_url`
- `af_core.use_tls`
- `af_core.api_version`
- `af_core.logging.level`
- `af_core.logging.console_output`
- `af_core.logging.file_output` *(parsed, not wired — see #13)*
- `af_core.logging.file_path` *(parsed, not wired — see #13)*
- `af_core.communication.server_address`
- `af_core.communication.server_port`

## `config/af_config.yaml` *(legacy schema — not parsed)*

Kept in-repo as a reference for the legacy shape. See #13. Fields:

- `af_config.host` / `.port` / `.threads` / `.log_level` / `.tls_enabled` / `.cert_file` / `.key_file`
- `communication.type` / `.af_core_service` / `.af_core_host` / `.af_core_port` / `.timeout_ms`
- `logging.level` / `.file` / `.console` / `.max_size_mb` / `.max_files`
- `metrics.enabled` / `.port` / `.path`