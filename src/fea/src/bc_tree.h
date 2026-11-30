#ifndef BC_TREE_H
#define BC_TREE_H

#include <functional>

#include <QTreeWidget>

#include <rbl_local_direction.h>

#include <rml_boundary_condition.h>

class BCTree : public QTreeWidget
{
    Q_OBJECT

    protected:

        //! Boundary condition.
        RBoundaryCondition bc;

        //! Indicates that a delayed repopulation is already pending.
        bool populatePending;
        bool annotationsEnabled = true;

    public:

        //! Constructor.
        explicit BCTree(QWidget *parent = nullptr);

        RBoundaryConditionType annotationCondition() const;

    protected:

        void showEvent(QShowEvent *event) override;
        void hideEvent(QHideEvent *event) override;

        //! Populate model.
        void populate();

        //! Request a repopulation once the current event has been processed.
        //! The tree must never be rebuilt directly from one of its own item
        //! signals - Qt keeps using the emitting item after the slot returns.
        void schedulePopulate();

        //! Apply a property edit to each eligible entity's existing condition.
        bool updateSelectedEntities(const std::function<bool(RBoundaryCondition &)> &edit);

        //! Begin to draw rotation.
        void drawLocalRotationBegin();

        //! End to draw rotation.
        void drawLocalRotationEnd();

        //! Calculate position of selected entity.
        QList<RLocalDirection> findSelectedEntityLocalDirections(uint modelID) const;

    signals:
        void scopeChanged(const QString &scope);
        void annotationsChanged(RBoundaryConditionType type);
        void localDirectionsChanged(uint modelID, const QList<RLocalDirection> &directions);

    public slots:

        void setAnnotationsEnabled(bool enabled);

        //! Boundary condition was selected.
        void onBcSelected(RBoundaryConditionType bcType, bool applied);

    protected slots:

        //! Boundary condition value has changed.
        void onBcValueChanged(RVariableType variableType, double value);

        //! Edit values button was clicked.
        void onButtonValueClicked(int id);

        //! Direction changed.
        void onDirectionChanged(const RR3Vector &direction);

        //! Component check state has changed - switches an optional component
        //! of the boundary condition on or off.
        void onItemChanged(QTreeWidgetItem *item, int column);

};

#endif /* BC_TREE_H */
