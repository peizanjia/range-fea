#ifndef RESULTS_VARIABLE_SELECTOR_H
#define RESULTS_VARIABLE_SELECTOR_H

#include <QHash>

#include "variable_selector.h"

class ResultsVariableSelector : public VariableSelector
{

    Q_OBJECT

    public:

        //! Constructor.
        explicit ResultsVariableSelector(QWidget *parent = nullptr);

    private:

        void populate();
        QHash<QString, RVariableType> documentVariables;
};

#endif // RESULTS_VARIABLE_SELECTOR_H
