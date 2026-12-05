# OM Power connection layer (RFC #7650)

## Scope

Stacked on the protocol-only contribution. This layer implements TCP transport, passive telemetry, reconnect and explicit single-command dispatch. It adds no applet, radio integration, calibration or keying path. The command API is exercised by loopback tests only in this contribution. It is not approval for live operation.

## State and command handling

TCP connection status does not establish amplifier power state. Power and mode samples expire; missing data is unknown. A caller must supply current authoritative radio state. TX, Tune, Unknown and expired radio state block commands. Mode-dependent commands additionally require recent zero output. Power-on from unknown state requires explicit operator confirmation; silence is not proof of physical shutdown. Power-off from standby or operate requires recent zero output and RX. An acknowledgement is not proof of physical shutdown. Faults remain latched across reconnect; reset completion requires a matching pending reset, acknowledgement, zero fault and suitable fresh mode. No automatic command replay or key-up is implemented.

TCP keepalive is requested with Qt 6.12 socket options. Actual timing depends on platform and network. Command timeout is five seconds; late responses do not release a timed-out command. One pending command blocks further sends. A session change invalidates telemetry and preserves uncertainty about a pending command.

## Persistent recovery

The caller supplies a journal path. QLockFile prevents concurrent use of the same journal; QSaveFile writes the pending record before any socket write, without direct-write fallback. A pending record restored after restart blocks new commands. Manual acknowledgement requires matching endpoint, fresh RX and zero output and sends no device command. Storage errors fail closed. The lock is RAII-owned. This is a local recovery journal, not a hardware interlock or a guarantee against filesystem loss, deletion or a different client/profile. The caller must provide an appropriate application-owned path and authoritative RX state.

## Evidence and limitations

The byte definitions originate in the manufacturer manual described in the protocol design note. TCP port 10001 was exercised on ON8AJ's OM3500A. The previous integration branch passed Windows loopback tests for reconnect, command completion, timeout, fault reset, direct shutdown from operate, persistence and filesystem failures. Tests use disposable journal locations and a local mock peer. This review branch must be built and tested separately. The actual firmware response timing and live command integration remain unvalidated in this branch; OM2500A and Linux/macOS remain unvalidated. Physical PTT is unchanged. RX telemetry and software checks are not an independent RF inhibit. Any future live control requires separate hardware validation and maintainer review.
