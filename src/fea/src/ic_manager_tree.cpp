#include <QScopedValueRollback>
#include <QSet>
#include <QSignalBlocker>

#include "application.h"
#include "model_command_host.h"
#include "ic_manager_tree.h"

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

bool eligible(const Model &model, const SessionEntityID &id, RInitialConditionType type)
{
    return model.getElementGroupID(id.getType(),id.getEid()) != RConstants::eod
        && (RInitialCondition::getProblemTypeMask(type) & model.getProblemTaskTree().getProblemTypeMask());
}

Qt::CheckState conditionState(const Session &session, const QList<SessionEntityID> &ids, RInitialConditionType type)
{
    int applied = 0, count = 0;
    for (const auto &id : ids)
    {
        const Model &model = session.getModel(id.getMid());
        if (!eligible(model,id,type)) continue;
        ++count;
        if (model.getElementGroupPtr(model.getElementGroupID(id.getType(),id.getEid()))->hasInitialCondition(type)) ++applied;
    }
    return applied == 0 ? Qt::Unchecked : applied == count ? Qt::Checked : Qt::PartiallyChecked;
}
}

ICManagerTree::ICManagerTree(QObject *parent) : QTreeWidget(static_cast<QWidget *>(parent)), doNotPopulate(false)
{
    this->setSelectionMode(QAbstractItemView::SingleSelection);
    this->setSortingEnabled(true);
    this->sortByColumn(0,Qt::AscendingOrder);
    this->setColumnCount(1);
    this->setHeaderLabel(tr("Name"));
    this->setHeaderHidden(true);
    this->setRootIsDecorated(false);
    this->setToolTip(tr("Check to apply; uncheck to remove. Select an applied condition to edit its values."));
    auto *session = Application::instance()->getSession();
    connect(session,&Session::problemChanged,this,&ICManagerTree::onProblemChanged);
    connect(session,&Session::problemSelectionChanged,this,&ICManagerTree::onProblemChanged);
    connect(session,&Session::modelSelectionChanged,this,&ICManagerTree::onModelSelectionChanged);
    connect(session,&Session::modelChanged,this,&ICManagerTree::onModelSelectionChanged);
    connect(this,&QTreeWidget::itemChanged,this,&ICManagerTree::onItemChanged);
    connect(this,&QTreeWidget::itemSelectionChanged,this,&ICManagerTree::onItemSelectionChanged);
}

void ICManagerTree::populate()
{
    if (this->doNotPopulate) return;
    const Session &session = *Application::instance()->getSession();
    const auto ids = session.getSelectedEntityIDs();
    if (!this->selectedItems().isEmpty()) this->selectedTypes.clear();
    for (const auto *item : this->selectedItems())
        this->selectedTypes.append(RInitialConditionType(item->data(0,Qt::UserRole).toInt()));
    {
        const QSignalBlocker blocker(this);
        this->clear();
        for (auto type = RInitialConditionType(R_INITIAL_CONDITION_NONE + 1); type < R_INITIAL_CONDITION_N_TYPES; type++)
        {
            bool available = false;
            for (const auto &id : ids)
                available |= eligible(session.getModel(id.getMid()),id,type);
            if (!available) continue;
            auto *item = new QTreeWidgetItem(this);
            item->setText(0,RInitialCondition::getName(type));
            item->setData(0,Qt::UserRole,type);
            item->setCheckState(0,conditionState(session,ids,type));
            item->setSelected(this->selectedTypes.contains(type));
        }
    }
    this->onItemSelectionChanged();
}

void ICManagerTree::onModelSelectionChanged(uint) { this->populate(); }
void ICManagerTree::onProblemChanged(uint) { QMetaObject::invokeMethod(this,[this] { this->populate(); },Qt::QueuedConnection); }

void ICManagerTree::onItemChanged(QTreeWidgetItem *item, int column)
{
    if (this->doNotPopulate || !item || column != 0 || item->checkState(0) == Qt::PartiallyChecked) return;
    QScopedValueRollback<bool> suspend(this->doNotPopulate,true);
    Session &session = *Application::instance()->getSession();
    const auto type = RInitialConditionType(item->data(0,Qt::UserRole).toInt());
    const bool adding = item->checkState(0) == Qt::Checked;
    QSet<uint> changed;
    const auto ids = session.getSelectedEntityIDs();
    EditLock lock(session,ids);
    if (!lock) { QMetaObject::invokeMethod(this,[this] { this->populate(); },Qt::QueuedConnection); return; }
    QList<SessionEntityID> changedEntities;
    for (const auto &id : ids)
    {
        Model &model = session.getModel(id.getMid());
        if (!eligible(model,id,type)) continue;
        auto *group = model.getElementGroupPtr(model.getElementGroupID(id.getType(),id.getEid()));
        if (group->hasInitialCondition(type) == adding) continue;
        if (!changed.contains(id.getMid()))
        {
            session.storeCurentModelVersion(id.getMid(),adding ? tr("Apply initial condition") : tr("Remove initial condition"));
            changed.insert(id.getMid());
        }
        if (adding) group->addInitialCondition(RInitialCondition(type));
        else group->removeInitialCondition(type);
        changedEntities.append(id);
    }
    lock.release();
    for (const auto &id : changedEntities) session.setInitialConditionChanged(id.getMid(),id.getType(),id.getEid());
    for (uint mid : changed) session.setProblemChanged(mid);
    {
        const QSignalBlocker blocker(this);
        item->setCheckState(0,conditionState(session,session.getSelectedEntityIDs(),type));
        if (adding) this->setCurrentItem(item,0,QItemSelectionModel::ClearAndSelect);
    }
    this->onItemSelectionChanged();
}

void ICManagerTree::onItemSelectionChanged()
{
    emit this->icSelected(R_INITIAL_CONDITION_NONE,false);
    for (const auto *item : this->selectedItems())
        emit this->icSelected(RInitialConditionType(item->data(0,Qt::UserRole).toInt()),item->checkState(0) != Qt::Unchecked);
}

void ICManagerTree::onIcSelected() {}
