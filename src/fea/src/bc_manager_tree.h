#ifndef BC_MANAGER_TREE_H
#define BC_MANAGER_TREE_H

#include <QTreeWidget>

#include <rml_boundary_condition.h>

#include "session_entity_id.h"

namespace BoundaryConditionSelection
{
bool isEligible(RBoundaryConditionType bcType, REntityGroupType entityType, RProblemTypeMask problemTypes);
}

class BCManagerTree : public QTreeWidget
{
    Q_OBJECT

    private:

        //! List of selected types.
        //! Used only for reselecting already selected items
        //! when model selection has changed.
        QList<RBoundaryConditionType> selectedTypes;
        //! If set to true populat function will return immediately.
        bool doNotPopulate;
        bool appliedOnly = false;

    public:

        //! Constructor.
        explicit BCManagerTree(QWidget *parent = nullptr);
        void setAppliedOnly(bool enabled);

    protected:

        //! Populate tree.
        void populate();

    signals:

        //! Boundary condition was selected.
        void bcSelected(RBoundaryConditionType type, bool applied);

    protected slots:

        //! Called on entity selection changed.
        void onModelSelectionChanged(uint);

        //! Called on problem mask changed.
        void onProblemChanged(uint);

        //! Called when data has been changed.
        void onItemChanged(QTreeWidgetItem *item, int column);

        //! Called when item selection has changed.
        void onItemSelectionChanged();

        //! Called when bcSelected signal is emitted.
        void onBcSelected();

};

#endif /* BC_MANAGER_TREE_H */
