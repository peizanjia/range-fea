#include "results_variable_selector.h"
#include "application.h"

#include <QLocale>
#include <QSignalBlocker>

ResultsVariableSelector::ResultsVariableSelector(QWidget *parent) :
    VariableSelector(std::vector<RVariableType>(),parent)
{
    R_LOG_TRACE;
    auto *session = Application::instance()->getSession();
    this->populate();

    connect(session, &Session::modelAdded, this, &ResultsVariableSelector::populate);
    connect(session, &Session::modelRemoved, this, &ResultsVariableSelector::populate);
    connect(session, &Session::resultsChanged, this, &ResultsVariableSelector::populate);
    connect(session, &Session::modelSelectionChanged, this, &ResultsVariableSelector::populate);
    connect(session, &Session::runtimeDocumentRemoved, this, [this](const QString &documentId) {
        documentVariables.remove(documentId);
    });
    const auto remember = [this, session](int index) {
        const auto selected = session->getSelectedModelIDs();
        if (index < 0 || selected.size() != 1) return;
        const auto documentId = session->modelCommandStamp(selected.first()).first;
        if (!documentId.isEmpty()) documentVariables.insert(documentId, getCurrentVariableType());
    };
    connect(this, &QComboBox::currentIndexChanged, this, remember);
    connect(this, &QComboBox::activated, this, remember);
}

void ResultsVariableSelector::populate()
{
    R_LOG_TRACE;
    auto *session = Application::instance()->getSession();
    const QList<uint> selected = session->getSelectedModelIDs();
    const RVariableType preferred = selected.size() == 1
        ? documentVariables.value(session->modelCommandStamp(selected.first()).first, R_VARIABLE_NONE)
        : getCurrentVariableType();

    {
        const QSignalBlocker blocker(this);
        clear();
        for (const uint modelId : selected)
        {
            const Model &model = session->getModel(modelId);
            for (uint index = 0; index < model.getNVariables(); ++index)
            {
                const auto &variable = model.getVariable(index);
                QString sizeType = tr("Unknown");
                if (variable.getNVectors() == 1) sizeType = tr("Scalar");
                if (variable.getNVectors() > 1) sizeType = tr("Vector [%1]").arg(QLocale().toString(variable.getNVectors()));
                addItem(variable.getName() + " - " + sizeType, QVariant(variable.getType()));
            }
        }
        setCurrentVariableType(preferred);
    }
    // The selected entities and computed range can change even if the variable stays the same.
    emit resultsVariableSelected(getCurrentVariableType());
}
