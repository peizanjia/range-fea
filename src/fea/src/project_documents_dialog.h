#ifndef PROJECT_DOCUMENTS_DIALOG_H
#define PROJECT_DOCUMENTS_DIALOG_H

#include <QDialog>
#include <QJsonObject>

class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QTreeWidget;
class Session;

class ProjectDocumentsDialog final : public QDialog
{
    Q_OBJECT

public:
    ProjectDocumentsDialog(Session &session, QWidget *parent);
    bool hasDocuments() const;

private:
    void refresh();
    QJsonObject selectedDocument() const;
    void updateDetails();
    void openSelected(bool frozenCopy);

    Session &session;
    QString projectId;
    QString catalogMessage;
    QLineEdit *workspace;
    QTreeWidget *documents;
    QPlainTextEdit *details;
    QPushButton *openSource;
    QPushButton *openSnapshot;
};

#endif // PROJECT_DOCUMENTS_DIALOG_H
