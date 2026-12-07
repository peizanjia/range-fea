#include <algorithm>

#include <QMap>
#include <QLabel>
#include <QHeaderView>
#include <QLayout>
#include <QSlider>
#include <QSet>

#include "component_edit_dialog.h"
#include "application.h"
#include "model_command_host.h"
#include "bc_manager_tree.h"
#include "bc_tree.h"
#include "direction_widget.h"
#include "variable_value_edit.h"
#include "push_button.h"

typedef enum _BCTreeColumn
{
    BC_TREE_PROPERTY_NAME = 0,
    BC_TREE_PROPERTY_VALUE,
    BC_TREE_PROPERTY_UNITS,
    BC_TREE_PROPERTY_TYPE,
    BC_TREE_N_COLUMNS
} BCTreeColumn;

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

QList<SessionEntityID> conditionTargets(const Session &session, RBoundaryConditionType bcType)
{
    QList<SessionEntityID> targets;
    if (bcType == R_BOUNDARY_CONDITION_NONE)
    {
        return targets;
    }
    for (const SessionEntityID &id : session.getSelectedEntityIDs())
    {
        const Model &model = session.getModel(id.getMid());
        if (BoundaryConditionSelection::isEligible(bcType,id.getType(),model.getProblemTaskTree().getProblemTypeMask()))
        {
            const uint groupID = model.getElementGroupID(id.getType(),id.getEid());
            if (groupID == RConstants::eod) continue;
            const auto *group = model.getElementGroupPtr(groupID);
            if (group->hasBoundaryCondition(bcType))
            {
                targets.append(id);
            }
        }
    }
    return targets;
}

bool sameValues(const RConditionComponent &first, const RConditionComponent &second)
{
    if (first.size() != second.size())
    {
        return false;
    }
    for (uint i=0;i<first.size();i++)
    {
        if (first.getKey(i) != second.getKey(i) || first.getValue(i) != second.getValue(i))
        {
            return false;
        }
    }
    return true;
}
}

BCTree::BCTree(QWidget *parent) :
    QTreeWidget(parent),
    populatePending(false)
{
    this->setRootIsDecorated(true);
    this->setSelectionMode(QAbstractItemView::NoSelection);

    this->setColumnCount(BC_TREE_N_COLUMNS);

    QTreeWidgetItem* headerItem = new QTreeWidgetItem();
    headerItem->setText(BC_TREE_PROPERTY_TYPE,tr("Property type"));
    headerItem->setText(BC_TREE_PROPERTY_NAME,tr("Property"));
    headerItem->setText(BC_TREE_PROPERTY_VALUE,tr("Value"));
    headerItem->setText(BC_TREE_PROPERTY_UNITS,tr("Units"));
    this->setHeaderItem(headerItem);

    this->setColumnHidden(BC_TREE_PROPERTY_TYPE,true);
    this->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    this->setMinimumWidth(0);
    this->setIndentation(12);
    this->header()->setMinimumSectionSize(24);
    this->header()->setSectionResizeMode(BC_TREE_PROPERTY_NAME,QHeaderView::Stretch);
    this->header()->setSectionResizeMode(BC_TREE_PROPERTY_VALUE,QHeaderView::Fixed);
    this->header()->setSectionResizeMode(BC_TREE_PROPERTY_UNITS,QHeaderView::ResizeToContents);
    this->header()->resizeSection(BC_TREE_PROPERTY_VALUE,this->fontMetrics().horizontalAdvance("-0.00000e+00") + 16);

    QObject::connect(this,&QTreeWidget::itemChanged,this,&BCTree::onItemChanged);

    this->populate();
}

void BCTree::showEvent(QShowEvent *event)
{
    QTreeWidget::showEvent(event);
    if (this->bc.getHasLocalDirection()) this->drawLocalRotationBegin();
    emit this->annotationsChanged(this->annotationCondition());
}

void BCTree::hideEvent(QHideEvent *event)
{
    QTreeWidget::hideEvent(event);
    this->drawLocalRotationEnd();
    emit this->annotationsChanged(R_BOUNDARY_CONDITION_NONE);
}

