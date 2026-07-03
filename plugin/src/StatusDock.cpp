// plugin/src/StatusDock.cpp

#include "StatusDock.h"
#include "PluginContext.h"

#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLocale>
#include <QVBoxLayout>

// g_context is the global PluginContext* owned by plugin_main.cpp.
namespace obs_virtual_mic { extern PluginContext* g_context; }

using namespace obs_virtual_mic;

// ── Color / label mappings ────────────────────────────────────────────────────

struct StateVisual
{
    const char* dot;    // Unicode circle
    const char* color;  // CSS color for the dot
    const char* text;   // human label
    bool        canConnect;
    bool        canDisconnect;
};

static const StateVisual k_Visuals[] = {
    /* Disconnected  */ { "●", "#888888", "Disconnected",   true,  false },
    /* Connecting    */ { "●", "#f0a500", "Connecting…",    false, false },
    /* Connected     */ { "●", "#44cc44", "Connected",      false, true  },
    /* Reconnecting  */ { "●", "#f0a500", "Reconnecting…",  false, false },
    /* Disconnecting */ { "●", "#f0a500", "Disconnecting…", false, false },
    /* DriverNotFound*/ { "●", "#e05050", "Driver Not Found",true, false },
    /* Error         */ { "●", "#e05050", "Error",          true,  false },
};

static const StateVisual& Visual(ConnectionState s)
{
    auto idx = static_cast<int>(s);
    if (idx < 0 || idx >= static_cast<int>(std::size(k_Visuals)))
        return k_Visuals[0];
    return k_Visuals[idx];
}

// ── StatusDock ────────────────────────────────────────────────────────────────

StatusDock::StatusDock(QWidget* parent)
    : QWidget(parent)
{
    setObjectName("OBSVirtualMicDock");
    buildUi();

    timer_ = new QTimer(this);
    connect(timer_, &QTimer::timeout, this, &StatusDock::refresh);
    timer_->start(500);

    refresh(); // populate immediately
}

void StatusDock::buildUi()
{
    // ── Status row ────────────────────────────────────────────────────────
    indicator_  = new QLabel("●", this);
    stateLabel_ = new QLabel("…",  this);

    QFont dotFont = indicator_->font();
    dotFont.setPointSize(14);
    indicator_->setFont(dotFont);

    auto* statusRow = new QHBoxLayout;
    statusRow->addWidget(indicator_);
    statusRow->addWidget(stateLabel_);
    statusRow->addStretch();

    // ── Stats form ────────────────────────────────────────────────────────
    framesLabel_   = new QLabel("0", this);
    spscDropLabel_ = new QLabel("0", this);
    mmfDropLabel_  = new QLabel("0", this);
    fillLabel_     = new QLabel("0%", this);

    auto* form = new QFormLayout;
    form->setHorizontalSpacing(12);
    form->addRow("Frames forwarded:", framesLabel_);
    form->addRow("SPSC drops:",       spscDropLabel_);
    form->addRow("MMF drops:",        mmfDropLabel_);
    form->addRow("Buffer fill:",      fillLabel_);

    auto* statsBox = new QGroupBox("Statistics", this);
    statsBox->setLayout(form);

    // ── Connect / Disconnect button ───────────────────────────────────────
    connectBtn_ = new QPushButton("Connect", this);
    connectBtn_->setMinimumHeight(28);
    QObject::connect(connectBtn_, &QPushButton::clicked,
                     this, &StatusDock::onConnectClicked);

    // ── Main layout ───────────────────────────────────────────────────────
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(8, 8, 8, 8);
    root->setSpacing(8);
    root->addLayout(statusRow);
    root->addWidget(statsBox);
    root->addWidget(connectBtn_);
    root->addStretch();

    setLayout(root);
    setMinimumWidth(200);
}

// ── Timer slot ────────────────────────────────────────────────────────────────

void StatusDock::refresh()
{
    if (!g_context) return;

    const ConnectionState state = g_context->state();

    // Update state widgets only on change (avoids CSS repaint every 500ms)
    if (state != lastState_)
    {
        applyState(state);
        lastState_ = state;
    }

    // Always update stats (they change every frame)
    QLocale loc;
    framesLabel_  ->setText(loc.toString(static_cast<qlonglong>(g_context->frames_forwarded())));
    spscDropLabel_->setText(loc.toString(static_cast<qlonglong>(g_context->spsc_drop_count())));
    mmfDropLabel_ ->setText(loc.toString(static_cast<qlonglong>(g_context->mmf_drop_count())));
    fillLabel_    ->setText(QString::number(g_context->buffer_fill_pct()) + "%");
}

void StatusDock::applyState(ConnectionState state)
{
    const StateVisual& v = Visual(state);

    indicator_->setText(v.dot);
    indicator_->setStyleSheet(QString("color: %1;").arg(v.color));
    stateLabel_->setText(v.text);

    connectBtn_->setEnabled(v.canConnect || v.canDisconnect);
    connectBtn_->setText(v.canDisconnect ? "Disconnect" : "Connect");
}

// ── Button slot ───────────────────────────────────────────────────────────────

void StatusDock::onConnectClicked()
{
    if (!g_context) return;

    const ConnectionState s = g_context->state();

    if (s == ConnectionState::Connected || s == ConnectionState::Connecting)
    {
        // Run on a thread so UI doesn't freeze during disconnect (join)
        // For Phase 5: simplest approach — call directly (disconnect is fast)
        g_context->disconnect();
    }
    else if (should_retry(s) || s == ConnectionState::Disconnected)
    {
        g_context->connect();
    }

    // Timer will update UI on next tick
}
