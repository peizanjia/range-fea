#include <QVBoxLayout>
#include <QSet>
#include <QSignalBlocker>
#include <QJsonDocument>
#include <QSaveFile>
#include <QLabel>
#include <QHBoxLayout>
#include <QDir>
#include <QFileInfo>
#include <QFileSystemWatcher>

#include <rbl_logger.h>
#include <rml_save_file.h>
#include <rml_file_io.h>
#include <rml_file_header.h>

#include <rgl_message_box.h>

#include "material_manager_tree.h"
#include "application.h"
#include "model_command_host.h"

namespace
{

class EditLock
{
    Session &session;
    bool owned = false;
    bool accepted = false;
public:
    EditLock(Session &s, const QList<SessionEntityID> &ids) : session(s)
    {
        if (ModelCommandHost::isMutationBlocked() || !s.trylock()) return;
        owned = true;
        if (ModelCommandHost::isMutationBlocked()) return;
        QSet<uint> checked;
        for (const auto &id : ids)
        {
            if (checked.contains(id.getMid())) continue;
            checked.insert(id.getMid());
            if (!s.canMutateDocument(id.getMid())) return;
        }
        accepted = true;
    }
    ~EditLock() { release(); }
    explicit operator bool() const { return accepted; }
    void release() { if (owned) { owned = false; session.unlock(); } }
};
}