void BCTree::populate()
{
    // Check states are assigned below - do not take them for user edits.
    bool signalsWereBlocked = this->blockSignals(true);

    this->clear();
    const auto *session = Application::instance()->getSession();
    const auto type = this->bc.getType();
    const auto targets = conditionTargets(*session, type);
    QMap<uint, QString> targetDocuments;
    for (const auto &target : targets)
        targetDocuments.insert(target.getMid(), session->modelCommandStamp(target.getMid()).first);

    for (uint i=0;i<this->bc.size();i++)
    {
        RConditionComponent component = this->bc.getComponent(i);

        QTreeWidgetItem *item = new QTreeWidgetItem(this);
        item->setData(BC_TREE_PROPERTY_TYPE,Qt::DisplayRole,QVariant(component.getType()));
        QString name = component.getName();
        switch (component.getType())
        {
            case R_VARIABLE_FORCE_X: case R_VARIABLE_FORCE_UNIT_AREA_X: case R_VARIABLE_DISPLACEMENT_X: name = tr("X"); break;
            case R_VARIABLE_FORCE_Y: case R_VARIABLE_FORCE_UNIT_AREA_Y: case R_VARIABLE_DISPLACEMENT_Y: name = tr("Y"); break;
            case R_VARIABLE_FORCE_Z: case R_VARIABLE_FORCE_UNIT_AREA_Z: case R_VARIABLE_DISPLACEMENT_Z: name = tr("Z"); break;
            default: break;
        }
        item->setText(BC_TREE_PROPERTY_NAME,name);
        item->setToolTip(BC_TREE_PROPERTY_NAME,component.getName());
        item->setText(BC_TREE_PROPERTY_UNITS,component.getUnits());
        if (this->bc.getOptional() || !component.getEnabled())
        {
            item->setCheckState(BC_TREE_PROPERTY_NAME,component.getEnabled() ? Qt::Checked : Qt::Unchecked);
            item->setToolTip(BC_TREE_PROPERTY_NAME,component.getEnabled()
                ? tr("Uncheck to exclude this component from the solve.")
                : tr("This component is excluded from the solve. Check to enable it."));
        }
        VariableValueEdit *lineEdit = new VariableValueEdit(component.getType());
        lineEdit->layout()->setContentsMargins(0,2,0,2);
        lineEdit->setMinimumWidth(0);
        if (auto *numeric = lineEdit->findChild<ValueLineEdit *>())
        {
            numeric->setMinimumWidth(0);
            numeric->setAccessibleName(component.getName());
            numeric->setToolTip(component.getName() + " [" + component.getUnits() + "]");
        }
        if (!component.empty())
        {
            lineEdit->setValue(component.getValue(0));
        }
        this->setItemWidget(item,BC_TREE_PROPERTY_VALUE,lineEdit);
        if (component.size() > 1)
        {
            lineEdit->setDisabled(true);
        }
        if (!component.getEnabled())
        {
            lineEdit->setDisabled(true);
        }

        QTreeWidgetItem *child = new QTreeWidgetItem(item);
        child->setFirstColumnSpanned(true);
        PushButton *buttonValues = new PushButton(uint(component.getType()),tr("Time history…"));
        buttonValues->setEnabled(component.getEnabled());
        this->setItemWidget(child,BC_TREE_PROPERTY_NAME,buttonValues);

        if (auto *numeric = lineEdit->findChild<ValueLineEdit *>())
        {
            const auto variable = component.getType();
            connect(numeric, &QLineEdit::editingFinished, this,
                    [this, session, numeric, type, variable, targets, targetDocuments] {
                if (!numeric->isModified() || !numeric->hasAcceptableInput() || this->bc.getType() != type ||
                    targets != conditionTargets(*session, type))
                    return;
                for (auto target = targetDocuments.cbegin(); target != targetDocuments.cend(); ++target)
                    if (session->modelCommandStamp(target.key()).first != target.value())
                        return;
                numeric->setModified(false);
                this->onBcValueChanged(variable, numeric->getValue());
            });
        }
        else
            connect(lineEdit, &VariableValueEdit::valueChanged, this, &BCTree::onBcValueChanged);
        QObject::connect(buttonValues,&PushButton::clicked,this,&BCTree::onButtonValueClicked);
    }

    if (this->bc.getType() == R_BOUNDARY_CONDITION_FORCE || this->bc.getType() == R_BOUNDARY_CONDITION_DISPLACEMENT_ROLLER)
    {
        uint lineElements = 0;
        for (const auto &id : targets)
            if (id.getType() == R_ENTITY_GROUP_LINE)
                lineElements += session->getModel(id.getMid()).getLine(id.getEid()).size();
        if (lineElements > 0)
        {
            auto *item = new QTreeWidgetItem(this);
            item->setFirstColumnSpanned(true);
            auto *hint = new QLabel(this->bc.getType() == R_BOUNDARY_CONDITION_FORCE
                ? tr("Force is per line element (N). Selected lines contain %1 elements.").arg(lineElements)
                : tr("Line roller: the local direction is the free sliding tangent. Transverse displacement is held at zero."),this);
            hint->setObjectName("lineForceScopeHint");
            hint->setWordWrap(true);
            hint->setContentsMargins(3,4,3,4);
            this->setItemWidget(item,BC_TREE_PROPERTY_NAME,hint);
        }
    }

    if (bc.getHasLocalDirection())
    {
        // A point entity has no geometry to derive a direction from, so the
        // entered one is always used. On a line or a surface the direction is
        // derived from the element direction or the element normals unless the
        // user asks for the entered one to be used instead.
        const auto targets = conditionTargets(*Application::instance()->getSession(),this->bc.getType());
        const bool pointSelected = std::any_of(targets.cbegin(),targets.cend(),[](const SessionEntityID &id) {
            return id.getType() == R_ENTITY_GROUP_POINT;
        });

        if (!pointSelected)
        {
            QTreeWidgetItem *overrideItem = new QTreeWidgetItem(this);
            overrideItem->setText(BC_TREE_PROPERTY_NAME,tr("Use entered local direction"));
            overrideItem->setToolTip(BC_TREE_PROPERTY_NAME,
                                     tr("Uncheck to derive the local direction from the geometry of the entity."));
            overrideItem->setCheckState(BC_TREE_PROPERTY_NAME,
                                        bc.getExplicitLocalDirection() ? Qt::Checked : Qt::Unchecked);
            overrideItem->setData(BC_TREE_PROPERTY_TYPE,Qt::DisplayRole,QVariant(int(R_VARIABLE_NONE)));
        }

        if (pointSelected || bc.getExplicitLocalDirection())
        {
            QTreeWidgetItem *item = new QTreeWidgetItem(this);
            item->setFirstColumnSpanned(true);

            DirectionWidget *directionWidget = new DirectionWidget(tr("Local direction"),bc.getLocalDirection());
            directionWidget->hideButtons();
            // Numeric direction controls remain available in narrow docks.
            for (auto *slider : directionWidget->findChildren<QSlider *>()) slider->hide();
            directionWidget->layout()->setContentsMargins(4,4,4,4);
            this->setItemWidget(item,BC_TREE_PROPERTY_NAME,directionWidget);

            QObject::connect(directionWidget,&DirectionWidget::changed,this,&BCTree::onDirectionChanged);
        }
    }
    else
    {
        this->drawLocalRotationEnd();
    }

    this->blockSignals(signalsWereBlocked);
    if (this->bc.getHasLocalDirection()) this->drawLocalRotationBegin();

    QStringList scope;
    for (const auto &target : targets)
    {
        const auto &model = session->getModel(target.getMid());
        const auto groupId = model.getElementGroupID(target.getType(),target.getEid());
        const QString name = model.getElementGroupPtr(groupId)->getName();
        scope.append(targetDocuments.size() > 1 ? model.getName() + " / " + name : name);
    }
    emit this->scopeChanged(scope.join(", "));
    emit this->annotationsChanged(this->annotationCondition());
}

