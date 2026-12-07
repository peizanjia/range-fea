#include <QList>
#include <QMap>
#include <QMessageBox>
#include <QScopedValueRollback>
#include <QSet>
#include <QSignalBlocker>

#include "bc_manager_tree.h"
#include "application.h"
#include "model_command_host.h"

typedef enum _BoundaryConditionTreeColumn
{
    BC_TREE_COLUMN_NAME = 0,
    BC_TREE_N_COLUMNS
} BoundaryConditionTreeColumn;

bool BoundaryConditionSelection::isEligible(RBoundaryConditionType bcType,
                                            REntityGroupType entityType,
                                            RProblemTypeMask problemTypes)
{
    if (!(RBoundaryCondition::getProblemTypeMask(bcType) & problemTypes))
    {
        return false;
    }
    switch (entityType)
    {
        case R_ENTITY_GROUP_POINT: return RBoundaryCondition::getApplyOnPoint(bcType);
        case R_ENTITY_GROUP_LINE: return RBoundaryCondition::getApplyOnLine(bcType);
        case R_ENTITY_GROUP_SURFACE: return RBoundaryCondition::getApplyOnSurface(bcType);
        case R_ENTITY_GROUP_VOLUME: return RBoundaryCondition::getApplyOnVolume(bcType);
        default: return false;
    }
}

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

struct BoundaryConditionState
{
    qsizetype eligible = 0;
    qsizetype applied = 0;

    Qt::CheckState checkState() const
    {
        if (this->applied == 0)
        {
            return Qt::Unchecked;
        }
        return this->applied == this->eligible ? Qt::Checked : Qt::PartiallyChecked;
    }
};

BoundaryConditionState conditionState(const Session &session, const QList<SessionEntityID> &entityIDs,
                                      RBoundaryConditionType bcType)
{
    BoundaryConditionState state;
    for (const SessionEntityID &id : entityIDs)
    {
        const Model &model = session.getModel(id.getMid());
        if (BoundaryConditionSelection::isEligible(bcType,id.getType(),model.getProblemTaskTree().getProblemTypeMask()))
        {
            const uint groupID = model.getElementGroupID(id.getType(),id.getEid());
            if (groupID == RConstants::eod) continue;
            ++state.eligible;
            const auto *group = model.getElementGroupPtr(groupID);
            if (group->hasBoundaryCondition(bcType))
            {
                ++state.applied;
            }
        }
    }
    return state;
}
}

BCManagerTree::BCManagerTree(QWidget *parent) :
    QTreeWidget(parent),
    doNotPopulate(false)
{
    this->setSelectionMode(QAbstractItemView::SingleSelection);
    this->setSortingEnabled(true);
    this->sortByColumn(BC_TREE_COLUMN_NAME,Qt::AscendingOrder);

    this->setColumnCount(BC_TREE_N_COLUMNS);

    QTreeWidgetItem* headerItem = new QTreeWidgetItem();
    headerItem->setText(BC_TREE_COLUMN_NAME,tr("Name"));
    this->setHeaderItem(headerItem);
    this->setHeaderHidden(true);
    this->setRootIsDecorated(false);

    QObject::connect(Application::instance()->getSession(),
                     &Session::problemSelectionChanged,
                     this,
                     &BCManagerTree::onProblemChanged);
    QObject::connect(Application::instance()->getSession(),
                     &Session::modelSelectionChanged,
                     this,
                     &BCManagerTree::onModelSelectionChanged);
    QObject::connect(Application::instance()->getSession(),
                     &Session::modelChanged,
                     this,
                     &BCManagerTree::onModelSelectionChanged);
    QObject::connect(this,&BCManagerTree::itemChanged,
                     this,&BCManagerTree::onItemChanged);
    QObject::connect(this,&BCManagerTree::itemSelectionChanged,
                     this,&BCManagerTree::onItemSelectionChanged);
}

void BCManagerTree::setAppliedOnly(bool enabled)
{
    this->appliedOnly = enabled;
    this->populate();
}