MaterialManagerTree::MaterialManagerTree(QWidget *parent)
    : QWidget{parent}
    , problemTypeMask{R_PROBLEM_NONE}
{
    R_LOG_TRACE_IN;

    QIcon newIcon(":/icons/file/pixmaps/range-material_new.svg");
    QIcon deleteIcon(":/icons/file/pixmaps/range-material_delete.svg");

    QVBoxLayout *mainLayout = new QVBoxLayout;
    this->setLayout(mainLayout);

    this->sourceHint = new QLabel(tr("Select an entity to edit its material, or select a library row to edit the local library."),this);
    this->sourceHint->setObjectName("materialInspectorSource");
    this->sourceHint->setWordWrap(true);
    mainLayout->addWidget(this->sourceHint);
    this->treeWidget = new QTreeWidget;
    mainLayout->addWidget(this->treeWidget);

    this->treeWidget->setSelectionMode(QAbstractItemView::SingleSelection);
    this->treeWidget->setSortingEnabled(true);
    this->treeWidget->sortByColumn(ColumnName,Qt::AscendingOrder);

    this->treeWidget->setColumnCount(ColumnType::NunberOfColumns);

    QTreeWidgetItem* headerItem = new QTreeWidgetItem();
    headerItem->setText(ColumnName,tr("Name"));
    headerItem->setText(ColumnFile,tr("File"));
    this->treeWidget->setHeaderItem(headerItem);
    this->treeWidget->setRootIsDecorated(false);
    this->treeWidget->setColumnHidden(ColumnFile,true);
    this->treeWidget->setToolTip(tr("Check to assign material; uncheck to remove it from the selected entities."));
    this->treeWidget->resizeColumnToContents(ColumnName);
    this->treeWidget->resizeColumnToContents(ColumnFile);

    QHBoxLayout *buttonLayout = new QHBoxLayout;
    mainLayout->addLayout(buttonLayout);

    this->newButton = new QPushButton(newIcon,tr("New"));
    buttonLayout->addWidget(this->newButton);

    this->deleteButton = new QPushButton(deleteIcon,tr("Delete"));
    this->deleteButton->setDisabled(true);
    buttonLayout->addWidget(this->deleteButton);
    auto *unassign = new QPushButton(tr("Unassign"),this);
    unassign->setToolTip(tr("Remove material assignments from selected entities."));
    buttonLayout->addWidget(unassign);
    connect(unassign,&QPushButton::clicked,this,[this] {
        Session &session = *Application::instance()->getSession();
        const auto ids = session.getSelectedEntityIDs();
        EditLock lock(session,ids);
        if (!lock) return;
        QSet<uint> changed;
        QList<SessionEntityID> changedEntities;
        for (const auto &id : ids)
        {
            Model &model = session.getModel(id.getMid());
            const uint gid = model.getElementGroupID(id.getType(),id.getEid());
            if (gid == RConstants::eod) continue;
            auto *group = model.getElementGroupPtr(gid);
            if (group->getMaterial().getName().isEmpty()) continue;
            if (!changed.contains(id.getMid()))
            {
                session.storeCurentModelVersion(id.getMid(),tr("Remove material assignment"));
                changed.insert(id.getMid());
            }
            group->setMaterial(RMaterial());
            changedEntities.append(id);
        }
        lock.release();
        for (const auto &id : changedEntities) session.setMaterialChanged(id.getMid(),id.getType(),id.getEid());
        for (uint mid : changed) session.setProblemChanged(mid);
        this->onModelSelectionChanged(0);
    });

    QObject::connect(this->treeWidget, &QTreeWidget::itemChanged, this, &MaterialManagerTree::onItemChanged);
    QObject::connect(this->treeWidget, &QTreeWidget::itemDoubleClicked, this, &MaterialManagerTree::onItemDoubleClicked);
    QObject::connect(this->treeWidget, &QTreeWidget::itemSelectionChanged, this, &MaterialManagerTree::onItemSelectionChanged);

    QObject::connect(this->newButton, &QPushButton::clicked, this, &MaterialManagerTree::onMaterialNew);
    QObject::connect(this->deleteButton, &QPushButton::clicked, this, &MaterialManagerTree::onMaterialDelete);

    QObject::connect(Application::instance()->getSession(), &Session::modelSelectionChanged, this, &MaterialManagerTree::onModelSelectionChanged);
    QObject::connect(Application::instance()->getSession(), &Session::modelChanged, this,[this](uint id) {
        if (this->editingLibrary) this->updateCheckStates();
        else this->onModelSelectionChanged(id);
    },Qt::QueuedConnection);
    // ModelIO attaches completed models on the GUI thread. BlockingQueued
    // deadlocks when sender and receiver already run on that same thread.
    QObject::connect(Application::instance()->getSession(), &Session::modelAdded, this, &MaterialManagerTree::onModelAdded);
    QObject::connect(Application::instance()->getSession(), &Session::problemSelectionChanged, this, &MaterialManagerTree::onProblemChanged);

    QFileSystemWatcher *fileSystemWatcher = new QFileSystemWatcher(this);
    fileSystemWatcher->addPath(Application::instance()->getApplicationSettings()->getMaterialsDir());
    QObject::connect(fileSystemWatcher,&QFileSystemWatcher::directoryChanged,this,&MaterialManagerTree::onDirectoryChanged);

    this->onDirectoryChanged(Application::instance()->getApplicationSettings()->getMaterialsDir());

    R_LOG_TRACE_OUT;
}

void MaterialManagerTree::updateCheckStates()
{
    const Session &session = *Application::instance()->getSession();
    const auto ids = session.getSelectedEntityIDs();
    const QSignalBlocker blocker(this->treeWidget);
    for (int i = 0; i < this->treeWidget->topLevelItemCount(); ++i)
    {
        auto *item = this->treeWidget->topLevelItem(i);
        QString path = item->text(ColumnFile);
        RMaterial saved;
        try { saved = MaterialManagerTree::read(path); }
        catch (const RError &) { continue; }
        int eligible = 0, applied = 0;
        for (const auto &id : ids)
        {
            const Model &model = session.getModel(id.getMid());
            const uint gid = model.getElementGroupID(id.getType(),id.getEid());
            if (gid == RConstants::eod) continue;
            ++eligible;
            const auto &assigned = model.getElementGroupPtr(gid)->getMaterial();
            if (assigned.getID() == saved.getID() && assigned.getName() == saved.getName()
                && assigned.propertiesEqual(saved)) ++applied;
        }
        const Qt::CheckState state = applied == 0 ? Qt::Unchecked : applied == eligible ? Qt::Checked : Qt::PartiallyChecked;
        item->setCheckState(ColumnName,state);
        item->setData(ColumnFile,Qt::UserRole,state);
        item->setToolTip(ColumnName,tr("Checked only when the selected entities use this exact library material and its saved properties. Check to assign library values."));
    }
}

