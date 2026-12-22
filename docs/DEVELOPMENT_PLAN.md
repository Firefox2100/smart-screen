# Smart Screen Development Plan

## Product direction

The smart screen is a dedicated, local-first console for monitoring and
controlling the user's systems. It should feel responsive and remain legible
when an upstream service is offline. A server-side aggregation service and MQTT
broker will absorb complex integrations, queries, and schema conversion; the
ESP32 will consume compact state and issue explicit commands.

The interface will grow by adding pages and integration modules without
coupling individual widgets to network clients.

## Architecture

```text
LVGL pages and shared widgets
             |
     typed application state
       |                 |
 user intents       state updates
       |                 |
 command service    integration modules
             \       /
          MQTT client
 mqtt(s):// or ws(s)://
                 |
       broker and aggregation server
                 |
 Home Assistant, monitoring systems, devices, and APIs
```

The firmware will have four main layers:

1. **Board support** owns Waveshare hardware details.
2. **Platform services** own persistence, connectivity, OTA, logging, and power.
3. **Application state and integrations** normalize external data and commands.
4. **UI** renders current state and emits intents without performing I/O.

## Milestone 0: Toolchain and board validation

Goal: establish a reproducible build and prove that the hardware works before
building application features.

- Install and pin ESP-IDF and managed-component versions.
- Import only the necessary board initialization from the official Waveshare
  LVGL 9 example, preserving its license notices.
- Create the ESP-IDF project, component layout, partition table, and default
  configuration.
- Identify the chip, build, flash, and capture serial output.
- Verify LCD initialization, touch coordinates, rotation, backlight control,
  internal RAM, PSRAM, and flash capacity.
- Display a diagnostic screen and record baseline memory usage and frame rate.

Exit criteria: a clean checkout can be built and flashed using documented
commands, and display, touch, and brightness work on the physical board.

## Milestone 1: Offline UI shell and persisted settings

Goal: produce the first application-shaped firmware without requiring a
network or server.

The visual design remains provisional through the functional milestones.
Establish navigation, settings, connectivity, state flow, and error behavior
before performing the cohesive styling and interaction-polish pass.

### Home page

- Blank but intentionally styled home canvas
- Persistent status area for time, connectivity, and future alerts
- Settings button with a generous touch target
- Navigation transition to the settings page

### Settings page

- Back navigation
- Brightness slider with immediate preview
- Wi-Fi section showing unconfigured/configured/connected state
- MQTT server section showing unconfigured/configured/connected state
- Device name
- Factory-reset action behind confirmation

### Persistence

- Versioned settings model backed by ESP-IDF NVS in internal flash
- Validated defaults on first boot
- Debounced brightness persistence
- Settings survive reboot without a microSD card
- Storage failures are visible in logs and do not prevent the UI from loading

Initially, Wi-Fi and MQTT rows may open placeholder dialogs. Their visual and
state contracts should be established before provisioning is implemented.

Exit criteria: touch navigation works, brightness changes, and persisted values
survive power cycling.

## Milestone 2: Wi-Fi onboarding and time

Goal: make the panel independently configurable.

- Provide a first-boot onboarding flow.
- Scan and select 2.4 GHz Wi-Fi networks.
- Enter credentials using an on-screen keyboard or a temporary provisioning
  access point; choose after testing usability on the physical screen.
- Reconnect with bounded backoff and expose clear connection states.
- Synchronize time through SNTP and retain timezone configuration.
- Allow credentials to be replaced or erased.
- Support WPA/WPA2 Personal and WPA2 Enterprise profiles.
- Support EAP-TTLS/MSCHAPv2 and PEAP/MSCHAPv2 initially, with explicit server
  certificate and domain validation before production use.

Exit criteria: a factory-reset board can be onboarded without rebuilding the
firmware and reconnects after reboot or an access-point interruption.

## Milestone 3: MQTT and simulated data

Goal: validate the complete state flow before connecting real systems.

- Implement one MQTT service supporting `mqtt`, `mqtts`, `ws`, and `wss` URIs.
- Add broker certificate validation and credential configuration.
- Define topic, payload, availability, staleness, command, and response
  contracts under a versioned namespace.
- Implement retained state, Last Will, QoS policy, reconnection, and bounded
  message sizes.
- Run a server-side simulator that publishes representative home, server,
  device, and alert data.
- Add a diagnostic view for connection status and last error.

Exit criteria: the panel can switch between direct TLS MQTT and secure
WebSocket MQTT by changing configuration, with identical application behavior.

## Milestone 4: First functional dashboards

Goal: turn simulated state into a useful multi-page product.

- Overview page with the most important home, system, and alert summaries
- Smart-home page for selected entities and scenes
- Systems page for host, service, storage, network, and temperature summaries
- Alerts page with current and acknowledged conditions
- Shared loading, stale, unavailable, empty, and error states
- Confirmed command flow that distinguishes desired from reported state

Exit criteria: the UI remains responsive during reconnects and clearly shows
whether displayed data is current.

## Milestone 5: Real integrations

Goal: connect the aggregation server to production data sources while keeping
the panel protocol stable.

- Home Assistant adapter
- Prometheus or monitoring adapter producing compact screen-oriented summaries
- Host and service control adapter with authorization and audit logging
- Additional adapters added behind the same normalized MQTT contracts

Destructive commands require confirmation, unique request IDs, bounded
timeouts, and an authoritative result from the server. The panel must never
display optimistic success for shutdown, restart, unlock, or similar actions.

## Milestone 6: Reliability, OTA, and security

- A/B OTA updates with validation and rollback
- Watchdog and boot-loop recovery behavior
- Signed firmware and production credential strategy
- NVS encryption, secure boot, and flash encryption evaluation
- Long-duration reconnect, message-volume, memory, and power tests
- Useful diagnostics without leaking secrets

## Milestone 7: Battery and enclosure

- Measure actual current at representative brightness and network activity.
- Select a protected single-cell 3.7 V battery within the board manufacturer's
  recommendations.
- Implement inactivity dimming, display sleep, and battery status.
- Use the official mechanical files for the enclosure.
- Preserve ventilation, antenna clearance, USB access, reset access, SD access,
  and battery strain relief.

Battery selection and case design should follow measured firmware behavior, not
precede it.

## Initial decisions

- ESP-IDF and LVGL 9 are the primary software stack.
- MQTT is the normalized application bus.
- Direct MQTT and MQTT over WebSocket are transport choices, not separate
  application integrations.
- Internal NVS stores small durable settings; microSD is optional and reserved
  for large assets, exports, or caches.
- Pages consume a central typed state store and do not call network APIs.
- The first implementation milestone is the offline home/settings shell.

## Implementation status

As of 2026-12-21, Milestones 0 to 3 are largely in place and Milestones 4 and 5
are partly done (home controls, cameras, device monitoring, energy and to-do
pages). Not started: alerts, OTA and rollback, watchdog policy, secure boot and
flash encryption, inactivity dimming, continuous gateway deployment. The current,
detailed state is in the "Current status" section of [AGENTS.md](../AGENTS.md).
