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
        void applyCurrentVariable();
        struct DisplayPreference { bool scalar = true; bool legend = true; };
        QHash<QString, RVariableType> documentVariables;
        QHash<QString, RVariableType> displayedVariables;
        QHash<QString, QHash<int, DisplayPreference>> displayPreferences;
        QHash<QString, QHash<int, QPair<double, double>>> automaticRanges;
        bool refreshing = false;
};

#endif // RESULTS_VARIABLE_SELECTOR_H
