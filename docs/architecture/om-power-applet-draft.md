# OM Power applet and peripheral integration (RFC #7650)

Status: local review candidate, 2026-12-06. Maintainer approval is pending.
This contribution builds on the protocol and TCP connection layers. It does
not include watt calibration, model-specific output scales or amplifier
history requests.

## Integration

- `OmPowerApplet` uses `CanonApplet`, `HGauge`, shared amplifier styles and
  `ThemeManager`. The applet is registered in the Amplifiers category.
- Radio Setup / Peripherals stores the manual endpoint in the existing
  peripheral settings structure. The default TCP port is 10001. Connection
  and automatic reconnect use the connection layer.
- `MainWindow_Wiring.cpp` connects telemetry, radio state, command requests
  and recovery to the applet. The radio meter supplies drive power in watts.
- The physical PTT line is unchanged. No radio key-up command is introduced.

## Presentation

The output meter displays dimensionless raw samples (0-127), not watts.
Unavailable readings show `--` without changing the meter footprint.
Drive is a separate 0-100 W display. Stale mode is labelled last known.
TCP ONLINE does not imply amplifier power-on. Active command buttons follow
fresh reported state rather than the last click. Active fills are softened
using theme colors, with three-pixel borders; inactive controls retain a
neutral background and colored outline. A latched fault flashes the reset
control. No physical OFF state is inferred from silence or an acknowledgement.
Calibration and ACT/AVG/PEAK/MAX statistics are deferred.

## Command and recovery policy

The five command buttons issue direct operator requests, without an extra
arming step. Eligibility is checked against radio state, telemetry, pending
command and storage state. The connection layer rechecks before writing.
Power-on is an explicit operator request, not an inference from silence.
TX, Tune and unknown or expired radio state block commands. The radio-state
row is hidden in normal presentation; the underlying checks remain active.
The radio-state integration and cached telemetry do not provide an atomic
RF interlock. Independent station protection remains necessary.

See the connection-layer design note for the ten-second response deadline,
bounded Standby/Operate retries, persistent journal and recovery conditions.
No automatic command replay across sessions is allowed. Recovery requires
explicit operator acknowledgement after independent verification of the
actual amplifier state. Acknowledgement does not send an amplifier command.
Do not delete the command journal to bypass uncertain state.

## Validation and remaining work

Windows x64 builds, the 256-input decoder test and TCP regression suite
passed on 2026-12-06. Block 961 verified the tracked source tree against the
operator-approved 936F version after moving onto the final PR2 base; both
CTest targets passed (53.35 seconds). The strict color audit reported no
increase in hardcoded colors or stylesheet call sites.

ON8AJ reported successful physical Power On, Power Off, Standby and Operate
operation on an OM3500A with FlexRadio 6600 after the retry correction, and
approved the final visual layout. Physical Reset Fault and OM2500A operation
remain untested. Linux and macOS builds are not yet verified.

The manual preview and local TCP simulator are development tools. The ten
simulator self-checks exercise the earlier permit logic, not the current
native direct-dispatch handler. They are not automated end-to-end GUI tests.
The standalone preview reports a theme-resource fallback on Windows; the
native application was visually checked separately. No hardware safety
certification or upstream acceptance is claimed.