void MaterialManagerTree::updateProblemTypeMask()
{
    R_LOG_TRACE_IN;
    QList<uint> selectedModelIDs = Application::instance()->getSession()->getSelectedModelIDs();

    this->problemTypeMask = R_PROBLEM_NONE;
    for (int i=0;i<selectedModelIDs.size();i++)
    {
        this->problemTypeMask |= Application::instance()->getSession()->getModel(selectedModelIDs[i]).getProblemTaskTree().getProblemTypeMask();
    }

    bool signalsBlockedOld = this->treeWidget->signalsBlocked();
    this->treeWidget->blockSignals(true);
    for (int i=0;i<this->treeWidget->topLevelItemCount();i++)
    {
        QTreeWidgetItem *item = this->treeWidget->topLevelItem(i);

        QString filePath = item->text(ColumnType::ColumnFile);
        RMaterial material;
        try
        {
            material = MaterialManagerTree::read(filePath);
            item->setText(ColumnType::ColumnFile,filePath);
        }
        catch (const RError &error)
        {
            RLogger::error("Failed to read material file \"%s\". %s\n",
                           filePath.toUtf8().constData(),
                           error.getMessage().toUtf8().constData());
        }
        this->setItemValid(item,material.validForProblemType(this->problemTypeMask));
    }
    this->treeWidget->blockSignals(signalsBlockedOld);
    R_LOG_TRACE_OUT
}

void MaterialManagerTree::setItemValid(QTreeWidgetItem *item, bool valid)
{
    R_LOG_TRACE;
    QFont font = item->font(ColumnType::ColumnName);
    font.setBold(valid);
    font.setItalic(!valid);
    item->setFont(ColumnType::ColumnName,font);
}

void MaterialManagerTree::updateItem(QTreeWidgetItem *item, const RMaterial &material, const QString &filePath, bool setSelected)
{
    R_LOG_TRACE_IN;

    bool signalsBlockedOld = this->treeWidget->signalsBlocked();
    this->treeWidget->blockSignals(true);
    item->setText(ColumnType::ColumnName,material.getName());
    item->setData(ColumnType::ColumnName,Qt::UserRole,QVariant(material.getName()));
    item->setData(ColumnType::ColumnName,Qt::CheckStateRole,QVariant(Qt::Unchecked));
    this->setItemValid(item,material.validForProblemType(this->problemTypeMask));
    item->setText(ColumnType::ColumnFile,filePath);
    // item->setData(ColumnType::ColumnFile,Qt::UserRole,QVariant(material.getID()));
    item->setData(ColumnType::ColumnFile,Qt::UserRole,QVariant(Qt::Unchecked));
    QFont font = item->font(ColumnType::ColumnFile);
    font.setItalic(true);
    item->setFont(ColumnType::ColumnFile,font);
    this->treeWidget->resizeColumnToContents(ColumnType::ColumnName);
    this->treeWidget->resizeColumnToContents(ColumnType::ColumnFile);
    this->treeWidget->blockSignals(signalsBlockedOld);
    if (setSelected)
    {
        this->treeWidget->clearSelection();
        item->setSelected(true);
    }

    R_LOG_TRACE_OUT;
}

QStringList MaterialManagerTree::findFiles(const QString &name) const
{
    R_LOG_TRACE_IN;
    QStringList fileNames;
    for (int i=0; i<this->treeWidget->topLevelItemCount(); i++)
    {
        if (name == this->treeWidget->topLevelItem(i)->text(ColumnType::ColumnName))
        {
            fileNames.append(this->treeWidget->topLevelItem(i)->text(ColumnType::ColumnFile));
        }
    }
    R_LOG_TRACE_RETURN(fileNames);
}

