#include <QDialogButtonBox>
#include <QDir>
#include <QFileInfo>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStringList>
#include <QTreeWidget>
#include <QVBoxLayout>

#include "project_documents_dialog.h"
#include "session.h"

namespace
{
QString documentId(const QJsonObject &document)
{
    return document.value(QStringLiteral("persistentDocumentId")).toString();
}

bool hasSource(const QJsonObject &document)
{
    return !document.value(QStringLiteral("sourcePath")).toString().isEmpty()
        && !document.value(QStringLiteral("savedArtifactHash")).toString().isEmpty()
        && !document.value(QStringLiteral("sourceRevision")).toString().isEmpty();
}

bool hasSnapshot(const QJsonObject &document)
{
    return !document.value(QStringLiteral("snapshotRelativePath")).toString().isEmpty()
        && !document.value(QStringLiteral("modelSha256")).toString().isEmpty();
}
}

ProjectDocumentsDialog::ProjectDocumentsDialog(Session &session, QWidget *parent)
    : QDialog(parent), session(session)
{
    setObjectName(QStringLiteral("projectDocumentsDialog"));
    setWindowTitle(tr("Project models"));
    setSizeGripEnabled(true);
    resize(900, 480);

    auto *layout = new QVBoxLayout(this);
    auto *workspaceLayout = new QHBoxLayout;
    auto *workspaceLabel = new QLabel(tr("&Workspace"), this);
    workspace = new QLineEdit(this);
    workspace->setReadOnly(true);
    workspaceLabel->setBuddy(workspace);
    workspaceLayout->addWidget(workspaceLabel);
    workspaceLayout->addWidget(workspace, 1);
    layout->addLayout(workspaceLayout);

    auto *splitter = new QSplitter(Qt::Vertical, this);
    splitter->setChildrenCollapsible(false);
    documents = new QTreeWidget(splitter);
    documents->setObjectName(QStringLiteral("projectDocuments"));
    documents->setAccessibleName(tr("Models in the project"));
    documents->setHeaderLabels({tr("Name"), tr("State"), tr("Source")});
    documents->setSelectionMode(QAbstractItemView::SingleSelection);
    documents->setSelectionBehavior(QAbstractItemView::SelectRows);
    documents->setRootIsDecorated(false);
    documents->setUniformRowHeights(true);
    documents->setTextElideMode(Qt::ElideMiddle);
    documents->header()->resizeSection(0, 230);
    documents->header()->resizeSection(1, 155);
    documents->setSortingEnabled(true);
    documents->sortItems(0, Qt::AscendingOrder);
    splitter->addWidget(documents);

    details = new QPlainTextEdit(splitter);
    details->setObjectName(QStringLiteral("projectDocumentDetails"));
    details->setAccessibleName(tr("Selected model details"));
    details->setReadOnly(true);
    details->setTabChangesFocus(true);
    splitter->addWidget(details);
    splitter->setSizes({275, 130});
    splitter->setStretchFactor(0, 1);
    layout->addWidget(splitter, 1);

    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, this);
    auto *refreshButton = buttons->addButton(tr("&Refresh"), QDialogButtonBox::ActionRole);
    openSource = buttons->addButton(tr("Open &source"), QDialogButtonBox::ActionRole);
    openSource->setObjectName(QStringLiteral("openProjectDocumentSource"));
    openSnapshot = buttons->addButton(tr("Open snapshot &copy"), QDialogButtonBox::ActionRole);
    openSnapshot->setObjectName(QStringLiteral("openProjectDocumentSnapshotCopy"));
    for (auto *button : {refreshButton, openSource, openSnapshot, buttons->button(QDialogButtonBox::Close)})
        button->setAutoDefault(false);
    layout->addWidget(buttons);

    connect(documents, &QTreeWidget::itemSelectionChanged, this, &ProjectDocumentsDialog::updateDetails);
    connect(documents, &QTreeWidget::itemActivated, this, [this] { openSelected(false); });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(refreshButton, &QPushButton::clicked, this, &ProjectDocumentsDialog::refresh);
    connect(openSource, &QPushButton::clicked, this, [this] { openSelected(false); });
    connect(openSnapshot, &QPushButton::clicked, this, [this] { openSelected(true); });
    refresh();
    documents->setFocus(Qt::OtherFocusReason);
}

bool ProjectDocumentsDialog::hasDocuments() const
{
    return documents->topLevelItemCount() > 0;
}