void BCManagerTree::populate()
{
    if (this->doNotPopulate)
    {
        return;
    }

    const Session &session = *Application::instance()->getSession();
    const QList<SessionEntityID> selectedEntityIDs = session.getSelectedEntityIDs();

    QList<QTreeWidgetItem*> selectedItemsList = this->selectedItems();
    // Following is a hack to not to clear selected types list if item is being deselected.
    if (selectedItemsList.size() > 0)
    {
        this->selectedTypes.clear();
    }
    for (int i=0;i<selectedItemsList.size();i++)
    {
        this->selectedTypes.append(RBoundaryConditionType(selectedItemsList[i]->data(BC_TREE_COLUMN_NAME,Qt::UserRole).toInt()));
    }

    this->blockSignals(true);

    this->clear();

    QMap<RBoundaryConditionType, BoundaryConditionState> eligible;
    bool hasApplied = false;
    for (RBoundaryConditionType bcType = (RBoundaryConditionType)((int)R_BOUNDARY_CONDITION_NONE + 1);
                                bcType < R_BOUNDARY_CONDITION_N_TYPES;
                                bcType ++)
    {
        const auto state = conditionState(session,selectedEntityIDs,bcType);
        if (state.eligible > 0) eligible.insert(bcType,state);
        hasApplied |= state.applied > 0;
    }
    for (auto condition = eligible.cbegin(); condition != eligible.cend(); ++condition)
    {
        const auto bcType = condition.key();
        const auto &state = condition.value();
        if (this->appliedOnly && hasApplied && state.applied == 0)
        {
            continue;
        }

        QTreeWidgetItem *itemModel = new QTreeWidgetItem(this);
        if (RBoundaryCondition::getExplicit(bcType))
        {
            itemModel->setForeground(BC_TREE_COLUMN_NAME,this->palette().brush(QPalette::Active,QPalette::Text));
            QFont font(itemModel->font(BC_TREE_COLUMN_NAME));
            font.setBold(true);
            itemModel->setFont(BC_TREE_COLUMN_NAME,font);
        }
        itemModel->setText(BC_TREE_COLUMN_NAME, RBoundaryCondition::getName(bcType));
        itemModel->setCheckState(BC_TREE_COLUMN_NAME,state.checkState());
        if (state.eligible < selectedEntityIDs.size())
        {
            itemModel->setToolTip(BC_TREE_COLUMN_NAME,tr("Can be applied to %1 of %2 selected entities.")
                                  .arg(state.eligible).arg(selectedEntityIDs.size()));
        }
        itemModel->setData(BC_TREE_COLUMN_NAME,Qt::UserRole,QVariant(bcType));
    }

    for (int i=0;i<this->topLevelItemCount();i++)
    {
        this->topLevelItem(i)->setSelected(false);
        for (int j=0;j<this->selectedTypes.size();j++)
        {
            if (this->selectedTypes[j] == RBoundaryConditionType(this->topLevelItem(i)->data(BC_TREE_COLUMN_NAME,Qt::UserRole).toInt()))
            {
                this->topLevelItem(i)->setSelected(true);
                break;
            }
        }
    }

    if (this->appliedOnly && this->topLevelItemCount() == 1)
        this->topLevelItem(0)->setSelected(true);

    this->blockSignals(false);

    emit this->itemSelectionChanged();
}
void BCManagerTree::onModelSelectionChanged(uint)
{
    this->populate();
}

void BCManagerTree::onProblemChanged(uint)
{
    this->populate();
}