RBoundaryConditionType BCTree::annotationCondition() const
{
    return this->annotationsEnabled && this->isVisible() ? this->bc.getType() : R_BOUNDARY_CONDITION_NONE;
}

void BCTree::setAnnotationsEnabled(bool enabled)
{
    this->annotationsEnabled = enabled;
    if (enabled && this->bc.getHasLocalDirection()) this->drawLocalRotationBegin();
    else this->drawLocalRotationEnd();
    emit this->annotationsChanged(this->annotationCondition());
}

void BCTree::schedulePopulate()
{
    // Rebuilding the tree deletes its items. Doing that directly from an item
    // signal would destroy the item Qt is still working with, so the rebuild is
    // postponed until the current event has been fully processed.
    if (this->populatePending)
    {
        return;
    }
    this->populatePending = true;
    QMetaObject::invokeMethod(this,[this](){
        this->populatePending = false;
        this->populate();
    },Qt::QueuedConnection);
}

void BCTree::onItemChanged(QTreeWidgetItem *item, int column)
{
    if (!item || column != BC_TREE_PROPERTY_NAME)
    {
        return;
    }

    const bool checked = item->checkState(BC_TREE_PROPERTY_NAME) == Qt::Checked;
    const auto variableType = RVariableType(item->data(BC_TREE_PROPERTY_TYPE,Qt::DisplayRole).toInt());

    if (this->updateSelectedEntities([variableType,checked](RBoundaryCondition &condition) {
        if (variableType == R_VARIABLE_NONE)
        {
            if (!condition.getHasLocalDirection() || condition.getExplicitLocalDirection() == checked)
            {
                return false;
            }
            condition.setExplicitLocalDirection(checked);
            return true;
        }

        // A saved disabled component can be restored even when the condition
        // normally requires it. Only optional components can be switched off.
        const uint position = condition.findComponentPosition(variableType);
        if (position == RConstants::eod || (!condition.getOptional() && !checked))
        {
            return false;
        }

        auto &component = condition.getComponent(position);
        if (component.getEnabled() == checked)
        {
            return false;
        }
        component.setEnabled(checked);
        return true;
    }))
    {
        this->schedulePopulate();
    }
}