QString MaterialManagerTree::findAvailableName(const QString &name) const
{
    R_LOG_TRACE_IN;
    QString newName(name);

    uint incr = 0;
    bool findNext = true;
    while (findNext)
    {
        findNext = false;
        for (int i=0; i<this->treeWidget->topLevelItemCount(); i++)
        {
            if (newName == this->treeWidget->topLevelItem(i)->text(ColumnType::ColumnName))
            {
                newName = name + " - " + QString::number(++incr);
                findNext = true;
                break;
            }
        }
    }
    R_LOG_TRACE_RETURN(newName);
}

int MaterialManagerTree::compareModelMaterial(const RMaterial &material) const
{
    R_LOG_TRACE_IN;

    QStringList fileNames = this->findFiles(material.getName());
    if (fileNames.empty())
    {
        R_LOG_TRACE_RETURN(-1);
    }

    bool matsDiffer = true;
    for (QString filePath : std::as_const(fileNames))
    {
        try
        {
            RMaterial cmpMaterial = MaterialManagerTree::read(filePath);
            if (cmpMaterial.propertiesEqual(material))
            {
                matsDiffer = false;
            }
        }
        catch (const RError &error)
        {
            RLogger::error("Failed to read material file \"%s\". %s\n", filePath.toUtf8().constData(), error.getMessage().toUtf8().constData());
        }
    }
    R_LOG_TRACE_RETURN(int(matsDiffer));
}

QString MaterialManagerTree::buildFilePath(const RMaterial &material)
{
    QDir materialsDir(Application::instance()->getApplicationSettings()->getMaterialsDir());
    return materialsDir.filePath(material.getID().toString(QUuid::WithoutBraces) + "." + RMaterial::getDefaultFileExtension());
}

RMaterial MaterialManagerTree::read(QString &filePath)
{
    RMaterial material;
    material.read(filePath);

    QString suggestedFilePath = MaterialManagerTree::buildFilePath(material);
    if (filePath != suggestedFilePath)
    {
        Session &session = *Application::instance()->getSession();
        EditLock lock(session,session.getSelectedEntityIDs());
        if (!lock) return material;
        if (QFileInfo::exists(suggestedFilePath))
        {
            RMaterial existing;
            existing.read(suggestedFilePath);
            if (existing.getID() != material.getID() || existing.getName() != material.getName() || !existing.propertiesEqual(material))
                return material;
        }
        RLogger::info("Converting material file \"%s\" to \"%s\".\n",
                      filePath.toUtf8().constData(),
                      suggestedFilePath.toUtf8().constData());

        // Write the material in the default format first so that the material
        // is never lost in case the conversion fails.
        MaterialManagerTree::write(suggestedFilePath,material);

        // Remove the former file only if it is not the file which has just been
        // written - the paths may differ while pointing to the same file on
        // case insensitive file systems.
        if (QFileInfo(filePath) != QFileInfo(suggestedFilePath))
        {
            if (!QFile::remove(filePath))
            {
                RLogger::error("Failed to remove material file \"%s\".\n",filePath.toUtf8().constData());
            }
        }

        filePath = suggestedFilePath;
    }

    return material;
}

void MaterialManagerTree::write(const QString &fileName, const RMaterial &material)
{
    // Legacy library files can remain unconverted while a model task owns the
    // session. Preserve their format and check publication in every format.
    const QString extension = QFileInfo(fileName).suffix().toLower();
    if (extension == RMaterial::File::Ascii::extension || extension == RMaterial::File::Binary::extension)
    {
        const bool ascii = extension == RMaterial::File::Ascii::extension;
        RSaveFile file(fileName,ascii ? RSaveFile::ASCII : RSaveFile::BINARY);
        if (!file.open(QIODevice::WriteOnly | (ascii ? QIODevice::Text : QIODevice::NotOpen)))
            throw RError(RError::Type::WriteFile,R_ERROR_REF,"Failed to open material: %s",file.errorString().toUtf8().constData());
        const RFileHeader header(R_FILE_TYPE_MATERIAL,RMaterial::version);
        if (ascii) { RFileIO::writeAscii(file,header); RFileIO::writeAscii(file,material); }
        else { RFileIO::writeBinary(file,header); RFileIO::writeBinary(file,material); }
        if (!file.commit()) throw RError(RError::Type::WriteFile,R_ERROR_REF,"Failed to save material: %s",file.errorString().toUtf8().constData());
        return;
    }
    if (extension != RMaterial::File::Json::extension)
        throw RError(RError::Type::InvalidFileName,R_ERROR_REF,"Unsupported material file extension.");
    QSaveFile file(fileName);
    const QByteArray data = QJsonDocument(material.toJson()).toJson();
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit())
        throw RError(RError::Type::WriteFile,R_ERROR_REF,"Failed to save material: %s",file.errorString().toUtf8().constData());
}

