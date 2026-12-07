#include "gui/OmPowerApplet.h"
#include <QApplication>
#include <QTimer>
#include <QPalette>
#include <QSlider>
#include <QLabel>
#include <QVBoxLayout>
#include <QCheckBox>
#include <QPushButton>
#include "core/ThemeManager.h"
#include "core/OmPowerConnection.h"
#include <QTcpServer>
#include <QHostAddress>
#include <QTemporaryDir>
#include <QPointer>
#include <QComboBox>
#include <QPlainTextEdit>
#include <QMessageBox>
#include <QElapsedTimer>
#include <QDateTime>
#include <QDir>
#include <QTemporaryFile>
#include <QDebug>
#include <array>

// Test-only, in-process TCP server: binds exclusively to loopback, with a
// random port and a temporary command journal. Never connects to a real radio.
// A test-session permit, deliberately not wired to production hardware.
// A new permit is required after ANY invalidation, even in the same TCP session.
struct OmPowerSimPermit {
    bool armed = false;
    quint64 session = 0;
    quint64 generation = 0;
    bool observedActive = false;
    void arm(quint64 current, bool active) {
        ++generation; session = current; observedActive = active; armed = true;
    }
    void revoke() { if (armed) { armed = false; ++generation; } }
    bool valid(quint64 current, bool connected, bool rx, bool healthy, bool telemetryOk) const {
        return armed && session == current && connected && rx && healthy && telemetryOk;
    }
};

static int testOmPowerSimPermit()
{
    OmPowerSimPermit p;
    int failures = 0;
    auto check = [&](bool ok, const char* message) {
        qInfo().noquote() << (ok ? "[ OK ]" : "[FAIL]") << message;
        if (!ok) ++failures;
    };
    check(!p.valid(1, true, true, true, true), "Session starts disarmed");
    p.arm(1, false);
    check(p.valid(1, true, true, true, true), "Explicit permit accepted");
    const auto oldGeneration = p.generation;
    check(!p.valid(2, true, true, true, true), "Different TCP session blocked");
    check(!p.valid(1, false, true, true, true), "Disconnected blocked");
    check(!p.valid(1, true, false, true, true), "TX/TUNE/UNKNOWN blocked");
    check(!p.valid(1, true, true, false, true), "Storage/command uncertainty blocked");
    check(!p.valid(1, true, true, true, false), "Missing active telemetry blocked");
    p.revoke();
    check(!p.valid(1, true, true, true, true), "No automatic rearm when conditions recover");
    p.arm(1, true);
    check(p.valid(1, true, true, true, true) && p.generation != oldGeneration, "Old confirmation cannot use new permit");
    p.revoke();
    check(!p.armed, "Manual revocation");
    return failures ? 1 : 0;
}