bool BCTree::updateSelectedEntities(const std::function<bool(RBoundaryCondition &)> &edit)
{
    Session &session = *Application::instance()->getSession();
    const auto type = this->bc.getType();
    const auto targets = conditionTargets(session,type);
    EditLock lock(session,targets);
    if (!lock) { this->schedulePopulate(); return false; }
    QList<SessionEntityID> changedEntities;
    QList<uint> changedModelIDs;
    for (const SessionEntityID &id : targets)
    {
        Model &model = session.getModel(id.getMid());
        auto *group = model.getElementGroupPtr(model.getElementGroupID(id.getType(),id.getEid()));
        auto &condition = group->getBoundaryCondition(type);
        RBoundaryCondition candidate(condition);
        if (!edit(candidate))
        {
            continue;
        }

        if (!changedModelIDs.contains(id.getMid()))
        {
            session.storeCurentModelVersion(id.getMid(),tr("Edit boundary condition"));
            changedModelIDs.append(id.getMid());
        }
        condition = candidate;
        changedEntities.append(id);
        if (id == targets.front())
        {
            this->bc = condition;
        }
    }

    lock.release();
    for (const SessionEntityID &id : changedEntities)
    {
        session.setBoundaryConditionChanged(id.getMid(),id.getType(),id.getEid());
    }
    for (uint modelID : changedModelIDs)
    {
        session.setProblemChanged(modelID);
    }
    return !changedEntities.isEmpty();
}

void BCTree::drawLocalRotationBegin()
{
    this->drawLocalRotationEnd();
    if (!this->annotationsEnabled || !this->isVisible()) return;
    // Local previews used to be broadcast to every model window. Keep each
    // window's directions in that model's own coordinate system and scope.
    QSet<uint> modelIDs;
    for (const auto &target : conditionTargets(*Application::instance()->getSession(),this->bc.getType()))
        modelIDs.insert(target.getMid());
    for (uint modelID : modelIDs)
        emit this->localDirectionsChanged(modelID,this->findSelectedEntityLocalDirections(modelID));
}

void BCTree::drawLocalRotationEnd()
{
    Application::instance()->getSession()->setEndDrawLocalDirections();
}

QList<RLocalDirection> BCTree::findSelectedEntityLocalDirections(uint modelID) const
{
    QList<RLocalDirection> localDirections;

    const Session &session = *Application::instance()->getSession();
    for (const SessionEntityID &id : conditionTargets(session,this->bc.getType()))
    {
        if (id.getMid() != modelID) continue;
        const Model &model = session.getModel(id.getMid());
        const auto *group = model.getElementGroupPtr(model.getElementGroupID(id.getType(),id.getEid()));
        const auto &condition = group->getBoundaryCondition(this->bc.getType());
        if (!condition.getHasLocalDirection() || id.getType() == R_ENTITY_GROUP_VOLUME)
        {
            continue;
        }

        QSet<uint> nodeIDs;
        for (uint i=0;i<group->size();i++)
        {
            const RElement &element = model.getElement(group->get(i));
            if (id.getType() == R_ENTITY_GROUP_POINT)
            {
                for (uint j=0;j<element.size();j++)
                {
                    nodeIDs.insert(element.getNodeId(j));
                }
                continue;
            }

            RR3Vector center;
            element.findCenter(model.getNodes(),center[0],center[1],center[2]);
            if (condition.getExplicitLocalDirection())
            {
                localDirections.append(RLocalDirection(center,condition.getLocalDirection()));
            }
            else if (id.getType() == R_ENTITY_GROUP_LINE)
            {
                RR3Vector d1, d2, d3;
                RSegment(model.getNode(element.getNodeId(0)),model.getNode(element.getNodeId(1))).findPerpendicularVectors(d1,d2,d3);
                localDirections.append(RLocalDirection(center,d2));
                localDirections.append(RLocalDirection(center,d3));
            }
            else if (id.getType() == R_ENTITY_GROUP_SURFACE)
            {
                RR3Vector normal;
                element.findNormal(model.getNodes(),normal[0],normal[1],normal[2]);
                localDirections.append(RLocalDirection(center,normal));
            }
        }
        for (uint nodeID : nodeIDs)
        {
            localDirections.append(RLocalDirection(model.getNode(nodeID).toVector(),condition.getLocalDirection()));
        }
    }

    return localDirections;
}

