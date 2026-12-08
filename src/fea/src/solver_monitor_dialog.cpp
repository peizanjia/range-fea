#include "solver_monitor_dialog.h"
#include "solver_manager.h"
#if RANGE_ENABLE_AGENT
#include "application.h"
#include "agent_widget.h"
#include <QMessageBox>
#include <QPushButton>
#endif

#include <QApplication>
#include <QDateTime>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QPlainTextEdit>
#include <QScrollBar>
#include <QVBoxLayout>

void SolverMonitorDialog::openJob(const QString &jobId, QWidget *parent)
{
    if (jobId.isEmpty()) return;
    for (auto *window : QApplication::topLevelWidgets())
    {
        auto *monitor = qobject_cast<SolverMonitorDialog *>(window);
        if (monitor && monitor->jobId == jobId && monitor->isVisible())
        {
            if (monitor->isMinimized()) monitor->showNormal();
            monitor->raise();
            monitor->activateWindow();
            return;
        }
    }
    (new SolverMonitorDialog(jobId, parent))->show();
}

SolverMonitorDialog::SolverMonitorDialog(const QString &jobId, QWidget *parent)
    : QDialog(parent), jobId(jobId)
{
    setObjectName("solverMonitorDialog");
    setAttribute(Qt::WA_DeleteOnClose);
    setWindowTitle(tr("Job monitor"));
    resize(760, 430);
    auto *layout = new QVBoxLayout(this);
    auto &manager = SolverManager::getInstance();
    identity = new QLabel;
    identity->setTextFormat(Qt::PlainText);
    identity->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(identity);
    status = new QLabel;
    status->setObjectName("solverMonitorStatus");
    status->setTextFormat(Qt::PlainText);
    status->setWordWrap(true);
    status->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(status);
    log = new QPlainTextEdit;
    log->setObjectName("solverMonitorLog");
    log->setReadOnly(true);
    log->setAccessibleName(tr("Solver log"));
    log->setPlaceholderText(tr("Waiting for solver output…"));
    layout->addWidget(log);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close);
#if RANGE_ENABLE_AGENT
    repair = buttons->addButton(tr("Repair with Assistant"), QDialogButtonBox::ActionRole);
    repair->setObjectName("solverMonitorRepair");
    connect(repair, &QPushButton::clicked, this, [this] {
        const auto snapshot = SolverManager::getInstance().jobMonitorSnapshot(this->jobId);
        if (snapshot.value("state") != "failed" || !snapshot.value("documentRepairEligible").toBool()) { refresh(); return; }
        auto *main = Application::instance()->getMainWindow();
        auto *dock = main->findChild<QDockWidget *>("agentDock");
        auto *agent = dock ? qobject_cast<AgentWidget *>(dock->widget()) : nullptr;
        if (!agent) return;
        dock->show();
        dock->raise();
        const auto error = agent->startSolverRepair(this->jobId, snapshot.value("sourceRuntimeStamp").toObject());
        if (error.isEmpty()) close();
        else QMessageBox::information(this, tr("Repair with Assistant"), error);
    });
#endif
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::close);

    // The registry emits committed lifecycle changes for the exact submitted job.
    // A quiet linear solve still needs an elapsed clock and a tail of its own log.
    timer.setInterval(1000);
    connect(&timer, &QTimer::timeout, this, &SolverMonitorDialog::refresh);
    connect(&manager, &SolverManager::nativeJobUpdated, this,
        [this](const QString &updatedId) {
            if (updatedId == this->jobId) refresh();
        });
    refresh();
}

