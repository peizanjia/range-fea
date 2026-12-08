#ifndef SOLVER_MONITOR_DIALOG_H
#define SOLVER_MONITOR_DIALOG_H

#include <QDialog>
#include <QTimer>

class QLabel;
class QPlainTextEdit;
class QPushButton;

class SolverMonitorDialog : public QDialog
{
    Q_OBJECT

public:
    static void openJob(const QString &jobId, QWidget *parent);

private:
    SolverMonitorDialog(const QString &jobId, QWidget *parent);
    void refresh();
    void refreshLog(const QString &path);

    QString jobId;
    QLabel *identity;
    QLabel *status;
    QPlainTextEdit *log;
#if RANGE_ENABLE_AGENT
    QPushButton *repair;
#endif
    QTimer timer;
    qint64 displayedLogSize = -1;
};

#endif
