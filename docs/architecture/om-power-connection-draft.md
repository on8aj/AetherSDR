# OM Power connection — local draft, not ready for submission (#7650)

Depends on the protocol-only branch. This draft uses the existing decoder and
passive single-byte telemetry. It does not expose a UI, poll with undocumented
commands, convert power into watts, or control the physical PTT line.

The operator's receive-only log dated 2026-11-25 shows a successful TCP
connection to port 10001 and repeated 0x80, 0x30 and 0x57 bytes. This is
observed traffic, not proof of all command semantics. The original log is not
included because it contains station network details. Manufacturer document
revision and original prototype provenance remain open as in the PR1 note.

## Safety decisions in this draft

- The radio state starts unknown and must be refreshed by the future radio
  integration at least every two seconds. TX, Tune, unknown and expired RX
  refuse every command at the connection layer. This is software gating, not
  an independent hardware interlock; it cannot protect against RF beginning
  after an accepted write.
- Socket reconnection is passive, after three seconds; no writes are replayed.
  A five-second connection deadline is used. Disconnect invalidates telemetry
  and radio state. A latched fault is not erased by disconnect or a zero sample.
- Power telemetry is fresh for two seconds, mode for ten seconds. Last mode
  and freshness are separate. Acknowledgment bytes are not live modes.
- Power-on and power-off are intentionally disabled pending verification of
  safe state inference. Standby, operate and reset have additional state gates;
  only one explicit command is permitted per session in this draft because
  completion correlation remains unverified. This is not a usable replacement
  for the existing prototype. The next revision must implement and test
  completion/timeout semantics before hardware use.
- No history requests: framing remains unresolved. No automatic key-up or
  transmit commands are implemented. The physical Flex PTT line is unchanged.

## Validation

The loopback test exercises passive telemetry, all-command refusal in unknown,
TX and Tune, fault latching, a single explicit reset, reconnect without replay,
and expiry. Further tests (including stale mode with continuing power samples,
acknowledgment ordering, partial traffic, manual disconnect and repeated socket
errors) and actual radio state wiring are required before submission. This
package has not been compiled or run in the target Qt environment yet.
