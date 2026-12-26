# Remote access plan (not started)

Goal: the panel and a mobile client work away from the home network, without
exposing Home Assistant. Status: plan only; nothing here is built or deployed.

## Decision

- TLS is terminated by Cloudflare. A `cloudflared` tunnel on the server carries
  **MQTT over WebSocket (`wss://`)** to Mosquitto's existing WebSocket listener.
  The panel firmware already accepts `wss://`, so no firmware transport change.
- No inbound port, router forward, or ASA rule is needed (the tunnel is
  outbound only). Port 1883 stays LAN-only.
- Home Assistant is never published (privileged host-network container holding
  device and camera access). Mobile clients reach it only through the broker
  bridge below, or Tailscale.
- Trade-off accepted: Cloudflare can see the traffic, including camera stills
  and command topics.

## Steps

1. **Broker accounts and ACLs (before publishing anything).**
   - One account per client (panel, phone, each future client), long random
     passwords, never shared with the gateway or Home Assistant accounts.
   - Narrowest ACL each: a phone dashboard is read-only and excludes
     `panel/v1/state/camera/#`; only the panel may publish `panel/v1/command/#`
     it needs.
   - Mosquitto has no login lockout, so password strength is the defence.
2. **Tunnel.**
   - Add `cloudflared` to the Portainer stack (token from the stack environment,
     never in the repository), route a hostname to the broker's WebSocket
     listener only. Do not route the plaintext or admin listeners.
   - Consider Cloudflare Access in front. Check first whether the panel's
     MQTT client can send the extra headers a service token needs; if it
     cannot, rely on broker auth plus rate limiting rules on the hostname.
3. **Panel.**
   - Provision the `wss://` URI. The certificate is Cloudflare's public one, so
     the public CA bundle should verify it (confirm the bundle is enabled in
     `sdkconfig.defaults`; no private CA needed).
   - Keep the MQTT keepalive under Cloudflare's WebSocket idle timeout
     (about 100 s) so the connection is not dropped.
   - Test on the device: connect, retained state, a 512 KiB camera still
     through the tunnel, reconnect after Wi-Fi loss. Check free internal RAM
     with TLS up (about 22 KB free today; TLS buffers are in PSRAM).
4. **Gateway.** Keeps `localhost` on the server; unchanged.
5. **Mobile client.** In order of effort:
   1. Home Assistant MQTT-discovery bridge from the gateway (needs extra raw
      numeric fields in the device summaries) so the HA Android app shows the
      dashboards and receives push alerts. HA stays private; the phone uses
      Tailscale or Nabu Casa for HA itself.
   2. A PWA reading MQTT over `wss://` (read-only account).
   3. A native Android app only if the above fall short.
6. **Review.** Re-read the ACLs, confirm only the WebSocket route is published,
   and test that a wrong password and a read-only account cannot publish.

## Open questions

- Does the panel need to work off-site, or only the phone? The phone alone can
  use Tailscale with nothing published; the tunnel is only needed for the panel
  or for phones without Tailscale.
- Cloudflare Access feasibility for the panel (custom headers).
- Whether to keep the LAN broker TLS work (`deploy/tls`, `PANEL_BROKER_CA`,
  `MQTT_CA_FILE`) for in-house `mqtts://`; it is untried on the panel and
  independent of this plan.
- Also unconfirmed: whether Portainer's own public hostname is protected
  (Cloudflare Access or MFA).