void ProjectDocumentsDialog::refresh()
{
    // An active Session::projectContext() flushes queued changes and can write to
    // the catalog. Read the active catalog directly for this browser.
    const auto *catalog = session.getProjectCatalog();
    QString queryError;
    const QJsonObject context = catalog ? catalog->query(&queryError) : session.projectContext();
    const QString nextProjectId = context.value(QStringLiteral("projectId")).toString();
    const QString selectedId = nextProjectId == projectId ? documentId(selectedDocument()) : QString();
    projectId = nextProjectId;
    workspace->setText(QDir::toNativeSeparators(session.projectWorkspace()));
    workspace->setCursorPosition(workspace->text().size());
    workspace->setToolTip(QStringLiteral("<qt>%1</qt>").arg(workspace->text().toHtmlEscaped()));
    catalogMessage.clear();

    const QSignalBlocker blocker(documents);
    documents->clear();
    if (projectId.isEmpty())
    {
        catalogMessage = catalog ? queryError : context.value(QStringLiteral("error")).toString();
        if (catalogMessage.isEmpty()) catalogMessage = tr("The project workspace is unavailable.");
        updateDetails();
        return;
    }

    QTreeWidgetItem *selected = nullptr;
    documents->setSortingEnabled(false);
    const QJsonArray records = context.value(QStringLiteral("documents")).toArray();
    for (const QJsonValue &value : records)
    {
        const QJsonObject document = value.toObject();
        const QString id = documentId(document);
        if (id.isEmpty() || document.value(QStringLiteral("tombstone")).toBool()) continue;

        const QString label = document.value(QStringLiteral("label")).toString();
        const QString source = QDir::toNativeSeparators(document.value(QStringLiteral("sourcePath")).toString());
        const QString state = !hasSource(document) ? tr("No saved source")
                            : document.value(QStringLiteral("dirty")).toBool() ? tr("Unsaved edits")
                                                                                : tr("Saved");
        const QString fileName = QFileInfo(QDir::fromNativeSeparators(source)).fileName();
        auto *item = new QTreeWidgetItem(documents, {label, state, fileName});
        item->setData(0, Qt::UserRole, document);
        // Qt tooltips can interpret catalog text as rich text.
        item->setToolTip(0, QStringLiteral("<qt>%1</qt>").arg(label.toHtmlEscaped()));
        if (!source.isEmpty()) item->setToolTip(2, QStringLiteral("<qt>%1</qt>").arg(source.toHtmlEscaped()));
        if (id == selectedId) selected = item;
    }
    documents->setSortingEnabled(true);
    if (selected || hasDocuments()) documents->setCurrentItem(selected ? selected : documents->topLevelItem(0));
    updateDetails();
}

QJsonObject ProjectDocumentsDialog::selectedDocument() const
{
    const auto *item = documents->currentItem();
    return item && item->isSelected() ? item->data(0, Qt::UserRole).toJsonObject() : QJsonObject{};
}

void ProjectDocumentsDialog::updateDetails()
{
    const QJsonObject document = selectedDocument();
    const bool alreadyOpen = !document.isEmpty() && session.findOpenProjectModel(documentId(document)) != RConstants::eod;
    openSource->setText(alreadyOpen ? tr("Show open &model")
                      : document.value(QStringLiteral("dirty")).toBool() && hasSource(document) ? tr("Open &saved copy")
                      : tr("Open &source"));
    openSource->setEnabled(alreadyOpen || hasSource(document));
    openSnapshot->setEnabled(hasSnapshot(document));
    if (document.isEmpty())
    {
        details->setPlainText(!catalogMessage.isEmpty() ? catalogMessage
                             : hasDocuments() ? tr("Select a model to see its details.")
                                              : tr("This project has no models."));
        return;
    }

    const QString source = QDir::toNativeSeparators(document.value(QStringLiteral("sourcePath")).toString());
    const QString resolved = QDir::toNativeSeparators(document.value(QStringLiteral("resolvedSourcePath")).toString());
    QStringList lines{source.isEmpty() ? tr("No saved source") : tr("Saved source: %1").arg(source)};
    if (!resolved.isEmpty() && resolved != source) lines << tr("Resolved source: %1").arg(resolved);
    if (hasSnapshot(document))
    {
        const QString path = QDir::toNativeSeparators(document.value(QStringLiteral("snapshotRelativePath")).toString());
        const QString revision = document.value(QStringLiteral("snapshotSourceRevision")).toString();
        lines << tr("Snapshot copy (%1): %2").arg(revision, path);
    }
    else
    {
        lines << tr("No frozen snapshot");
    }
    lines << tr("Document ID: %1").arg(documentId(document));
    details->setPlainText(lines.join(QLatin1Char('\n')));
}

void ProjectDocumentsDialog::openSelected(bool frozenCopy)
{
    const QJsonObject document = selectedDocument();
    const QString id = documentId(document);
    if (id.isEmpty() || (frozenCopy ? !openSnapshot->isEnabled() : !openSource->isEnabled())) return;
    QString error;
    if (session.openProjectDocument(projectId, id, frozenCopy, &error, document))
    {
        accept();
        return;
    }
    QMessageBox message(QMessageBox::Warning, tr("Could not open project model"),
                        error.isEmpty() ? tr("The selected project model could not be opened.") : error,
                        QMessageBox::Ok, this);
    message.setTextFormat(Qt::PlainText);
    message.exec();
}