void SolverMonitorDialog::refresh()
{
    const auto record = SolverManager::getInstance().jobMonitorSnapshot(jobId);
    const QString model = QFileInfo(record.value("sourceModelFileRef").toString()).fileName();
    identity->setText(model.isEmpty() ? tr("Job %1").arg(jobId) : tr("%1 · Job %2").arg(model, jobId));
    const QString state = record.value("state").toString();
#if RANGE_ENABLE_AGENT
    repair->setVisible(state == "failed" && record.value("documentRepairEligible").toBool());
#endif
    if (state.isEmpty())
    {
        timer.stop();
        status->setText(tr("Job record unavailable. %1").arg(record.value("error").toString()));
        log->clear();
        displayedLogSize = -1;
        log->setPlaceholderText(tr("No registered log is available."));
        return;
    }
    const bool active = state == "queued" || state == "running" || state == "cancelling";
    const QString diagnostic = record.value("diagnostic").toString();
    const bool live = active && record.value("live").toBool() && diagnostic.isEmpty();
    QString phase = state;
    if (state == "queued") phase = tr("Queued");
    else if (state == "running") phase = record.value("processStarted").toBool() ? tr("Running") : tr("Starting solver");
    else if (state == "cancelling") phase = tr("Stopping");
    else if (state == "succeeded") phase = tr("Succeeded");
    else if (state == "failed") phase = tr("Failed");
    else if (state == "cancelled") phase = tr("Cancelled");
    else if (state == "interrupted") phase = tr("Interrupted");
    QStringList details{active && !live ? tr("Last recorded state: %1").arg(phase) : phase};
    const auto created = QDateTime::fromString(record.value("createdAt").toString(), Qt::ISODateWithMs);
    const auto end = live ? QDateTime::currentDateTimeUtc()
        : QDateTime::fromString(record.value("finishedAt").toString(record.value("updatedAt").toString()), Qt::ISODateWithMs);
    if (created.isValid() && end.isValid())
    {
        const auto seconds = qMax<qint64>(0, created.secsTo(end));
        details << tr("Elapsed %1:%2:%3").arg(seconds / 3600)
            .arg(seconds / 60 % 60, 2, 10, QLatin1Char('0')).arg(seconds % 60, 2, 10, QLatin1Char('0'));
    }
    if (record.value("processExited").toBool() && record.value("processExitCode").isDouble())
        details << tr("Exit code %1").arg(record.value("processExitCode").toInt());
    QString text = details.join(tr("  ·  "));
    const auto progress = record.value("progress").toObject();
    if (live && !progress.isEmpty())
    {
        QString stage = progress.value("message").toString();
        if (progress.value("fraction").isDouble())
            stage += tr(" (%1%)").arg(qRound(100 * progress.value("fraction").toDouble()));
        if (!stage.isEmpty()) text += "\n" + stage.trimmed();
    }
    if (!record.value("message").toString().isEmpty())
        text += "\n" + record.value("message").toString();
    if (!diagnostic.isEmpty()) text += "\n" + diagnostic;
    status->setText(text);
    refreshLog(record.value("solverLog").toString());
    if (live)
    {
        if (!timer.isActive()) timer.start();
    }
    else
    {
        timer.stop();
        if (displayedLogSize <= 0) log->setPlaceholderText(tr("No solver output was recorded."));
    }
}

void SolverMonitorDialog::refreshLog(const QString &path)
{
    const QFileInfo info(path);
    if (path.isEmpty() || !info.isAbsolute() || !info.isFile() ||
        info.canonicalFilePath() != QDir::cleanPath(info.absoluteFilePath())) return;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return;
    const qint64 size = file.size();
    if (size == displayedLogSize) return;
    constexpr qint64 tailLimit = 64 * 1024;
    if (!file.seek(qMax<qint64>(0, size - tailLimit))) return;
    const QByteArray tail = file.read(tailLimit);
    if (file.error() != QFile::NoError) return;
    auto *scroll = log->verticalScrollBar();
    const bool follow = scroll->value() == scroll->maximum();
    const int previous = scroll->value();
    log->setPlainText(QString::fromUtf8(tail));
    scroll->setValue(follow ? scroll->maximum() : previous);
    log->setToolTip(tr("Most recent 64 KiB of %1").arg(QDir::toNativeSeparators(QDir::cleanPath(path))));
    displayedLogSize = size;
}
