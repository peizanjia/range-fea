#ifndef ANTENNA_CONTROL_DIALOG_H
#define ANTENNA_CONTROL_DIALOG_H

#include <QDialog>
#include <memory>

class AntennaControlDialog final : public QDialog
{
    Q_OBJECT

public:
    explicit AntennaControlDialog(QWidget *parent = nullptr);
    ~AntennaControlDialog() override;

private:
    class Impl;
    std::unique_ptr<Impl> impl;
};

#endif // ANTENNA_CONTROL_DIALOG_H