void BCManagerTree::onItemChanged(QTreeWidgetItem *item, int column)
{
    if (this->doNotPopulate || !item || column != BC_TREE_COLUMN_NAME || item->checkState(column) == Qt::PartiallyChecked)
    {
        return;
    }

    QScopedValueRollback<bool> suspendPopulate(this->doNotPopulate,true);
    Session &session = *Application::instance()->getSession();
    const auto bcType = RBoundaryConditionType(item->data(column,Qt::UserRole).toInt());
    const bool adding = item->checkState(column) == Qt::Checked;
    const auto entityIDs = session.getSelectedEntityIDs();

    struct Change
    {
        SessionEntityID id;
        QList<RBoundaryConditionType> conflicts;
    };
    QList<Change> changes;
    QSet<RBoundaryConditionType> conflictTypes;
    for (const SessionEntityID &id : entityIDs)
    {
        const Model &model = session.getModel(id.getMid());
        const uint groupID = model.getElementGroupID(id.getType(),id.getEid());
        if (groupID == RConstants::eod)
        {
            continue;
        }
        const auto *group = model.getElementGroupPtr(groupID);
        if (group->hasBoundaryCondition(bcType) == adding)
        {
            continue;
        }

        Change change{id,{}};
        if (adding)
        {
            const auto problemTypes = model.getProblemTaskTree().getProblemTypeMask();
            if (!BoundaryConditionSelection::isEligible(bcType,id.getType(),problemTypes))
            {
                continue;
            }
            for (RBoundaryConditionType conflict : RBoundaryCondition::getConflictTypes(problemTypes,bcType))
            {
                if (group->hasBoundaryCondition(conflict))
                {
                    change.conflicts.append(conflict);
                    conflictTypes.insert(conflict);
                }
            }
        }
        changes.append(change);
    }

    if (!conflictTypes.isEmpty())
    {
        QMap<uint,QPair<QString,quint64>> stamps;
        for (const Change &change : changes)
        {
            const uint modelID = change.id.getMid();
            if (!stamps.contains(modelID))
            {
                stamps.insert(modelID,session.modelCommandStamp(modelID));
            }
        }
        QString message = tr("The following boundary conditions will be removed from entities receiving the new condition.") + "<ul>";
        for (RBoundaryConditionType conflict : conflictTypes)
        {
            message += "<li><b>" + RBoundaryCondition::getName(conflict).toHtmlEscaped() + "</b></li>";
        }
        message += "</ul>";

        const auto response = QMessageBox::question(this,tr("Remove boundary conditions?"),message,
                                                    QMessageBox::Ok | QMessageBox::Cancel,QMessageBox::Cancel);
        if (entityIDs != session.getSelectedEntityIDs())
        {
            // Selection changes during the modal dialog could not repopulate the tree.
            QMetaObject::invokeMethod(this,[this]() { this->populate(); },Qt::QueuedConnection);
            return;
        }
        for (auto stamp = stamps.cbegin(); stamp != stamps.cend(); ++stamp)
        {
            if (stamp.value() != session.modelCommandStamp(stamp.key()))
            {
                QMetaObject::invokeMethod(this,[this]() { this->populate(); },Qt::QueuedConnection);
                return;
            }
        }
        if (response != QMessageBox::Ok)
        {
            changes.clear();
        }
    }

    EditLock lock(session,entityIDs);
    if (!lock) { QMetaObject::invokeMethod(this,[this] { this->populate(); },Qt::QueuedConnection); return; }
    QList<uint> changedModelIDs;
    for (const Change &change : changes)
    {
        const SessionEntityID &id = change.id;
        Model &model = session.getModel(id.getMid());
        auto *group = model.getElementGroupPtr(model.getElementGroupID(id.getType(),id.getEid()));
        if (!changedModelIDs.contains(id.getMid()))
        {
            session.storeCurentModelVersion(id.getMid(),adding ? tr("Apply boundary condition") : tr("Remove boundary condition"));
            changedModelIDs.append(id.getMid());
        }
        if (adding)
        {
            for (RBoundaryConditionType conflict : change.conflicts)
            {
                group->removeBoundaryCondition(conflict);
            }
            group->addBoundaryCondition(model.generateDefaultBoundayCondition(bcType,id.getType(),id.getEid()));
        }
        else
        {
            group->removeBoundaryCondition(bcType);
        }
    }

    lock.release();
    for (const Change &change : changes)
        session.setBoundaryConditionChanged(change.id.getMid(),change.id.getType(),change.id.getEid());
    for (uint modelID : changedModelIDs)
    {
        session.setProblemChanged(modelID);
    }

    // Keep the current item alive while Qt is handling its check-state change.
    {
        const QSignalBlocker blocker(this);
        const auto currentEntityIDs = session.getSelectedEntityIDs();
        for (int i=0;i<this->topLevelItemCount();i++)
        {
            auto *row = this->topLevelItem(i);
            const auto type = RBoundaryConditionType(row->data(column,Qt::UserRole).toInt());
            row->setCheckState(column,conditionState(session,currentEntityIDs,type).checkState());
        }
        if (adding && !changes.isEmpty() && item->checkState(column) != Qt::Unchecked)
            this->setCurrentItem(item, column, QItemSelectionModel::ClearAndSelect);
    }
    this->onItemSelectionChanged();
}

void BCManagerTree::onItemSelectionChanged()
{
    QList<QTreeWidgetItem *> items = this->selectedItems();
    emit this->bcSelected(R_BOUNDARY_CONDITION_NONE,false);
    for (int i=0;i<items.size();i++)
    {
        RBoundaryConditionType bcType = (RBoundaryConditionType)items[i]->data(BC_TREE_COLUMN_NAME,Qt::UserRole).toInt();
        bool applied = (items[i]->checkState(BC_TREE_COLUMN_NAME) != Qt::Unchecked);
        emit this->bcSelected(bcType,applied);
    }
}

void BCManagerTree::onBcSelected()
{
    // Selection signals only refresh the condition editor.
}
