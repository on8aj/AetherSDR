#pragma once

#include "core/OmPowerProtocol.h"

#include "CanonSurface.h"
#include <optional>
#include <array>
#include <QTimer>

class QLabel;
class QPushButton;
class QStackedLayout;

namespace AetherSDR {
class HGauge;

// Presentation-only draft. No connection or transmit control is owned here.
class OmPowerApplet : public CanonApplet {
    Q_OBJECT
public:
    explicit OmPowerApplet(QWidget* parent = nullptr);
    void setSnapshot(bool connected, std::optional<int> raw,
                     std::optional<OmPower::EventKind> mode,
                     bool modeFresh, bool faultLatched);
    void setDrivePower(std::optional<double> watts);
    void setRadioSafety(const QString& text, int state);
    void setCommandStatus(const QString& text, bool timedOut);
    void setCommandAcknowledgement(bool visible, bool enabled);
    void setCommandEnabled(int commandIndex, bool enabled);
    void setConnectionControl(bool configured, bool connected, bool requested);
signals:
    void commandRequested(int commandIndex);
    void connectionToggleRequested();
    void acknowledgeCommandRequested();
private:
    HGauge* m_drive{};
    HGauge* m_output{};
    QStackedLayout* m_driveStack{};
    QStackedLayout* m_outputStack{};
    QLabel* m_driveText{};
    QLabel* m_outputText{};
    QLabel* m_link{};
    QLabel* m_radioSafety{};
    QLabel* m_mode{};
    QLabel* m_fault{};
    QLabel* m_commandStatus{};
    QPushButton* m_ackCommandButton{};
    QPushButton* m_linkButton{};
    std::array<QPushButton*, 5> m_controls{};
    QTimer m_faultBlinkTimer;
    bool m_faultBlink = false;
    bool m_faultLatched = false;
    void updateFaultButton();
};
} // namespace AetherSDR