void BCTree::onBcSelected(RBoundaryConditionType bcType, bool applied)
{
    const Session &session = *Application::instance()->getSession();
    const auto targets = applied ? conditionTargets(session,bcType) : QList<SessionEntityID>();
    this->setToolTip(QString());
    if (targets.isEmpty())
    {
        this->bc.setType(R_BOUNDARY_CONDITION_NONE);
        this->drawLocalRotationEnd();
        this->clear();
        emit this->scopeChanged(QString());
        emit this->annotationsChanged(R_BOUNDARY_CONDITION_NONE);
        return;
    }

    const auto &first = targets.front();
    const Model &model = session.getModel(first.getMid());
    const auto *group = model.getElementGroupPtr(model.getElementGroupID(first.getType(),first.getEid()));
    this->bc = group->getBoundaryCondition(bcType);
    if (targets.size() > 1)
    {
        this->setToolTip(tr("Values are shown for the first eligible entity. Each edit changes only that property on eligible entities."));
    }
    this->populate();
}

void BCTree::onBcValueChanged(RVariableType variableType, double value)
{
    this->updateSelectedEntities([variableType,value](RBoundaryCondition &condition) {
        const uint position = condition.findComponentPosition(variableType);
        if (position == RConstants::eod)
        {
            return false;
        }
        auto &component = condition.getComponent(position);
        if (!component.getEnabled() || component.size() > 1
            || (!component.empty() && component.getValue(0) == value))
        {
            return false;
        }
        component.add(component.empty() ? 0.0 : component.getKey(0),value);
        return true;
    });
}

void BCTree::onButtonValueClicked(int id)
{
    const auto variableType = RVariableType(id);
    const uint position = this->bc.findComponentPosition(variableType);
    if (position == RConstants::eod || !this->bc.getComponent(position).getEnabled())
    {
        return;
    }

    const Session &session = *Application::instance()->getSession();
    const auto type = this->bc.getType();
    const auto targets = conditionTargets(session,type);
    QMap<uint, QPair<QString, quint64>> stamps;
    for (const auto &target : targets)
        stamps.insert(target.getMid(), session.modelCommandStamp(target.getMid()));
    RConditionComponent edited(this->bc.getComponent(position));
    ComponentEditDialog dialog(edited,Application::instance()->getMainWindow());
    RConditionComponent initialValues(edited);
    if (const auto *table = dialog.findChild<ComponentEditTable *>())
    {
        // Compare against what the dialog displayed, since its formatting can
        // round a value even when the user accepts the table without editing it.
        initialValues.clear();
        for (int i=0;i<table->rowCount();i++)
        {
            initialValues.add(table->getKey(i),table->getValue(i));
        }
    }
    if (dialog.exec() != QDialog::Accepted || this->bc.getType() != type
        || targets != conditionTargets(session,type) || sameValues(initialValues,edited))
    {
        return;
    }
    for (auto stamp = stamps.cbegin(); stamp != stamps.cend(); ++stamp)
        if (session.modelCommandStamp(stamp.key()) != stamp.value())
            return;

    if (this->updateSelectedEntities([variableType,&edited](RBoundaryCondition &condition) {
        const uint targetPosition = condition.findComponentPosition(variableType);
        if (targetPosition == RConstants::eod)
        {
            return false;
        }
        auto &component = condition.getComponent(targetPosition);
        if (!component.getEnabled() || sameValues(component,edited))
        {
            return false;
        }
        component.clear();
        for (uint i=0;i<edited.size();i++)
        {
            component.add(edited.getKey(i),edited.getValue(i));
        }
        return true;
    }))
    {
        this->schedulePopulate();
    }
}

void BCTree::onDirectionChanged(const RR3Vector &direction)
{
    if (this->updateSelectedEntities([&direction](RBoundaryCondition &condition) {
        const auto &current = condition.getLocalDirection();
        if (!condition.getHasLocalDirection()
            || (current[0] == direction[0] && current[1] == direction[1] && current[2] == direction[2]))
        {
            return false;
        }
        condition.setLocalDirection(direction);
        return true;
    }))
    {
        this->drawLocalRotationBegin();
    }
}