static int runTcpSimulator(QApplication& app)
{
    using Connection = AetherSDR::OmPowerConnection;
    using Cmd = Connection::Command;
    using Radio = Connection::RadioState;
    const std::array<Cmd, 5> commands{Cmd::PowerOn, Cmd::PowerOff,
                                     Cmd::Standby, Cmd::Operate, Cmd::ResetFault};
    const QStringList names{QStringLiteral("POWER ON"), QStringLiteral("POWER OFF"),
                            QStringLiteral("STANDBY"), QStringLiteral("OPERATE"),
                            QStringLiteral("RESET FAULT")};
    QTemporaryDir storage;
    QTcpServer server;
    if (!storage.isValid() || !server.listen(QHostAddress::LocalHost, 0)) {
        QMessageBox::critical(nullptr, QStringLiteral("OM Power simulator"), QStringLiteral("Cannot initialize local simulator."));
        return 1;
    }
    Connection connection;
    connection.setCommandStatePath(storage.filePath(QStringLiteral("command-state.json")));
    if (connection.commandStorageError()) return 1;
    connection.setAutoReconnect(false);
    AetherSDR::OmPowerApplet widget;
    widget.setWindowTitle(QStringLiteral("OM Power - TCP SIMULATOR ONLY"));
    QObject::connect(&connection, &Connection::powerSampleReceived,
                     &widget, &AetherSDR::OmPowerApplet::recordPowerSample);
    QWidget controls;
    controls.setWindowTitle(QStringLiteral("Local simulated amplifier - NO HARDWARE"));
    auto* layout = new QVBoxLayout(&controls);
    auto* endpoint = new QLabel(QStringLiteral("Loopback 127.0.0.1:%1 | Simulated radio only").arg(server.serverPort()));
    auto* radio = new QComboBox;
    radio->addItems({QStringLiteral("RX"), QStringLiteral("TX"), QStringLiteral("TUNE"), QStringLiteral("UNKNOWN")});
    auto* armButton = new QPushButton(QStringLiteral("ARM LOCAL SIMULATION"));
    auto* permitStatus = new QLabel(QStringLiteral("DISARMED"));
    auto* injectFault = new QPushButton(QStringLiteral("Inject simulated fault"));
    auto* dropResponse = new QCheckBox(QStringLiteral("Suppress next command response and telemetry"));
    auto* resume = new QPushButton(QStringLiteral("Resume telemetry"));
    auto* disconnect = new QPushButton(QStringLiteral("Drop TCP connection"));
    auto* history = new QPlainTextEdit;
    history->setReadOnly(true);
    history->setMaximumBlockCount(200);
    layout->addWidget(endpoint);
    layout->addWidget(radio);
    auto* rawSlider = new QSlider(Qt::Horizontal, &controls);
    rawSlider->setRange(0, 127);
    rawSlider->setAccessibleName(QStringLiteral("Simulated output RAW"));
    auto* rawLabel = new QLabel(QStringLiteral("Simulated RAW: 0 / 127"), &controls);
    layout->addWidget(rawLabel);
    layout->addWidget(rawSlider);
    QObject::connect(rawSlider, &QSlider::valueChanged, &controls, [rawLabel](int raw) {
        rawLabel->setText(QStringLiteral("Simulated RAW: %1 / 127").arg(raw));
    });
    layout->addWidget(armButton);
    layout->addWidget(permitStatus);
    layout->addWidget(injectFault);
    layout->addWidget(dropResponse);
    layout->addWidget(resume);
    layout->addWidget(disconnect);
    layout->addWidget(history);
    QTemporaryFile audit(QDir::tempPath() + QStringLiteral("/om-power-sim-XXXXXX.log"));
    audit.setAutoRemove(false);
    if (!audit.open()) {
        QMessageBox::critical(&controls, QStringLiteral("Simulator only"), QStringLiteral("Cannot open simulator audit log."));
        return 1;
    }
    auto* auditPath = new QLabel(QStringLiteral("Audit: %1").arg(audit.fileName()));
    auditPath->setTextInteractionFlags(Qt::TextSelectableByMouse);
    auditPath->setWordWrap(true);
    layout->addWidget(auditPath);
    OmPowerSimPermit permit;
    bool auditFailed = false;
    auto log = [&](const QString& line) {
        const QString stamped = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs) + QStringLiteral(" ") + line;
        history->appendPlainText(stamped);
        const auto bytes = (stamped + QLatin1Char('\n')).toUtf8();
        if (!auditFailed && (audit.write(bytes) != bytes.size() || !audit.flush())) {
            auditFailed = true;
            permit.revoke();
            history->appendPlainText(QStringLiteral("AUDIT WRITE ERROR - CONTROL BLOCKED"));
        }
    };
    log(QStringLiteral("LOOPBACK SIMULATOR ONLY - started disarmed"));
    QPointer<QTcpSocket> peer;
    char mode = 0; // 0 = simulated power off; W, S, O = active modes.
    bool fault = false;
    bool silence = false;
    QElapsedTimer warmup;
    auto sendTelemetry = [&] {
        if (!peer || peer->state() != QAbstractSocket::ConnectedState || silence || !mode) return;
        if (mode == 'W' && warmup.isValid() && warmup.elapsed() >= 1500) mode = 'S';
        QByteArray telemetry;
        telemetry.append(char(0x80 + (mode == 'O' ? rawSlider->value() : 0)));
        telemetry.append(mode);
        telemetry.append(fault ? '1' : '0');
        peer->write(telemetry);
    };
    auto currentRadio = [&] {
        switch (radio->currentIndex()) {
        case 0: return Radio::Receive;
        case 1: return Radio::Transmit;
        case 2: return Radio::Tune;
        default: return Radio::Unknown;
        }
    };
    auto healthy = [&] {
        return !auditFailed && !connection.commandStorageError() && !connection.commandInterrupted() && !connection.commandTimedOut();
    };
    auto telemetryOk = [&] {
        // Silence is expected before an explicitly confirmed power-on, and
        // during a pending command. Pending commands still block further sends.
        if (connection.commandPending()) return true;
        if (!permit.observedActive && !connection.lastMode().has_value()) return true;
        return connection.modeFresh() && connection.rawPower().has_value();
    };
    auto permitValid = [&] {
        return permit.valid(connection.sessionGeneration(), connection.isConnected(),
                            connection.currentRadioState() == Radio::Receive && currentRadio() == Radio::Receive,
                            healthy(), telemetryOk());
    };
    auto revoke = [&](const QString& reason) {
        if (!permit.armed) return;
        permit.revoke();
        log(QStringLiteral("DISARMED: ") + reason);
    };
    QString lastObserved;
    auto refresh = [&] {
        if (connection.modeFresh() && permit.armed) permit.observedActive = true;
        if (permit.armed && !permitValid()) revoke(QStringLiteral("session, radio, telemetry or command state changed"));
        const auto modeEvent = connection.lastMode();
        const QString observed = QStringLiteral("link=%1 radio=%2 mode=%3 modeFresh=%4 raw=%5 pending=%6 timeout=%7 interrupted=%8 fault=%9 ack=%10")
            .arg(connection.isConnected()).arg(int(connection.currentRadioState()))
            .arg(modeEvent ? int(*modeEvent) : -1).arg(connection.modeFresh())
            .arg(connection.rawPower().value_or(-1)).arg(connection.commandPending())
            .arg(connection.commandTimedOut()).arg(connection.commandInterrupted()).arg(connection.faultLatched())
            .arg(connection.lastPowerAcknowledgement() ? int(*connection.lastPowerAcknowledgement()) : -1);
        if (observed != lastObserved) { lastObserved = observed; log(QStringLiteral("OBSERVED ") + observed); }
        const bool armed = permitValid();
        permitStatus->setText(auditFailed ? QStringLiteral("AUDIT ERROR - BLOCKED") : armed ? QStringLiteral("ARMED - LOOPBACK ONLY") : QStringLiteral("DISARMED - explicit arm required"));
        armButton->setText(armed ? QStringLiteral("DISARM LOCAL SIMULATION") : QStringLiteral("ARM LOCAL SIMULATION"));
        bool anyAvailable = false;
        for (int i = 0; i < int(commands.size()); ++i)
            anyAvailable = anyAvailable || connection.commandAvailable(commands[i], i == 0);
        armButton->setEnabled(armed || (healthy() && connection.isConnected() && currentRadio() == Radio::Receive && connection.currentRadioState() == Radio::Receive && anyAvailable));
        widget.setSnapshot(connection.isConnected(), connection.rawPower(), connection.lastMode(),
                           connection.modeFresh(), connection.faultLatched());
        widget.setDrivePower(0.0);
        switch (connection.currentRadioState()) {
        case Radio::Receive: widget.setRadioSafety(QStringLiteral("SIM RX - RADIO CHECK OK"), 1); break;
        case Radio::Transmit: widget.setRadioSafety(QStringLiteral("SIM TX - BLOCKED"), 2); break;
        case Radio::Tune: widget.setRadioSafety(QStringLiteral("SIM TUNE - BLOCKED"), 2); break;
        default: widget.setRadioSafety(QStringLiteral("SIM UNKNOWN - BLOCKED"), 0); break;
        }
        QString status = armed ? QStringLiteral("SIMULATION ARMED - LOOPBACK ONLY") : QStringLiteral("SIMULATION DISARMED");
        if (connection.commandStorageError()) status = QStringLiteral("COMMAND STORAGE ERROR - CONTROL BLOCKED");
        else if (connection.commandInterrupted()) status = QStringLiteral("PREVIOUS COMMAND RESULT UNKNOWN - CONTROL BLOCKED");
        else if (connection.commandPending()) {
            const auto cmd = connection.pendingCommand();
            const QString name = cmd ? names.value(static_cast<int>(*cmd)) : QStringLiteral("COMMAND");
            status = name + (connection.commandTimedOut() ? QStringLiteral(" - TIMEOUT - RESULT UNKNOWN")
                                                           : QStringLiteral(" - WAITING FOR RESPONSE"));
        }
        widget.setCommandStatus(status, connection.commandStorageError() || connection.commandInterrupted() || connection.commandTimedOut());
        widget.setCommandAcknowledgement(connection.commandInterrupted(), connection.canAcknowledgeInterruptedCommand());
        for (int i = 0; i < int(commands.size()); ++i)
            widget.setCommandEnabled(i, armed && connection.commandAvailable(commands[i], i == 0));
        widget.setConnectionControl(true, connection.isConnected(), connection.connectionRequested());
    };
    QObject::connect(&server, &QTcpServer::newConnection, &controls, [&] {
        while (server.hasPendingConnections()) {
            auto* incoming = server.nextPendingConnection();
            if (!incoming) continue;
            if (!incoming->peerAddress().isLoopback() || (peer && peer->state() == QAbstractSocket::ConnectedState)) {
                incoming->abort(); incoming->deleteLater(); continue;
            }
            peer = incoming;
            QObject::connect(incoming, &QTcpSocket::disconnected, incoming, &QObject::deleteLater);
            QObject::connect(incoming, &QTcpSocket::readyRead, &controls, [&, incoming] {
                if (peer.data() != incoming) return;
                const auto bytes = incoming->readAll();
                for (const char byte : bytes) {
                    log(QStringLiteral("TCP received: %1").arg(QChar::fromLatin1(byte)));
                    QByteArray response;
                    bool accepted = false;
                    switch (byte) {
                    case '>': if (!mode) { mode = 'W'; warmup.start(); response.append('>'); accepted = true; } break;
                    case '<': if (mode == 'S' || mode == 'O') { mode = 0; response.append('<'); accepted = true; } break;
                    case 'S': if (mode == 'O') { mode = 'S'; accepted = true; } break;
                    case 'O': if (mode == 'S' && !fault) { mode = 'O'; accepted = true; } break;
                    case 'R': if ((mode == 'S' || mode == 'O') && fault) { fault = false; response.append('G'); accepted = true; } break;
                    default: break;
                    }
                    if (!accepted) { log(QStringLiteral("Simulator rejected command")); continue; }
                    if (dropResponse->isChecked()) {
                        dropResponse->setChecked(false); silence = true;
                        log(QStringLiteral("Command applied in simulator; response suppressed"));
                        continue;
                    }
                    if (!silence) {
                        if (!response.isEmpty()) {
                            const auto queued = incoming->write(response);
                            log(QStringLiteral("TCP reply hex: %1 | queued bytes: %2").arg(QString::fromLatin1(response.toHex())).arg(queued));
                        }
                        sendTelemetry();
                    }
                }
            });
            log(QStringLiteral("Local TCP client connected"));
            sendTelemetry();
        }
    });
    QObject::connect(&connection, &Connection::statusUpdated, &widget, refresh);
    QObject::connect(&connection, &Connection::connected, &widget, [&] { connection.setRadioState(currentRadio()); refresh(); });
    QObject::connect(&connection, &Connection::disconnected, &widget, [&] { log(QStringLiteral("Client disconnected")); refresh(); });
    QObject::connect(&connection, &Connection::connectionFailed, &widget, [&](const QString& error) { log(error); refresh(); });
    QObject::connect(radio, &QComboBox::currentIndexChanged, &widget, [&](int) {
        if (currentRadio() != Radio::Receive) revoke(QStringLiteral("radio left RX"));
        connection.setRadioState(currentRadio());
    });
    QObject::connect(armButton, &QPushButton::clicked, &controls, [&] {
        if (permit.armed) { revoke(QStringLiteral("operator disarmed")); refresh(); return; }
        if (!healthy() || !connection.isConnected() || currentRadio() != Radio::Receive || connection.currentRadioState() != Radio::Receive) return;
        bool anyAvailable = false;
        for (int i = 0; i < int(commands.size()); ++i)
            anyAvailable = anyAvailable || connection.commandAvailable(commands[i], i == 0);
        if (!anyAvailable) return;
        permit.arm(connection.sessionGeneration(), connection.modeFresh());
        log(QStringLiteral("ARMED: explicit operator action, local simulated endpoint only"));
        refresh();
    });
    QObject::connect(injectFault, &QPushButton::clicked, &controls, [&] {
        if (mode == 'S' || mode == 'O') { fault = true; sendTelemetry(); log(QStringLiteral("Simulated fault injected")); }
    });
    QObject::connect(resume, &QPushButton::clicked, &controls, [&] { silence = false; sendTelemetry(); log(QStringLiteral("Telemetry resumed")); });
    QObject::connect(disconnect, &QPushButton::clicked, &controls, [&] { if (peer) peer->abort(); });
    QObject::connect(&widget, &AetherSDR::OmPowerApplet::connectionToggleRequested, &widget, [&] {
        if (connection.isConnected() || connection.connectionRequested()) connection.disconnectNetwork();
        else connection.connectNetwork(QStringLiteral("127.0.0.1"), server.serverPort());
        refresh();
    });
    QObject::connect(&widget, &AetherSDR::OmPowerApplet::commandRequested, &widget, [&](int index) {
        if (index < 0 || index >= int(commands.size())) return;
        const Cmd cmd = commands[index];
        if (!permitValid() || !connection.commandAvailable(cmd, index == 0)) return;
        const auto session = connection.sessionGeneration();
        const auto permitGeneration = permit.generation;
        if (index == 0 && QMessageBox::question(&widget, QStringLiteral("Simulator only"), QStringLiteral("Send POWER ON to the local simulated amplifier?"), QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) return;
        if (session != connection.sessionGeneration() || permitGeneration != permit.generation || !permitValid() || !connection.commandAvailable(cmd, index == 0)) return;
        log(QStringLiteral("OPERATOR REQUEST: ") + names[index]);
        if (!permitValid()) { refresh(); return; }
        const bool sent = connection.sendCommand(cmd, index == 0);
        log(names[index] + (sent ? QStringLiteral(" requested by applet") : QStringLiteral(" blocked")));
        refresh();
    });
    QObject::connect(&widget, &AetherSDR::OmPowerApplet::acknowledgeCommandRequested, &widget, [&] {
        if (!connection.canAcknowledgeInterruptedCommand()) return;
        const auto session = connection.sessionGeneration();
        if (QMessageBox::question(&widget, QStringLiteral("Simulator only"), QStringLiteral("Acknowledge the simulated amplifier state?"), QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) return;
        if (session == connection.sessionGeneration() && currentRadio() == Radio::Receive && connection.acknowledgeInterruptedCommand())
            log(QStringLiteral("Uncertain command acknowledged; no TCP command sent"));
        refresh();
    });
    QTimer tick;
    QObject::connect(&tick, &QTimer::timeout, &controls, [&] { connection.setRadioState(currentRadio()); sendTelemetry(); });
    tick.start(100);
    connection.connectNetwork(QStringLiteral("127.0.0.1"), server.serverPort());
    refresh();
    widget.resize(420, widget.sizeHint().height());
    controls.resize(480, 430);
    widget.show(); controls.show();
    return app.exec();
}

// Original synthetic presentation demo, available without --tcp-simulator.
int main(int argc, char** argv)
{
    QApplication app(argc, argv);
    app.setOrganizationName(QStringLiteral("OMPowerPreview"));
    app.setApplicationName(QStringLiteral("OmPowerSimulator"));
    // Preview only: use a local application palette, never save theme settings.
    auto& theme = AetherSDR::ThemeManager::instance();
    QPalette palette = app.palette();
    palette.setColor(QPalette::Window, theme.color(QStringLiteral("color.background.2")));
    palette.setColor(QPalette::WindowText, theme.color(QStringLiteral("color.text.primary")));
    palette.setColor(QPalette::Button, theme.color(QStringLiteral("color.background.1")));
    palette.setColor(QPalette::ButtonText, theme.color(QStringLiteral("color.text.primary")));
    app.setPalette(palette);
    if (app.arguments().contains(QStringLiteral("--tcp-simulator-selftest"))) return testOmPowerSimPermit();
    if (app.arguments().contains(QStringLiteral("--tcp-simulator"))) return runTcpSimulator(app);
    AetherSDR::OmPowerApplet widget;
    widget.setWindowTitle(QStringLiteral("OM Power - Preview V4"));
    widget.resize(420, widget.sizeHint().height());
    widget.show();
    QTimer timer;
    int phase = 0;
    QObject::connect(&timer, &QTimer::timeout, &widget, [&] {
        using K = AetherSDR::OmPower::EventKind;
        switch (phase++ % 5) {
        case 0: widget.recordPowerSample(64); widget.setSnapshot(true, 64, K::Operate, true, false); widget.setDrivePower(25.0); break;
        case 1: widget.recordPowerSample(72); widget.setSnapshot(true, 72, K::Operate, false, false); widget.setDrivePower(30.0); break;
        case 2: widget.recordPowerSample(0); widget.setSnapshot(true, 0, K::StandbyReady, true, false); widget.setDrivePower(0.0); break;
        case 3: widget.recordPowerSample(0); widget.setSnapshot(true, 0, K::FatalFault, true, true); widget.setDrivePower(0.0); break;
        default: widget.setSnapshot(false, {}, {}, false, true); widget.setDrivePower({}); break;
        }
    });
    QWidget controls;
    controls.setWindowTitle(QStringLiteral("OM Power - Simulator Control"));
    auto* layout = new QVBoxLayout(&controls);
    auto* automatic = new QCheckBox(QStringLiteral("Automatic demo"));
    auto* label = new QLabel(QStringLiteral("RAW: 64 / 127"));
    auto* slider = new QSlider(Qt::Horizontal);
    slider->setRange(0, 127);
    slider->setValue(64);
    layout->addWidget(automatic);
    layout->addWidget(label);
    layout->addWidget(slider);
    auto* pendingButton = new QPushButton(QStringLiteral("Simulate pending command"));
    auto* timeoutButton = new QPushButton(QStringLiteral("Simulate timeout"));
    auto* clearButton = new QPushButton(QStringLiteral("Clear command status"));
    layout->addWidget(pendingButton);
    layout->addWidget(timeoutButton);
    layout->addWidget(clearButton);
    QObject::connect(pendingButton, &QPushButton::clicked, &controls, [&] { widget.setCommandStatus(QStringLiteral("POWER ON REQUESTED - WAITING FOR RESPONSE"), false); });
    QObject::connect(timeoutButton, &QPushButton::clicked, &controls, [&] { widget.setCommandStatus(QStringLiteral("POWER ON - COMMAND TIMEOUT - RESULT UNKNOWN"), true); widget.setCommandAcknowledgement(true, true); });
    QObject::connect(clearButton, &QPushButton::clicked, &controls, [&] { widget.setCommandStatus(QString(), false); widget.setCommandAcknowledgement(false, false); });
    auto applyRaw = [&](int raw) {
        label->setText(QStringLiteral("RAW: %1 / 127").arg(raw));
        widget.recordPowerSample(raw);
        widget.setSnapshot(true, raw, AetherSDR::OmPower::EventKind::Operate, true, false);
        widget.setDrivePower(25.0);
    };
    QObject::connect(slider, &QSlider::valueChanged, &controls, applyRaw);
    QObject::connect(automatic, &QCheckBox::toggled, &controls, [&](bool on) {
        slider->setEnabled(!on);
        if (on) timer.start(4000);
        else { timer.stop(); applyRaw(slider->value()); }
    });
    QTimer sampleTimer;
    QObject::connect(&sampleTimer, &QTimer::timeout, &controls, [&] {
        if (!automatic->isChecked()) applyRaw(slider->value());
    });
    sampleTimer.start(100);
    applyRaw(64);
    QObject::connect(&widget, &AetherSDR::OmPowerApplet::acknowledgeCommandRequested, &controls, [&] { widget.setCommandStatus(QString(), false); widget.setCommandAcknowledgement(false, false); });
    controls.resize(420, 220);
    controls.show();
    return app.exec();
}