void MaterialManagerTree::onMaterialChanged(const RMaterial &material)
{
    if (material.getName().isEmpty() || material.getID() != this->editingMaterialID) return;
    Session &session = *Application::instance()->getSession();
    const auto ids = session.getSelectedEntityIDs();
    if (!this->editingLibrary && ids != this->editingTargets) return;
    if (!this->editingLibrary)
        for (auto it = this->editingDocuments.cbegin(); it != this->editingDocuments.cend(); ++it)
            if (session.modelCommandStamp(it.key()) != it.value())
            {
                QMetaObject::invokeMethod(this,[this] { this->onModelSelectionChanged(0); },Qt::QueuedConnection);
                return;
            }
    EditLock lock(session,ids);
    if (!lock)
    {
        lock.release();
        QMetaObject::invokeMethod(this,[this] { this->onModelSelectionChanged(0); },Qt::QueuedConnection);
        return;
    }
    if (this->editingLibrary)
    {
        // Explicit library edits never rewrite model assignments. Rechecking
        // the library row is the separate, visible assignment operation.
        const QString path = this->editingLibraryPath;
        try
        {
            RMaterial saved;
            saved.read(path);
            if (saved.getID() != this->editingMaterialID)
                throw RError(RError::Type::Application,R_ERROR_REF,"The selected library file changed its material identity.");
            MaterialManagerTree::write(path,material);
        }
        catch (const RError &error)
        {
            RLogger::error("Failed to save material: %s\n",error.getMessage().toUtf8().constData());
            lock.release();
            QMetaObject::invokeMethod(this,[this] { this->onItemSelectionChanged(); },Qt::QueuedConnection);
        }
        return;
    }
    QSet<uint> changed;
    QList<SessionEntityID> changedEntities;
    for (const auto &id : ids)
    {
        Model &model = session.getModel(id.getMid());
        const uint gid = model.getElementGroupID(id.getType(),id.getEid());
        if (gid == RConstants::eod) continue;
        auto *group = model.getElementGroupPtr(gid);
        if (group->getMaterial().getID() != this->editingMaterialID) continue;
        if (!changed.contains(id.getMid()))
        {
            session.storeCurentModelVersion(id.getMid(),tr("Change material"));
            changed.insert(id.getMid());
        }
        group->setMaterial(material);
        changedEntities.append(id);
    }
    lock.release();
    for (const auto &id : changedEntities) session.setMaterialChanged(id.getMid(),id.getType(),id.getEid());
    for (uint mid : changed) session.setProblemChanged(mid);
    for (auto it = this->editingDocuments.begin(); it != this->editingDocuments.end(); ++it)
        it.value() = session.modelCommandStamp(it.key());
    this->updateCheckStates();
}

