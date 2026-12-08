#include <QHeaderView>
#include <QLayout>
#include <QLabel>
#include <QSet>

#include "application.h"
#include "model_command_host.h"
#include "ec_tree.h"
#include "variable_value_edit.h"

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

QList<SessionEntityID> targets(const Session &session, REnvironmentConditionType type)
{
    QList<SessionEntityID> result;
    if (type == R_ENVIRONMENT_CONDITION_NONE) return result;
    for (const auto &id : session.getSelectedEntityIDs())
    {
        const Model &model = session.getModel(id.getMid());
        const uint gid = model.getElementGroupID(id.getType(),id.getEid());
        if (gid != RConstants::eod && (REnvironmentCondition::getProblemTypeMask(type) & model.getProblemTaskTree().getProblemTypeMask())
            && model.getElementGroupPtr(gid)->hasEnvironmentCondition(type)) result.append(id);
    }
    return result;
}
}

ECTree::ECTree(QWidget *parent) : QTreeWidget(parent)
{
    this->setRootIsDecorated(false);
    this->setSelectionMode(QAbstractItemView::NoSelection);
    this->setColumnCount(3);
    this->setHeaderLabels({tr("Property"),tr("Value"),tr("Units")});
    this->setMinimumWidth(0);
    this->header()->setMinimumSectionSize(24);
    this->header()->setSectionResizeMode(0,QHeaderView::Stretch);
    this->header()->setSectionResizeMode(1,QHeaderView::Fixed);
    this->header()->setSectionResizeMode(2,QHeaderView::ResizeToContents);
    this->header()->resizeSection(1,this->fontMetrics().horizontalAdvance("-0.00000e+00") + 16);
}

void ECTree::populate()
{
    this->clear();
    const Session &session = *Application::instance()->getSession();
    const auto type = this->ec.getType();
    const auto ids = targets(session,type);
    QMap<uint,QString> documents;
    for (const auto &id : ids) documents.insert(id.getMid(),session.modelCommandStamp(id.getMid()).first);
    if (!ids.isEmpty())
    {
        QStringList scope;
        for (const auto &id : ids)
        {
            const auto &model = session.getModel(id.getMid());
            const auto *group = model.getElementGroupPtr(model.getElementGroupID(id.getType(),id.getEid()));
            QString name = tr("%1 group \"%2\"").arg(REntityGroup::getTypeName(id.getType()),group->getName());
            if (documents.size() > 1) name += tr(" (%1)").arg(model.getName());
            scope.append(name);
        }
        auto *item = new QTreeWidgetItem(this);
        item->setFirstColumnSpanned(true);
        QString summary = tr("Values from: %1").arg(scope.first());
        if (scope.size() > 1)
            summary += scope.size() <= 3 ? tr("\nSelected with this condition: %1").arg(scope.join(", "))
                                         : tr("\n%1 selected groups have this condition.").arg(scope.size());
        auto *hint = new QLabel(summary,this);
        hint->setObjectName("environmentConditionScopeHint");
        hint->setTextFormat(Qt::PlainText);
        hint->setWordWrap(true);
        hint->setContentsMargins(3,4,3,4);
        hint->setToolTip(QStringLiteral("<p>") + scope.join("\n").toHtmlEscaped().replace('\n',QStringLiteral("<br>")) +
                         QStringLiteral("</p><p>") + tr("An edit changes the enabled, single-value components in these groups.").toHtmlEscaped() +
                         QStringLiteral("</p>"));
        this->setItemWidget(item,0,hint);
    }
    for (uint i = 0; i < this->ec.size(); ++i)
    {
        const auto &component = this->ec.getComponent(i);
        auto *item = new QTreeWidgetItem(this);
        item->setText(0,component.getName());
        if (type == R_ENVIRONMENT_CONDITION_G_ACCELERATION)
        {
            switch (component.getType())
            {
                case R_VARIABLE_G_ACCELERATION_X: item->setText(0,tr("X")); break;
                case R_VARIABLE_G_ACCELERATION_Y: item->setText(0,tr("Y")); break;
                case R_VARIABLE_G_ACCELERATION_Z: item->setText(0,tr("Z")); break;
                default: break;
            }
        }
        item->setToolTip(0,component.getName());
        item->setText(2,component.getUnits());
        auto *edit = new VariableValueEdit(component.getType());
        edit->setToolTip(component.getName());
        edit->layout()->setContentsMargins(0,2,0,2);
        edit->setMinimumWidth(0);
        if (!component.empty()) edit->setValue(component.getValue(0));
        edit->setEnabled(component.getEnabled() && component.size() <= 1);
        this->setItemWidget(item,1,edit);
        if (auto *numeric = edit->findChild<ValueLineEdit *>())
        {
            numeric->setMinimumWidth(0);
            numeric->setAccessibleName(component.getName());
            const auto variable = component.getType();
            connect(numeric,&QLineEdit::editingFinished,this,[this,numeric,type,variable,ids,documents] {
                const Session &current = *Application::instance()->getSession();
                if (!numeric->isModified() || !numeric->hasAcceptableInput() || this->ec.getType() != type || ids != targets(current,type)) return;
                for (auto it = documents.cbegin(); it != documents.cend(); ++it)
                    if (current.modelCommandStamp(it.key()).first != it.value()) return;
                numeric->setModified(false);
                this->onEcValueChanged(variable,numeric->getValue());
            });
        }
        else connect(edit,&VariableValueEdit::valueChanged,this,&ECTree::onEcValueChanged);
    }
}

void ECTree::onEcSelected(REnvironmentConditionType type, bool applied)
{
    this->ec.setType(R_ENVIRONMENT_CONDITION_NONE);
    const Session &session = *Application::instance()->getSession();
    const auto ids = targets(session,type);
    if (applied && !ids.isEmpty())
    {
        const auto &id = ids.first();
        const Model &model = session.getModel(id.getMid());
        this->ec = model.getElementGroupPtr(model.getElementGroupID(id.getType(),id.getEid()))->getEnvironmentCondition(type);
    }
    this->populate();
}

void ECTree::onEcValueChanged(RVariableType variable, double value)
{
    Session &session = *Application::instance()->getSession();
    const auto type = this->ec.getType();
    QSet<uint> changed;
    const auto ids = targets(session,type);
    EditLock lock(session,ids);
    if (!lock) { QMetaObject::invokeMethod(this,[this] { this->populate(); },Qt::QueuedConnection); return; }
    QList<SessionEntityID> changedEntities;
    for (const auto &id : ids)
    {
        Model &model = session.getModel(id.getMid());
        auto &condition = model.getElementGroupPtr(model.getElementGroupID(id.getType(),id.getEid()))->getEnvironmentCondition(type);
        const uint pos = condition.findComponentPosition(variable);
        if (pos == RConstants::eod || !condition.getComponent(pos).getEnabled()) continue;
        auto &component = condition.getComponent(pos);
        if (component.size() > 1 || (!component.empty() && component.getValue(0) == value)) continue;
        if (!changed.contains(id.getMid()))
        {
            session.storeCurentModelVersion(id.getMid(),tr("Change environment condition"));
            changed.insert(id.getMid());
        }
        component.add(0,value);
        changedEntities.append(id);
    }
    lock.release();
    for (const auto &id : changedEntities) session.setEnvironmentConditionChanged(id.getMid(),id.getType(),id.getEid());
    // Notifications can rebuild this editor; do not touch its widgets afterwards.
    for (uint mid : changed) session.setProblemChanged(mid);
}
