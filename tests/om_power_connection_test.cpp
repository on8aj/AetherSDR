#include "core/OmPowerConnection.h"
#include <QCoreApplication>
#include <QTcpServer>
#include <QThread>
#include <QTemporaryDir>
#include <QDir>
#include <QFile>
#include <cstdio>

using AetherSDR::OmPowerConnection;
using Radio = OmPowerConnection::RadioState;
using Cmd = OmPowerConnection::Command;
using Kind = AetherSDR::OmPower::EventKind;

namespace {
int failures = 0;
void check(bool ok, const char* name)
{
    std::printf("%s %s\n", ok ? "[ OK ]" : "[FAIL]", name);
    if (!ok) ++failures;
}
template<class Predicate> bool until(Predicate predicate, int ms = 1000)
{
    QElapsedTimer timer;
    timer.start();
    while (!predicate() && timer.elapsed() < ms) {
        QCoreApplication::processEvents();
        QThread::msleep(2);
    }
    return predicate();
}
void pump(int ms)
{
    until([] { return false; }, ms);
}
bool allBlocked(OmPowerConnection& connection)
{
    for (auto cmd : {Cmd::PowerOn, Cmd::PowerOff, Cmd::Standby, Cmd::Operate, Cmd::ResetFault}) {
        if (connection.commandAvailable(cmd) || connection.sendCommand(cmd)) return false;
    }
    return true;
}
}