void MaterialManagerTree::onDirectoryChanged(const QString &path)
{
    R_LOG_TRACE_IN;

    QFileInfoList fileInfoList = QDir(path).entryInfoList(QDir::Files | QDir::NoDotAndDotDot,QDir::Name);

    for (int i=this->treeWidget->topLevelItemCount()-1; i>=0; i--)
    {
        QString fileName = this->treeWidget->topLevelItem(i)->text(ColumnType::ColumnFile);
        bool fileInList = false;
        for (auto iter = fileInfoList.cbegin(); iter != fileInfoList.cend(); ++iter)
        {
            if (fileName == iter->filePath())
            {
                try
                {
                    RMaterial material = MaterialManagerTree::read(fileName);
                    this->updateItem(this->treeWidget->topLevelItem(i), material, fileName, false);
                    fileInfoList.erase(iter);
                    fileInList = true;
                }
                catch (const RError &error)
                {
                    RLogger::error("Failed to read material file \"%s\". %s\n",
                                   fileName.toUtf8().constData(),
                                   error.getMessage().toUtf8().constData());
                }

                break;
            }
        }
        if (!fileInList)
        {
            this->treeWidget->takeTopLevelItem(i);
        }
    }

    for (const QFileInfo &fileInfo : std::as_const(fileInfoList))
    {
        QString filePath = fileInfo.filePath();
        try
        {
            RMaterial material = MaterialManagerTree::read(filePath);
            QTreeWidgetItem *item = new QTreeWidgetItem(this->treeWidget);
            this->updateItem(item, material, filePath, false);
        }
        catch (const RError &error)
        {
            RLogger::error("Failed to read material file \"%s\". %s\n", filePath.toUtf8().constData(), error.getMessage().toUtf8().constData());
        }
    }

    for (int type=ColumnType::ColumnName;type<ColumnType::NunberOfColumns;type++)
    {
        this->treeWidget->resizeColumnToContents(type);
    }
    this->updateCheckStates();
    R_LOG_TRACE_OUT;
}

void MaterialManagerTree::onModelSelectionChanged(uint)
{
    R_LOG_TRACE_IN;
    this->updateProblemTypeMask();
    this->updateCheckStates();
    const Session &session = *Application::instance()->getSession();
    this->editingLibrary = false;
    this->editingLibraryPath.clear();
    this->editingTargets = session.getSelectedEntityIDs();
    this->editingDocuments.clear();
    for (const auto &id : this->editingTargets) this->editingDocuments.insert(id.getMid(),session.modelCommandStamp(id.getMid()));
    { const QSignalBlocker blocker(this->treeWidget); this->treeWidget->clearSelection(); }
    for (const auto &id : session.getSelectedEntityIDs())
    {
        const Model &model = session.getModel(id.getMid());
        const uint gid = model.getElementGroupID(id.getType(),id.getEid());
        if (gid != RConstants::eod && !model.getElementGroupPtr(gid)->getMaterial().getName().isEmpty())
        {
            this->editingMaterialID = model.getElementGroupPtr(gid)->getMaterial().getID();
            this->sourceHint->setText(tr("Selected entity material: %1. Changes affect selected entities with this material identity.")
                                      .arg(model.getElementGroupPtr(gid)->getMaterial().getName()));
            emit this->materialSelected(model.getElementGroupPtr(gid)->getMaterial());
            R_LOG_TRACE_OUT;
            return;
        }
    }
    this->editingMaterialID = QUuid();
    this->sourceHint->setText(tr("No material assigned. Check a library row to assign one."));
    emit this->materialSelected(RMaterial());
    R_LOG_TRACE_OUT;
}

