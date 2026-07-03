// plugin/src/StatusDock.h
//
// Qt6 dock widget for OBS Virtual Mic.
// Registered via obs_frontend_add_dock_by_id() on OBS_FRONTEND_EVENT_FINISHED_LOADING.
//
// Threading:
//   All Qt operations on the UI thread.
//   PluginContext stat accessors are atomic reads — safe cross-thread.
//   connect()/disconnect() acquire their own mutex — safe to call from UI thread.
//
// Refresh: QTimer @ 500ms. Reads stats from g_context, updates labels.

#pragma once

#include <QLabel>
#include <QPushButton>
#include <QTimer>
#include <QWidget>

#include "obs_virtual_mic/ConnectionState.h"

namespace obs_virtual_mic
{

class StatusDock final : public QWidget
{
    Q_OBJECT

public:
    explicit StatusDock(QWidget* parent = nullptr);
    ~StatusDock() override = default;

private slots:
    void refresh();
    void onConnectClicked();

private:
    void buildUi();
    void applyState(ConnectionState state);

    // ── Widgets ────────────────────────────────────────────────────────────
    QLabel*      indicator_;       // colored circle (● / ○)
    QLabel*      stateLabel_;      // "Connected", "Driver Not Found", etc.
    QLabel*      framesLabel_;
    QLabel*      spscDropLabel_;
    QLabel*      mmfDropLabel_;
    QLabel*      fillLabel_;
    QPushButton* connectBtn_;

    QTimer*      timer_;

    // Snapshot for change-detection (avoids redundant style updates)
    ConnectionState lastState_{ConnectionState::Disconnected};
};

} // namespace obs_virtual_mic
