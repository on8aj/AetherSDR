#include "OmPowerApplet.h"
#include "AmpAppletStyles.h"
#include "HGauge.h"
#include "core/ThemeManager.h"

#include <QColor>
#include <QGridLayout>
#include <QStackedLayout>
#include <QSizePolicy>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>
#include <cmath>
#include <algorithm>
#include <QStringList>

namespace AetherSDR {
namespace {
QString outlinedButton(const QString& base, const QString& border = QStringLiteral("{{color.text.primary}}"))
{
    // Keep the shared amp style; disabled preview controls remain visibly bounded.
    return base + QStringLiteral("QPushButton { border: 1px solid %1; padding: 4px; }"
                                 "QPushButton:disabled { border: 1px solid {{color.border.subtle}}; background: {{color.background.0}}; color: {{color.text.disabled}}; }").arg(border);
}
QString statusPill(AmpPillState state)
{
    QString foreground = QStringLiteral("{{color.text.secondary}}");
    QString background = QStringLiteral("{{color.background.1}}");
    switch (state) {
    case AmpPillState::OperateRx:
        foreground = QStringLiteral("{{color.accent.success}}");
        break;
    case AmpPillState::OperateTx:
        foreground = QStringLiteral("{{color.accent.danger}}");
        break;
    case AmpPillState::Standby:
        foreground = QStringLiteral("{{color.accent.warning}}");
        break;
    default:
        break;
    }
    return QStringLiteral("QLabel { background: %1; color: %2; border: 1px solid %2; "
                          "border-radius: 3px; font-size: 9px; font-weight: bold; padding: 2px 6px; }")
        .arg(background, foreground);
}
QString commandButtonStyle(QWidget* scope, int index, bool selected, bool blink = false)
{
    const QString green = QStringLiteral("{{color.accent.success}}");
    const QString red = QStringLiteral("{{color.accent.danger}}");
    const QString amber = QStringLiteral("{{color.accessory.key.standby.foreground}}");
    const QString accent = index == 2 ? amber : (index == 0 || index == 3 ? green : red);
    const QString dark = QStringLiteral("{{color.background.0}}");
    const QString accentKey = index == 2 ? QStringLiteral("color.accessory.key.standby.foreground")
        : (index == 0 || index == 3 ? QStringLiteral("color.accent.success")
                                   : QStringLiteral("color.accent.danger"));
    const QColor activeColor = ThemeManager::instance().color(scope, accentKey);
    // Derive a softer fill from the current theme; keep the semantic border intact.
    const QString fill = activeColor.isValid() ? activeColor.darker(125).name() : accent;
    const QString bg = selected && (index != 4 || blink) ? fill : dark;
    const QString fg = selected && (index != 4 || blink) ? dark : accent;
    const QString disabledBg = selected ? bg : dark;
    const QString width = selected ? QStringLiteral("3") : QStringLiteral("1");
    const QString padding = selected ? QStringLiteral("2") : QStringLiteral("4");
    return QStringLiteral(
        "QPushButton { background: %1; color: %2; border: %3px solid %4; "
        "border-radius: 3px; padding: %5px; font-size: 10px; font-weight: bold; }"
        "QPushButton:disabled { background: %6; color: %2; border: %3px solid %4; }"
        "QPushButton:enabled:hover { background: %1; color: %2; }"
        "QPushButton:focus { border-style: dotted; }")
        .arg(bg, fg, width, accent, padding, disabledBg);
}
// Keep the meter footprint stable without presenting missing data as zero.
QStackedLayout* meterSlot(QVBoxLayout* layout, HGauge* gauge, QWidget* parent)
{
    auto* frame = new QWidget(parent);
    frame->setFixedHeight(gauge->height());
    frame->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    auto* stack = new QStackedLayout(frame);
    stack->setContentsMargins(0, 0, 0, 0);
    stack->addWidget(gauge);
    auto* unavailable = new QLabel(QStringLiteral("--"), frame);
    unavailable->setAlignment(Qt::AlignCenter);
    unavailable->setAccessibleName(QObject::tr("Meter reading unavailable"));
    ThemeManager::instance().applyStyleSheet(unavailable, QStringLiteral(
        "QLabel { background: {{color.background.2}}; color: {{color.text.primary}}; border: 1px solid {{color.text.primary}}; border-radius: 2px; }"));
    stack->addWidget(unavailable);
    layout->addWidget(frame);
    return stack;
}
QString modeText(OmPower::EventKind mode)
{
    using K = OmPower::EventKind;
    switch (mode) {
    case K::WarmingUp: return QObject::tr("WARMING UP");
    case K::StandbyUnavailable: return QObject::tr("STANDBY (not ready)");
    case K::StandbyReady: return QObject::tr("STANDBY");
    case K::Operate: return QObject::tr("OPERATE");
    case K::FatalFault: return QObject::tr("FAULT");
    default: return QObject::tr("UNKNOWN");
    }
}
}

OmPowerApplet::OmPowerApplet(QWidget* parent) : CanonApplet(parent)
{
    m_faultBlinkTimer.setInterval(500);
    connect(&m_faultBlinkTimer, &QTimer::timeout, this, [this]() {
        m_faultBlink = !m_faultBlink;
        updateFaultButton();
    });
    setObjectName(QStringLiteral("omPowerApplet"));
    // The existing applet-panel container owns visibility and closing.
    setCloseButtonVisible(false);
    ThemeManager::instance().applyStyleSheet(bodyWidget(), QStringLiteral(
        "QWidget#canonBody { background: transparent; }"
        "QLabel { color: {{color.canon.inkSoft}}; }"));
    auto* layout = new QVBoxLayout(bodyWidget());
    layout->setContentsMargins(6, 6, 6, 6);
    layout->setSpacing(3);
    layout->setAlignment(Qt::AlignTop);
    auto* heading = new QLabel(tr("OM POWER"), this);
    layout->addWidget(heading);
    m_link = new QLabel(this);
    m_link->setAccessibleName(tr("TCP connection status"));
    layout->addWidget(m_link);
    m_radioSafety = new QLabel(this);
    m_radioSafety->setAccessibleName(tr("Radio safety status"));
    layout->addWidget(m_radioSafety);
    m_radioSafety->setFixedHeight(21);
    m_radioSafety->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setRadioSafety(QString(), 0);
    m_driveText = new QLabel(this);
    m_driveText->setAccessibleName(tr("Radio drive readout"));
    layout->addWidget(m_driveText);
    m_drive = new HGauge(0, 100, 101, QString(), QStringLiteral("W"),
        {{0, QStringLiteral("0")}, {50, QStringLiteral("50")}, {100, QStringLiteral("100")}}, this);
    m_drive->setWindowPeakEnabled(false);
    m_drive->setAccessibleName(tr("Radio forward drive power in watts"));
    m_driveStack = meterSlot(layout, m_drive, this);
    m_outputText = new QLabel(this);
    m_outputText->setAccessibleName(tr("Uncalibrated output readout"));
    layout->addWidget(m_outputText);
    // Raw counts are not watts and have no established warning thresholds.
    m_output = new HGauge(0, 127, 128, QString(), QString(),
        {{0, QStringLiteral("0")}, {32, QStringLiteral("32")}, {64, QStringLiteral("64")},
         {96, QStringLiteral("96")}, {127, QStringLiteral("127")}}, this);
    m_output->setAccessibleName(tr("Uncalibrated amplifier output, raw 0 to 127"));
    m_output->setWindowPeakEnabled(false);
    m_outputStack = meterSlot(layout, m_output, this);
    m_mode = new QLabel(this);
    m_mode->setAccessibleName(tr("Amplifier mode"));
    m_fault = new QLabel(this);
    m_fault->setAccessibleName(tr("Amplifier fault status"));
    layout->addWidget(m_mode);
    layout->addWidget(m_fault);
    m_commandStatus = new QLabel(this);
    m_commandStatus->setAccessibleName(tr("Amplifier command status"));
    m_commandStatus->setWordWrap(true);
    layout->addWidget(m_commandStatus);
    m_commandStatus->hide();
    m_ackCommandButton = new QPushButton(tr("RECOVER / ACKNOWLEDGE COMMAND STATUS"), this);
    ThemeManager::instance().applyStyleSheet(m_ackCommandButton, outlinedButton(ampNeutralBtnStyle()));
    layout->addWidget(m_ackCommandButton);
    m_ackCommandButton->setEnabled(false);
    m_ackCommandButton->setAccessibleDescription(tr("No interrupted command ready for acknowledgement."));
    connect(m_ackCommandButton, &QPushButton::clicked, this, &OmPowerApplet::acknowledgeCommandRequested);
    for (auto* status : {m_link, m_mode, m_fault}) {
        status->setFixedHeight(21);
        status->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    }
    auto* controls = new QGridLayout;
    const QStringList labels{tr("POWER ON"), tr("POWER OFF"), tr("STANDBY"), tr("OPERATE"), tr("RESET FAULT")};
    for (int i = 0; i < labels.size(); ++i) {
        auto* button = new QPushButton(labels.at(i), this);
        m_controls[i] = button;
        connect(button, &QPushButton::clicked, this, [this, i]() { emit commandRequested(i); });
        button->setMinimumHeight(28);
        ThemeManager::instance().applyStyleSheet(button, commandButtonStyle(button, i, false));
        button->setEnabled(false);
        button->setAccessibleDescription(tr("Command blocked until radio, amplifier and session checks pass."));
        if (i < 2) {
            controls->addWidget(button, 0, i * 3, 1, 3);
        } else {
            controls->addWidget(button, 1, (i - 2) * 2, 1, 2);
        }
    }
    layout->addLayout(controls);
    auto* footer = new QHBoxLayout;
    m_linkButton = new QPushButton(tr("Connect"), this);
    m_linkButton->setEnabled(false);
    connect(m_linkButton, &QPushButton::clicked, this, &OmPowerApplet::connectionToggleRequested);
    m_linkButton->setAccessibleDescription(tr("Configure the amplifier endpoint in Peripherals first."));
    ThemeManager::instance().applyStyleSheet(m_linkButton, outlinedButton(ampNeutralBtnStyle()));
    footer->addWidget(m_linkButton);
    layout->addLayout(footer);
    setSnapshot(false, {}, {}, false, false);
    setDrivePower({});
}

void OmPowerApplet::setSnapshot(bool connected, std::optional<int> raw,
                                std::optional<OmPower::EventKind> mode,
                                bool modeFresh, bool faultLatched)
{
    m_link->setText(connected ? tr("TCP ONLINE") : tr("TCP OFFLINE"));
    m_linkButton->setText(connected ? tr("Disconnect") : tr("Connect"));
    ThemeManager::instance().applyStyleSheet(m_link, connected ? statusPill(AmpPillState::OperateRx) : QStringLiteral("QLabel { color: {{color.accent.offline}}; border: 1px solid {{color.border.subtle}}; padding: 2px 6px; }"));
    const bool valid = connected && raw && *raw >= 0 && *raw <= 127;
    m_outputText->setText(valid ? tr("OUTPUT RAW: %1 / 127 (uncalibrated)").arg(*raw)
                                : tr("OUTPUT RAW: -- (unavailable)"));
    if (valid) {
        m_output->setValue(float(*raw));
    } else {
        m_output->clearPeak();
        m_output->setValueImmediate(0);
    }
    m_outputStack->setCurrentIndex(valid ? 0 : 1);
    QString text = tr("UNKNOWN");
    if (connected && mode) {
        text = modeText(*mode);
        if (!modeFresh) {
            text = tr("%1 (last known)").arg(text);
        }
    }
    m_mode->setText(text);
    // Do not infer radio RX/TX or display a stale mode as live green.
    // A fresh reported OPERATE is a mode, not proof of radio RX or TX.
    const bool liveOperate = connected && modeFresh && mode == OmPower::EventKind::Operate && !faultLatched;
    const bool liveStandby = connected && modeFresh && mode == OmPower::EventKind::StandbyReady && !faultLatched;
    auto& theme = ThemeManager::instance();
    const QString standbyLabel = QStringLiteral("QLabel { background: {{color.accessory.key.standby.background}}; color: {{color.accessory.key.standby.foreground}}; border: 1px solid {{color.accessory.key.standby.foreground}}; border-radius: 3px; padding: 2px 6px; font-weight: bold; }");
    const bool liveFault = connected && modeFresh && mode == OmPower::EventKind::FatalFault;
    theme.applyStyleSheet(m_mode, liveOperate ? statusPill(AmpPillState::OperateRx)
        : liveStandby ? standbyLabel : statusPill(liveFault ? AmpPillState::OperateTx : AmpPillState::Neutral));
    // Highlight confirmed telemetry, never the last clicked command.
    const bool liveOn = connected && modeFresh && mode.has_value();
    theme.applyStyleSheet(m_controls[0], commandButtonStyle(m_controls[0], 0, liveOn));
    // The protocol does not confirm physical OFF; never infer it from silence.
    theme.applyStyleSheet(m_controls[1], commandButtonStyle(m_controls[1], 1, false));
    theme.applyStyleSheet(m_controls[2], commandButtonStyle(m_controls[2], 2, liveStandby));
    theme.applyStyleSheet(m_controls[3], commandButtonStyle(m_controls[3], 3, liveOperate));
    if (m_faultLatched != faultLatched) {
        m_faultLatched = faultLatched;
        m_faultBlink = faultLatched;
        if (faultLatched) {
            m_faultBlinkTimer.start();
        } else {
            m_faultBlinkTimer.stop();
        }
        updateFaultButton();
    }
    m_fault->setText(faultLatched ? tr("FAULT LATCHED") : tr("No latched fault reported"));
    theme.applyStyleSheet(m_fault, statusPill(faultLatched ? AmpPillState::OperateTx : AmpPillState::Neutral));
}

void OmPowerApplet::setCommandAcknowledgement(bool visible, bool enabled)
{
    m_ackCommandButton->setAccessibleDescription(visible && enabled
        ? tr("Acknowledge only after independently checking the amplifier state.")
        : tr("No interrupted command ready for acknowledgement."));
    m_ackCommandButton->setVisible(visible);
    m_ackCommandButton->setEnabled(visible && enabled);
}

void OmPowerApplet::setCommandStatus(const QString& text, bool timedOut)
{
    m_commandStatus->setText(text);
    ThemeManager::instance().applyStyleSheet(m_commandStatus, timedOut ? statusPill(AmpPillState::OperateTx) : QStringLiteral("QLabel { background: {{color.background.warning}}; color: {{color.accent.warning}}; border: 1px solid {{color.accent.warning}}; border-radius: 3px; font-size: 9px; font-weight: bold; padding: 2px 6px; }"));
    m_commandStatus->setVisible(!text.isEmpty());
}

void OmPowerApplet::setRadioSafety(const QString& text, int state)
{
    m_radioSafety->setText(tr("RADIO: %1").arg(text));
    m_radioSafety->setVisible(!text.isEmpty());
    auto& theme = ThemeManager::instance();
    if (state == 1) {
        theme.applyStyleSheet(m_radioSafety, statusPill(AmpPillState::OperateRx));
    } else if (state == 2) {
        theme.applyStyleSheet(m_radioSafety, statusPill(AmpPillState::OperateTx));
    } else {
        theme.applyStyleSheet(m_radioSafety, QStringLiteral("QLabel { background: {{color.background.2}}; color: {{color.accent.warning}}; border: 1px solid {{color.accent.warning}}; border-radius: 3px; padding: 2px 6px; font-weight: bold; }"));
    }
}

void OmPowerApplet::setConnectionControl(bool configured, bool connected, bool requested)
{
    m_linkButton->setEnabled(configured || connected || requested);
    m_linkButton->setText(connected ? tr("Disconnect") : requested ? tr("Cancel") : tr("Connect"));
    m_linkButton->setToolTip(tr("Manage TCP connection only. Does not switch amplifier power."));
    m_linkButton->setAccessibleDescription(configured || connected || requested
        ? tr("Manage TCP connection only. Does not switch amplifier power.")
        : tr("Configure the amplifier endpoint in Peripherals first."));
}

void OmPowerApplet::setCommandEnabled(int commandIndex, bool enabled)
{
    if (commandIndex < 0 || commandIndex >= static_cast<int>(m_controls.size())) {
        return;
    }
    auto* button = m_controls[commandIndex];
    button->setEnabled(enabled);
    m_controls[commandIndex]->setAccessibleDescription(enabled
        ? tr("Command available. Click to send a request subject to current checks.")
        : tr("Command blocked by current radio, amplifier or session checks."));
}

void OmPowerApplet::updateFaultButton()
{
    ThemeManager::instance().applyStyleSheet(m_controls[4],
        commandButtonStyle(m_controls[4], 4, m_faultLatched, m_faultBlink));
}

void OmPowerApplet::setDrivePower(std::optional<double> watts)
{
    const bool valid = watts && std::isfinite(*watts) && *watts >= 0;
    m_driveText->setText(valid ? tr("DRIVE: %1 W").arg(*watts, 0, 'f', 1) : tr("DRIVE: -- (unavailable)"));
    if (valid) {
        m_drive->setValue(float(std::min(*watts, 100.0)));
    } else {
        m_drive->clearPeak();
        m_drive->setValueImmediate(0);
    }
    m_driveStack->setCurrentIndex(valid ? 0 : 1);
}
} // namespace AetherSDR