void MaterialManagerTree::onModelAdded(uint modelID)
{
    Session &session = *Application::instance()->getSession();
    if (ModelCommandHost::isMutationBlocked() || session.isVerifiedArtifactPublication(modelID))
    {
        this->onProblemChanged(modelID);
        return;
    }
    const auto source = session.modelCommandStamp(modelID);
    QMap<QString,RMaterial> unknown, different;
    const Model &model = session.getModel(modelID);
    for (uint gid = 0; gid < model.getNElementGroups(); ++gid)
    {
        const auto &material = model.getElementGroupPtr(gid)->getMaterial();
        if (material.getName().isEmpty()) continue;
        const int comparison = this->compareModelMaterial(material);
        if (comparison < 0) unknown.insert(material.getName(),material);
        else if (comparison > 0) different.insert(material.getName(),material);
    }
    const auto import = [this,&session,modelID,source](const QMap<QString,RMaterial> &materials, bool conflict) {
        if (materials.isEmpty()) return;
        QStringList names;
        for (auto it = materials.cbegin(); it != materials.cend(); ++it) names << it.key().toHtmlEscaped();
        const QString message = (conflict
            ? tr("These model materials differ from the local library: %1. Add separate library copies?")
            : tr("These model materials are absent from the local library: %1. Add them to the library?"))
            .arg(names.join(", ")) + "<p>" + tr("The model keeps its assigned materials and property values.") + "</p>";
        if (RMessageBox::question(this,conflict ? tr("Different materials") : tr("Unknown materials"),message) != RMessageBox::Yes) return;
        if (session.modelCommandStamp(modelID) != source) return;
        EditLock lock(session,{SessionEntityID(modelID,R_ENTITY_GROUP_NONE,0)});
        if (!lock || session.modelCommandStamp(modelID) != source) return;
        for (auto it = materials.cbegin(); it != materials.cend(); ++it)
        {
            RMaterial copy = it.value();
            // A fresh identity prevents a same-ID source from overwriting the
            // library entry whose properties caused the conflict.
            copy.setID(QUuid::createUuid());
            copy.setName(this->findAvailableName(it.key() + (conflict ? " - " + tr("Imported") : QString())));
            try { MaterialManagerTree::write(MaterialManagerTree::buildFilePath(copy),copy); }
            catch (const RError &error) { RLogger::error("Failed to import material: %s\n",error.getMessage().toUtf8().constData()); return; }
        }
    };
    import(unknown,false);
    // The first modal interaction can close or replace the source document.
    if (session.modelCommandStamp(modelID) != source) return;
    import(different,true);
    this->onProblemChanged(modelID);
}

void MaterialManagerTree::onProblemChanged(uint)
{
    R_LOG_TRACE_IN;
    this->updateProblemTypeMask();
    R_LOG_TRACE_OUT;
}

void MaterialManagerTree::onItemChanged(QTreeWidgetItem *item, int column)
{
    if (!item || column != ColumnName) return;
    Session &session = *Application::instance()->getSession();
    const auto ids = session.getSelectedEntityIDs();
    EditLock lock(session,ids);
    if (!lock)
    {
        const QSignalBlocker blocker(this->treeWidget);
        item->setText(ColumnName,item->data(ColumnName,Qt::UserRole).toString());
        this->updateCheckStates();
        return;
    }
    const QSignalBlocker blocker(this->treeWidget);
    const QString oldName = item->data(ColumnName,Qt::UserRole).toString();
    const QString newName = item->text(ColumnName);
    QString path = item->text(ColumnFile);
    RMaterial material;
    try
    {
        material = MaterialManagerTree::read(path);
        if (oldName != newName)
        {
            material.setName(newName);
            MaterialManagerTree::write(path,material);
            item->setData(ColumnName,Qt::UserRole,newName);
        }
    }
    catch (const RError &error)
    {
        item->setText(ColumnName,oldName);
        this->updateCheckStates();
        RLogger::error("Failed to read or save material: %s\n",error.getMessage().toUtf8().constData());
        return;
    }
    QSet<uint> changed;
    QList<SessionEntityID> changedEntities;
    const auto state = item->checkState(ColumnName);
    const bool assignmentChanged = state != Qt::PartiallyChecked && state != Qt::CheckState(item->data(ColumnFile,Qt::UserRole).toInt());
    if (assignmentChanged)
    {
        for (const auto &id : ids)
        {
            Model &model = session.getModel(id.getMid());
            const uint gid = model.getElementGroupID(id.getType(),id.getEid());
            if (gid == RConstants::eod) continue;
            auto *group = model.getElementGroupPtr(gid);
            if (state == Qt::Unchecked && group->getMaterial().getID() != material.getID()) continue;
            if (!changed.contains(id.getMid()))
            {
                session.storeCurentModelVersion(id.getMid(),tr("Change material assignment"));
                changed.insert(id.getMid());
            }
            group->setMaterial(assignmentChanged && state == Qt::Unchecked ? RMaterial() : material);
            changedEntities.append(id);
        }
    }
    lock.release();
    for (const auto &id : changedEntities) session.setMaterialChanged(id.getMid(),id.getType(),id.getEid());
    for (uint mid : changed) session.setProblemChanged(mid);
    this->updateCheckStates();
    if (assignmentChanged) this->onModelSelectionChanged(0);
    else this->onItemSelectionChanged();
}

