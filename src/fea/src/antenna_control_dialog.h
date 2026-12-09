#ifndef ANTENNA_CONTROL_DIALOG_H
#define ANTENNA_CONTROL_DIALOG_H

#include <QDialog>
#include <memory>

class RModel;

class AntennaControlDialog final : public QDialog
{
    Q_OBJECT

public:
    enum class Start { Empty, CourseExample };
    explicit AntennaControlDialog(QWidget *parent = nullptr, Start start = Start::CourseExample);
    ~AntennaControlDialog() override;
    bool useDocument(const RModel &model, const QString &identity, quint64 revision);
    bool openFile(const QString &path);
    void sourceChanged(const QString &identity);

private:
    class Impl;
    std::unique_ptr<Impl> impl;
};

#endif // ANTENNA_CONTROL_DIALOG_H