int main(int argc, char** argv)
{
    QCoreApplication app(argc, argv);
    QTcpServer server;
    if (!server.listen(QHostAddress::LocalHost, 0)) return 1;
    QTemporaryDir storage;
    if (!storage.isValid()) return 1;
    OmPowerConnection connection;
    connection.setCommandStatePath(storage.filePath(QStringLiteral("connection.json")));
    check(!connection.commandStorageError(), "Command store initialized");
    connection.setAutoReconnect(true);
    connection.connectNetwork(QStringLiteral("127.0.0.1"), server.serverPort());
    if (!until([&] { return connection.isConnected() && server.hasPendingConnections(); })) return 1;
    auto* peer = server.nextPendingConnection();
    peer->write(QByteArray::fromHex("805330")); // zero power, standby-ready, zero fault
    check(until([&] { return connection.modeFresh() && connection.rawPower() == 0; }), "Decode telemetry");
    check(allBlocked(connection), "Unknown radio state blocks all commands");
    connection.setRadioState(Radio::Transmit);
    check(allBlocked(connection), "TX blocks all commands");
    connection.setRadioState(Radio::Tune);
    check(allBlocked(connection), "Tune blocks all commands");
    pump(50);
    check(peer->bytesAvailable() == 0, "No blocked command reached wire");
    connection.setRadioState(Radio::Receive);
    check(connection.commandAvailable(Cmd::Operate), "Fresh RX and standby allow operate");
    check(!connection.commandAvailable(Cmd::PowerOn), "Power-on cannot be inferred from silence");
    peer->write(QByteArray::fromHex("3130"));
    check(until([&] { return connection.faultLatched(); }), "Nonzero fault latched");
    check(!connection.commandAvailable(Cmd::Operate), "Zero sample does not clear latched fault");
    check(connection.sendCommand(Cmd::ResetFault), "Explicit reset permitted in RX");
    check(until([&] { return peer->bytesAvailable() == 1; }) && peer->readAll() == "R", "Exactly one reset byte");
    check(allBlocked(connection), "Pending command prevents further writes");
    connection.setRadioState(Radio::Transmit);
    peer->abort();
    check(until([&] { return !connection.isConnected(); }), "Disconnect detected");
    check(connection.commandInterrupted(), "Interrupted command detected");
    check(!connection.rawPower() && !connection.lastMode() && allBlocked(connection), "Disconnect invalidates state");
    check(until([&] { return server.hasPendingConnections() && connection.isConnected(); }, 5000), "Automatic reconnect");
    auto* second = server.nextPendingConnection();
    connection.setRadioState(Radio::Receive);
    check(!connection.acknowledgeInterruptedCommand(), "Missing telemetry blocks acknowledgement");
    connection.setRadioState(Radio::Unknown);
    check(connection.commandInterrupted(), "Interrupted command survives reconnect");
    pump(100);
    check(second->bytesAvailable() == 0 && allBlocked(connection), "Reconnect does not replay commands");
    second->write(QByteArray::fromHex("804f30"));
    check(until([&] { return connection.modeFresh() && connection.rawPower() == 0; }), "Fresh telemetry after reconnect");
    connection.setRadioState(Radio::Receive);
    check(allBlocked(connection) && !connection.commandAvailable(Cmd::PowerOn, true), "Interrupted command blocks new commands even with fresh telemetry");
    connection.setRadioState(Radio::Transmit);
    check(!connection.acknowledgeInterruptedCommand(), "Interrupted command cannot be acknowledged during TX");
    connection.setRadioState(Radio::Tune);
    check(!connection.acknowledgeInterruptedCommand(), "Interrupted command cannot be acknowledged during tune");
    connection.setRadioState(Radio::Receive);
    second->write(QByteArray::fromHex("814f30"));
    check(until([&] { return connection.rawPower() == 1; }), "Nonzero output received");
    check(!connection.acknowledgeInterruptedCommand(), "Nonzero output blocks acknowledgement");
    second->write(QByteArray::fromHex("804f30"));
    check(until([&] { return connection.rawPower() == 0; }), "Zero output restored");
    connection.setRadioState(Radio::Receive);
    pump(1200);
    connection.setRadioState(Radio::Receive);
    check(!connection.acknowledgeInterruptedCommand(), "Stale telemetry blocks acknowledgement");
    pump(1000);
    second->write(QByteArray::fromHex("804f30"));
    check(until([&] { return connection.rawPower() == 0; }), "Fresh zero output restored");
    connection.setRadioState(Radio::Receive);
    check(connection.canAcknowledgeInterruptedCommand(), "Fresh RX and zero output permit acknowledgement");
    check(connection.acknowledgeInterruptedCommand(), "Manual acknowledgement accepted");
    check(!connection.commandInterrupted(), "Manual acknowledgement clears interruption");
    check(second->bytesAvailable() == 0, "Acknowledgement sends no amplifier command");
    check(connection.faultLatched(), "Acknowledgement preserves latched amplifier fault");
    check(connection.commandAvailable(Cmd::Standby), "Explicit fresh RX permits standby");
    pump(2100);
    check(!connection.rawPower() && allBlocked(connection), "Expired telemetry and radio state block commands");
    second->write(QByteArray::fromHex("804f30"));
    check(until([&] { return connection.rawPower() == 0; }), "Fresh power restored");
    connection.setRadioState(Radio::Receive);
    check(connection.sendCommand(Cmd::Standby), "Standby command accepted");
    check(until([&] { return second->bytesAvailable() == 1; }) && second->readAll() == "S", "Exactly one standby byte");
    second->write(QByteArray::fromHex("804f30"));
    pump(100);
    check(allBlocked(connection), "Wrong mode does not complete standby");
    second->write(QByteArray::fromHex("805330"));
    pump(100);
    check(connection.commandAvailable(Cmd::ResetFault), "Standby completion releases pending command");
    check(!connection.commandAvailable(Cmd::Operate), "Latched fault still blocks operate");

    second->write(QByteArray::fromHex("4730"));
    pump(100);
    check(connection.faultLatched(), "Unsolicited reset acknowledgement ignored");
    connection.setRadioState(Radio::Receive);
    check(connection.sendCommand(Cmd::ResetFault), "Reset command accepted");
    check(until([&] { return second->bytesAvailable() == 1; }) && second->readAll() == "R", "Exactly one reset byte after standby");
    second->write(QByteArray::fromHex("805330"));
    pump(100);
    check(connection.faultLatched() && allBlocked(connection), "Zero fault without reset acknowledgement remains blocked");
    second->write(QByteArray::fromHex("47"));
    pump(100);
    check(connection.faultLatched(), "Reset acknowledgement alone does not clear fault");
    second->write(QByteArray::fromHex("805330"));
    pump(100);
    check(!connection.faultLatched(), "Reset completion clears fault");
    connection.setRadioState(Radio::Receive);
    check(connection.sendCommand(Cmd::Operate), "Operate command accepted");
    check(until([&] { return second->bytesAvailable() == 1; }) && second->readAll() == "O", "Exactly one operate byte");
    second->write(QByteArray::fromHex("805330"));
    pump(100);
    check(allBlocked(connection), "Wrong mode does not complete operate");
    second->write(QByteArray::fromHex("804f30"));
    pump(100);
    check(connection.commandAvailable(Cmd::Standby), "Operate completion releases pending command");

    connection.setRadioState(Radio::Receive);
    check(connection.sendCommand(Cmd::Standby), "Standby timeout test accepted");
    check(until([&] { return second->bytesAvailable() == 1; }) && second->readAll() == "S", "Exactly one byte before timeout");
    pump(5500);
    check(connection.commandPending() && !connection.commandTimedOut(), "Command still pending after former five-second deadline");
    check(second->bytesAvailable() == 0, "No automatic retry before ten-second deadline");
    pump(5000);
    check(connection.commandTimedOut(), "Ten-second response deadline reached");
    check(second->bytesAvailable() == 0, "No automatic retry after timeout");
    connection.setRadioState(Radio::Receive);
    second->write(QByteArray::fromHex("804f30"));
    pump(100);
    check(allBlocked(connection), "Timeout keeps commands blocked");
    second->write(QByteArray::fromHex("805330"));
    pump(100);
    check(allBlocked(connection), "Late confirmation remains blocked");
    check(second->bytesAvailable() == 0, "No command replay after late confirmation");

    second->write(QByteArray::fromHex("3c"));
    check(until([&] { return connection.lastPowerAcknowledgement() == Kind::PowerOffAcknowledged; }), "Power-off acknowledgement recorded");
    check(connection.powerState() == OmPowerConnection::PowerState::Unknown, "Acknowledgement alone is not confirmed power state");
    second->write(QByteArray::fromHex("3e"));
    check(until([&] { return connection.lastPowerAcknowledgement() == Kind::PowerOnAcknowledged; }), "Power-on acknowledgement recorded");
    second->write(QByteArray::fromHex("5780"));
    check(until([&] { return connection.powerState() == OmPowerConnection::PowerState::On; }), "Warm-up confirms active amplifier");
    check(allBlocked(connection), "Timed-out session remains blocked after power events");

    // Explicit mode-timeout recovery without disconnecting or sending anything.
    connection.setRadioState(Radio::Receive);
    check(!connection.canAcknowledgeInterruptedCommand(), "Warm-up blocks same-session timeout recovery");
    second->write(QByteArray::fromHex("814f30"));
    check(until([&] { return connection.rawPower() == 1; }), "Timeout recovery nonzero power received");
    check(!connection.acknowledgeInterruptedCommand(), "Nonzero output blocks timeout recovery");
    second->write(QByteArray::fromHex("804f30"));
    check(until([&] { return connection.rawPower() == 0 && connection.lastMode() == Kind::Operate; }), "Timeout recovery fresh operate telemetry");
    connection.setRadioState(Radio::Transmit);
    check(!connection.acknowledgeInterruptedCommand(), "TX blocks same-session timeout recovery");
    connection.setRadioState(Radio::Tune);
    check(!connection.acknowledgeInterruptedCommand(), "Tune blocks same-session timeout recovery");
    connection.setRadioState(Radio::Receive);
    pump(1200);
    connection.setRadioState(Radio::Receive);
    check(!connection.acknowledgeInterruptedCommand(), "Stale telemetry blocks timeout recovery");
    second->write(QByteArray::fromHex("814f30"));
    check(until([&] { return connection.rawPower() == 1; }), "Fresh nonzero sample before recovery");
    second->write(QByteArray::fromHex("804f30"));
    check(until([&] { return connection.rawPower() == 0; }), "Fresh zero sample before recovery");
    pump(50);
    connection.setRadioState(Radio::Receive);
    const auto recoveryGeneration = connection.sessionGeneration();
    check(connection.canAcknowledgeInterruptedCommand(), "Fresh RX and mode allow explicit timeout recovery");
    check(connection.acknowledgeInterruptedCommand(), "Same-session mode timeout acknowledged");
    check(!connection.commandPending() && !connection.commandTimedOut() && !connection.commandInterrupted(), "Timeout uncertainty cleared by operator");
    check(connection.sessionGeneration() == recoveryGeneration && connection.isConnected(), "Recovery preserves TCP session");
    pump(50);
    check(second->bytesAvailable() == 0, "Recovery sends no amplifier command");
    check(connection.commandAvailable(Cmd::Standby), "Manual standby available after timeout recovery");
    check(connection.sendCommand(Cmd::Standby), "Manual standby retry accepted");
    check(until([&] { return second->bytesAvailable() == 1; }) && second->readAll() == "S", "Exactly one manual retry byte");
    second->write(QByteArray::fromHex("805330"));
    check(until([&] { return !connection.commandPending(); }), "Manual retry completes with standby readback");

    connection.disconnectNetwork();
    // Loopback only: maintain fresh telemetry while testing bounded retries.
    for (int scenario = 0; scenario < 4; ++scenario) {
        OmPowerConnection retryConnection;
        retryConnection.setCommandStatePath(storage.filePath(QStringLiteral("retry-%1.json").arg(scenario)));
        retryConnection.connectNetwork(QStringLiteral("127.0.0.1"), server.serverPort());
        if (!until([&] { return retryConnection.isConnected() && server.hasPendingConnections(); })) return 1;
        auto* retryPeer = server.nextPendingConnection();
        const bool standby = scenario == 0;
        const auto initial = QByteArray::fromHex(standby ? "804f30" : "805330");
        const auto target = QByteArray::fromHex(standby ? "805330" : "804f30");
        const QByteArray expected = standby ? "S" : "O";
        retryPeer->write(initial);
        pump(100);
        retryConnection.setRadioState(Radio::Receive);
        check(retryConnection.sendCommand(standby ? Cmd::Standby : Cmd::Operate), "Mode retry test request accepted");
        check(until([&] { return retryPeer->bytesAvailable() == 1; }) && retryPeer->readAll() == expected, "Mode retry initial byte");
        QElapsedTimer elapsed;
        elapsed.start();
        QByteArray retries;
        bool cancelled = false;
        bool confirmed = false;
        while (elapsed.elapsed() < 7100) {
            if (!cancelled && elapsed.elapsed() >= 1000 && scenario >= 2) {
                retryConnection.setRadioState(scenario == 2 ? Radio::Transmit : Radio::Tune);
                cancelled = true;
            }
            retryConnection.setRadioState(Radio::Receive);
            retryPeer->write(confirmed ? target : initial);
            pump(80);
            retries += retryPeer->readAll();
            if (scenario == 1 && !confirmed && !retries.isEmpty()) {
                confirmed = true;
                retryPeer->write(target);
                pump(100);
            }
        }
        if (scenario == 0) {
            check(retries == expected + expected, "Standby sends exactly two bounded retries");
            check(retryConnection.commandPending(), "Retries do not complete unanswered request");
        } else if (scenario == 1) {
            check(retries == expected && !retryConnection.commandPending(), "Operate confirmation stops further retries");
        } else {
            check(retries.isEmpty(), "TX or tune permanently cancels retries even after RX returns");
        }
        retryConnection.disconnectNetwork();
    }
    OmPowerConnection powerConnection;
    powerConnection.setCommandStatePath(storage.filePath(QStringLiteral("power.json")));
    powerConnection.connectNetwork(QStringLiteral("127.0.0.1"), server.serverPort());
    if (!until([&] { return powerConnection.isConnected() && server.hasPendingConnections(); })) return 1;
    auto* third = server.nextPendingConnection();
    third->write(QByteArray::fromHex("804f30"));
    check(until([&] { return powerConnection.rawPower() == 0 && powerConnection.modeFresh(); }), "Power test telemetry received");
    powerConnection.setRadioState(Radio::Receive);
    check(powerConnection.commandAvailable(Cmd::PowerOff), "Power-off available in operate with fresh RX and zero output");
    third->write(QByteArray::fromHex("815330"));
    pump(100);
    check(!powerConnection.commandAvailable(Cmd::PowerOff), "Power-off blocked with nonzero output");
    third->write(QByteArray::fromHex("805330"));
    pump(100);
    powerConnection.setRadioState(Radio::Transmit);
    check(allBlocked(powerConnection), "Power-off blocked during TX");
    powerConnection.setRadioState(Radio::Tune);
    check(allBlocked(powerConnection), "Power-off blocked during tune");
    powerConnection.setRadioState(Radio::Receive);
    check(powerConnection.sendCommand(Cmd::PowerOff), "Power-off command accepted");
    check(until([&] { return third->bytesAvailable() == 1; }) && third->readAll() == "<", "Exactly one power-off byte");
    check(allBlocked(powerConnection), "Pending power-off blocks commands");
    third->write(QByteArray::fromHex("3c"));
    check(until([&] { return powerConnection.lastPowerAcknowledgement() == Kind::PowerOffAcknowledged; }), "Power-off response received");
    check(powerConnection.powerState() == OmPowerConnection::PowerState::Unknown, "Power-off response is not proof of physical shutdown");
    check(allBlocked(powerConnection), "Missing telemetry blocks further commands");
    powerConnection.disconnectNetwork();

    // Direct shutdown from OPERATE: no intermediate standby command.
    {
        OmPowerConnection directOff;
        directOff.setCommandStatePath(storage.filePath(QStringLiteral("direct-off.json")));
        check(!directOff.commandStorageError(), "Direct off command store initialized");
        QTcpServer directServer;
        if (!directServer.listen(QHostAddress::LocalHost, 0)) return 1;
        directOff.connectNetwork(QStringLiteral("127.0.0.1"), directServer.serverPort());
        if (!until([&] { return directOff.isConnected() && directServer.hasPendingConnections(); })) return 1;
        auto* directPeer = directServer.nextPendingConnection();
        directPeer->write(QByteArray::fromHex("804f30"));
        check(until([&] { return directOff.modeFresh() && directOff.rawPower() == 0; }), "Direct off operate telemetry received");
        directOff.setRadioState(Radio::Unknown);
        check(!directOff.sendCommand(Cmd::PowerOff), "Operate shutdown blocked in unknown radio state");
        directOff.setRadioState(Radio::Transmit);
        check(!directOff.sendCommand(Cmd::PowerOff), "Operate shutdown blocked in TX");
        directOff.setRadioState(Radio::Tune);
        check(!directOff.sendCommand(Cmd::PowerOff), "Operate shutdown blocked in tune");
        directOff.setRadioState(Radio::Receive);
        directPeer->write(QByteArray::fromHex("814f30"));
        check(until([&] { return directOff.rawPower() == 1; }), "Operate shutdown nonzero output received");
        check(!directOff.sendCommand(Cmd::PowerOff), "Operate shutdown blocked with nonzero output");
        directPeer->write(QByteArray::fromHex("804f30"));
        check(until([&] { return directOff.rawPower() == 0; }), "Operate shutdown zero output restored");
        pump(1200);
        directOff.setRadioState(Radio::Receive);
        check(!directOff.sendCommand(Cmd::PowerOff), "Operate shutdown blocked with stale output");
        pump(50);
        check(directPeer->bytesAvailable() == 0, "No blocked operate shutdown command reached wire");
        directPeer->write(QByteArray::fromHex("814f30"));
        check(until([&] { return directOff.rawPower() == 1; }), "New operate telemetry received");
        directPeer->write(QByteArray::fromHex("804f30"));
        check(until([&] { return directOff.rawPower() == 0; }), "Fresh zero output for direct shutdown");
        directOff.setRadioState(Radio::Receive);
        check(directOff.sendCommand(Cmd::PowerOff), "Direct operate shutdown accepted");
        check(until([&] { return directPeer->bytesAvailable() > 0; }) && directPeer->readAll() == "<", "Direct shutdown sends only power-off byte, no standby byte");
        check(directOff.commandPending() && !directOff.sendCommand(Cmd::PowerOff), "Duplicate direct shutdown blocked while pending");
        directPeer->write(QByteArray::fromHex("3c"));
        check(until([&] { return directOff.lastPowerAcknowledgement() == Kind::PowerOffAcknowledged && !directOff.commandPending(); }), "Direct shutdown acknowledgement received");
        check(directOff.powerState() == OmPowerConnection::PowerState::Unknown, "Direct shutdown acknowledgement is not proof of physical off");
        pump(50);
        check(directPeer->bytesAvailable() == 0, "No extra direct shutdown bytes sent");
        directOff.disconnectNetwork();
    }
    OmPowerConnection startupConnection;
    startupConnection.setCommandStatePath(storage.filePath(QStringLiteral("startup.json")));
    startupConnection.connectNetwork(QStringLiteral("127.0.0.1"), server.serverPort());
    if (!until([&] { return startupConnection.isConnected() && server.hasPendingConnections(); })) return 1;
    auto* fourth = server.nextPendingConnection();
    check(!startupConnection.commandAvailable(Cmd::PowerOn, true), "Power-on blocked with unknown radio state");
    startupConnection.setRadioState(Radio::Transmit);
    check(!startupConnection.sendCommand(Cmd::PowerOn, true), "Confirmed power-on blocked during TX");
    startupConnection.setRadioState(Radio::Tune);
    check(!startupConnection.sendCommand(Cmd::PowerOn, true), "Confirmed power-on blocked during tune");
    startupConnection.setRadioState(Radio::Receive);
    check(!startupConnection.sendCommand(Cmd::PowerOn), "Power-on blocked without confirmation");
    pump(100);
    check(fourth->bytesAvailable() == 0, "No blocked power-on reached wire");
    check(startupConnection.sendCommand(Cmd::PowerOn, true), "Confirmed power-on command accepted");
    check(until([&] { return fourth->bytesAvailable() == 1; }) && fourth->readAll() == ">", "Exactly one power-on byte");
    check(!startupConnection.sendCommand(Cmd::PowerOn, true), "Duplicate power-on blocked");
    fourth->write(QByteArray::fromHex("3e"));
    check(until([&] { return startupConnection.lastPowerAcknowledgement() == Kind::PowerOnAcknowledged; }), "Power-on acknowledgement received");
    check(startupConnection.powerState() == OmPowerConnection::PowerState::Unknown, "Power-on acknowledgement alone is not proof of startup");
    check(!startupConnection.commandAvailable(Cmd::PowerOn, true), "Pending power-on remains blocked after acknowledgement");
    fourth->write(QByteArray::fromHex("5780"));
    check(until([&] { return startupConnection.powerState() == OmPowerConnection::PowerState::On; }), "Warm-up confirms power-on");
    check(!startupConnection.commandAvailable(Cmd::PowerOn, true), "Power-on blocked when amplifier is active");
    fourth->write(QByteArray::fromHex("805330"));
    pump(100);
    startupConnection.setRadioState(Radio::Receive);
    check(startupConnection.commandAvailable(Cmd::Operate), "Completed startup releases pending command");
    startupConnection.disconnectNetwork();

    const auto restartPath = storage.filePath(QStringLiteral("restart.json"));
    {
        OmPowerConnection before;
        before.setCommandStatePath(restartPath);
        OmPowerConnection competing;
        competing.setCommandStatePath(restartPath);
        check(competing.commandStorageError(), "Second owner refused");
        before.connectNetwork(QStringLiteral("127.0.0.1"), server.serverPort());
        if (!until([&] { return before.isConnected() && server.hasPendingConnections(); })) return 1;
        auto* peer = server.nextPendingConnection();
        before.setRadioState(Radio::Receive);
        check(before.sendCommand(Cmd::PowerOn, true), "Restart test command accepted");
        check(until([&] { return peer->bytesAvailable() == 1; }) && peer->readAll() == ">", "Restart test command reached simulator");
        // Destroy while pending; the on-disk marker must survive.
    }
    {
        OmPowerConnection after;
        after.setCommandStatePath(restartPath);
        check(after.commandInterrupted() && !after.commandStorageError(), "Pending state restored in new object");
        // Same host but different TCP endpoint: never clear a pending record here.
        QTcpServer wrongServer;
        if (!wrongServer.listen(QHostAddress::LocalHost, 0)) return 1;
        after.connectNetwork(QStringLiteral("127.0.0.1"), wrongServer.serverPort());
        if (!until([&] { return after.isConnected() && wrongServer.hasPendingConnections(); })) return 1;
        auto* wrongPeer = wrongServer.nextPendingConnection();
        wrongPeer->write(QByteArray::fromHex("805330"));
        check(until([&] { return after.modeFresh() && after.rawPower() == 0; }), "Wrong endpoint telemetry received");
        after.setRadioState(Radio::Receive);
        check(!after.canAcknowledgeInterruptedCommand() && !after.acknowledgeInterruptedCommand(), "Different endpoint cannot clear pending state");
        check(after.commandInterrupted() && allBlocked(after) && !after.sendCommand(Cmd::PowerOn, true), "Wrong endpoint remains blocked");
        pump(50);
        check(wrongPeer->bytesAvailable() == 0, "No bytes sent to wrong endpoint");
        after.connectNetwork(QStringLiteral("127.0.0.1"), server.serverPort());
        if (!until([&] { return after.isConnected() && server.hasPendingConnections(); })) return 1;
        auto* peer = server.nextPendingConnection();
        peer->write(QByteArray::fromHex("805330"));
        check(until([&] { return after.modeFresh() && after.rawPower() == 0; }), "Restored session telemetry");
        after.setRadioState(Radio::Receive);
        check(allBlocked(after) && !after.commandAvailable(Cmd::PowerOn, true), "Restored pending state blocks commands");
        check(after.acknowledgeInterruptedCommand(), "Restored state manually acknowledged");
        pump(50);
        check(peer->bytesAvailable() == 0, "Recovery sends no bytes");
    }
    {
        OmPowerConnection cleared;
        cleared.setCommandStatePath(restartPath);
        check(!cleared.commandInterrupted() && !cleared.commandStorageError(), "Cleared state survives restart");
    }
    {
        QFile broken(storage.filePath(QStringLiteral("broken.json")));
        if (!broken.open(QIODevice::WriteOnly)) return 1;
        broken.write("invalid JSON"); broken.close();
        OmPowerConnection invalid;
        invalid.setCommandStatePath(broken.fileName());
        check(invalid.commandStorageError(), "Corrupt store refused");
        invalid.connectNetwork(QStringLiteral("127.0.0.1"), server.serverPort());
        if (!until([&] { return invalid.isConnected() && server.hasPendingConnections(); })) return 1;
        auto* peer = server.nextPendingConnection();
        invalid.setRadioState(Radio::Receive);
        check(!invalid.sendCommand(Cmd::PowerOn, true), "Storage error prevents send");
        pump(50);
        check(peer->bytesAvailable() == 0, "No bytes on storage error");
    }
    {
        // Simulate a filesystem write failure, in a disposable temporary directory.
        const auto failurePath = storage.filePath(QStringLiteral("write-failure.json"));
        OmPowerConnection failedWrite;
        failedWrite.setCommandStatePath(failurePath);
        check(!failedWrite.commandStorageError(), "Write failure test store initialized");
        if (!QFile::remove(failurePath) || !QDir().mkdir(failurePath)) return 1;
        failedWrite.connectNetwork(QStringLiteral("127.0.0.1"), server.serverPort());
        if (!until([&] { return failedWrite.isConnected() && server.hasPendingConnections(); })) return 1;
        auto* peer = server.nextPendingConnection();
        failedWrite.setRadioState(Radio::Receive);
        check(!failedWrite.sendCommand(Cmd::PowerOn, true), "Failed pre-send persistence blocks command");
        check(failedWrite.commandStorageError() && !failedWrite.commandPending(), "Write failure latched without pending send");
        pump(50);
        check(peer->bytesAvailable() == 0, "No bytes sent after actual storage write failure");
    }
    {
        OmPowerConnection unconfigured;
        unconfigured.connectNetwork(QStringLiteral("127.0.0.1"), server.serverPort());
        if (!until([&] { return unconfigured.isConnected() && server.hasPendingConnections(); })) return 1;
        auto* peer = server.nextPendingConnection();
        unconfigured.setRadioState(Radio::Receive);
        check(unconfigured.commandStorageError() && !unconfigured.sendCommand(Cmd::PowerOn, true), "Unconfigured storage blocks command");
        pump(50);
        check(peer->bytesAvailable() == 0, "No bytes sent with unconfigured storage");
    }
    return failures == 0 ? 0 : 1;
}