void MaterialManagerTree::onItemDoubleClicked(QTreeWidgetItem *item, int column)
{
    R_LOG_TRACE_IN;
    this->blockSignals(true);
    if (column == ColumnType::ColumnName)
    {
        item->setFlags(item->flags() | Qt::ItemIsEditable);
    }
    else
    {
        if (item->flags() & Qt::ItemIsEditable)
        {
            item->setFlags(item->flags() ^ Qt::ItemIsEditable);
        }
    }
    this->blockSignals(false);
    R_LOG_TRACE_OUT;
}

void MaterialManagerTree::onItemSelectionChanged()
{
    R_LOG_TRACE_IN;

    QList<QTreeWidgetItem*> items = this->treeWidget->selectedItems();

    this->deleteButton->setEnabled(items.count());

    if (items.count() == 0)
    {
        this->editingMaterialID = QUuid();
        this->editingLibraryPath.clear();
        this->editingTargets.clear();
        this->editingDocuments.clear();
        emit this->materialSelected(RMaterial());
    }
    else
    {
        for (QTreeWidgetItem *item : std::as_const(items))
        {
            QString filePath = item->text(ColumnType::ColumnFile);
            RMaterial material;
            try
            {
                material = MaterialManagerTree::read(filePath);
                item->setText(ColumnType::ColumnFile,filePath);
            }
            catch (const RError &error)
            {
                RLogger::error("Failed to read material file \"%s\". %s\n",
                               filePath.toUtf8().constData(),
                               error.getMessage().toUtf8().constData());
            }

            this->editingLibrary = true;
            this->editingLibraryPath = filePath;
            this->editingTargets.clear();
            this->editingMaterialID = material.getID();
            this->sourceHint->setText(tr("Local library material: %1. Changes update this library entry; check its row to assign it to selected entities.").arg(material.getName()));
            emit this->materialSelected(material);
        }
    }
    R_LOG_TRACE_OUT;
}

void MaterialManagerTree::onMaterialNew()
{
    Session &session = *Application::instance()->getSession();
    EditLock lock(session,session.getSelectedEntityIDs());
    if (!lock) return;
    R_LOG_TRACE_IN;
    RMaterial material = RMaterial::generateDefault();
    material.setName(MaterialManagerTree::findAvailableName(tr("New material")));
    QString filePath = MaterialManagerTree::buildFilePath(material);

    try
    {
        MaterialManagerTree::write(filePath,material);
    }
    catch (const RError &error)
    {
        RLogger::error("Failed to write material file \"%s\". %s\n", filePath.toUtf8().constData(), error.getMessage().toUtf8().constData());
    }
    R_LOG_TRACE_OUT;
}

void MaterialManagerTree::onMaterialDelete()
{
    R_LOG_TRACE_IN;
    QList<QTreeWidgetItem*> selectedItems = this->treeWidget->selectedItems();
    for (QTreeWidgetItem *item : std::as_const(selectedItems))
    {
        QString fileName = item->text(ColumnType::ColumnName);
        QString filePath = item->text(ColumnType::ColumnFile);

        QString question = tr("Are you sure you want to delete selected material?")
                           + "<p>" + fileName + "<pre>" + filePath + "</pre></p>";

        if (RMessageBox::question(this,tr("Remove material"),question) == RMessageBox::Yes)
        {
            Session &session = *Application::instance()->getSession();
            EditLock lock(session,session.getSelectedEntityIDs());
            if (!lock) return;
            if (!QFile::remove(filePath))
            {
                RLogger::error("Failed to delete material file \"%s\".\n", filePath.toUtf8().constData());
            }
        }
    }
    R_LOG_TRACE_OUT;
}
