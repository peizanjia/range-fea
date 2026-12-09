#include "results_variable_selector.h"
#include "application.h"
#include "color_scale.h"
#include "model_command_host.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <QSet>

#include <QLocale>
#include <QSignalBlocker>
#include <QScopedValueRollback>
#include <QTimer>

ResultsVariableSelector::ResultsVariableSelector(QWidget *parent) :
    VariableSelector(std::vector<RVariableType>(),parent)
{
    R_LOG_TRACE;
    auto *session = Application::instance()->getSession();
    connect(this, &ResultsVariableSelector::resultsVariableSelected, this,
            &ResultsVariableSelector::applyCurrentVariable);
    this->populate();

    connect(session, &Session::modelAdded, this, &ResultsVariableSelector::populate);
    connect(session, &Session::modelRemoved, this, &ResultsVariableSelector::populate);
    connect(session, &Session::resultsChanged, this, &ResultsVariableSelector::populate);
    connect(session, &Session::modelSelectionChanged, this, &ResultsVariableSelector::populate);
    connect(session->getModelCommandHost(), &ModelCommandHost::eventPublished, this, [this, session](const QJsonObject &event) {
        if (event.value("type") != QJsonValue("document.result_field_displayed")) return;
        const auto selected = session->getSelectedModelIDs();
        if (selected.size() != 1) return;
        const auto stamp = session->modelCommandStamp(selected.first());
        const auto field = RVariable::getTypeFromId(event.value("variableId").toString());
        if (event.value("documentId") != QJsonValue(stamp.first) || event.value("revision") != QJsonValue(QString::number(stamp.second))
            || field == R_VARIABLE_NONE || session->getModel(selected.first()).findVariable(field) == RConstants::eod) return;
        documentVariables.insert(stamp.first, field);
        const QScopedValueRollback<RefreshMode> guard(refreshMode, RefreshMode::PickedField);
        populate();
    });
    connect(session, &Session::runtimeDocumentRemoved, this, [this](const QString &documentId) {
        documentVariables.remove(documentId);
        displayedVariables.remove(documentId);
        displayPreferences.remove(documentId);
        automaticRanges.remove(documentId);
    });
    const auto remember = [this, session](int index) {
        const auto selected = session->getSelectedModelIDs();
        Q_UNUSED(index);
        if (selected.size() != 1) return;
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
    const QString documentId = selected.size() == 1 ? session->modelCommandStamp(selected.first()).first : QString{};
    if (selected.size() == 1 && session->getModel(selected.first()).getNVariables() && session->isVerifiedArtifactPublication(selected.first()))
    {
        // Publication verifies the decoded MODEL, including its stored rendering metadata,
        // after modelAdded and selection callbacks. Initialize contours after that boundary.
        const auto stamp = session->modelCommandStamp(selected.first());
        QTimer::singleShot(0, this, [this, session, stamp] {
            const auto current = session->getSelectedModelIDs();
            if (current.size() == 1 && session->modelCommandStamp(current.first()) == stamp
                && !session->isVerifiedArtifactPublication(current.first()) && !displayedVariables.contains(stamp.first))
                populate();
        });
        return;
    }
    RVariableType preferred = selected.size() == 1
        ? documentVariables.value(documentId, R_VARIABLE_NONE) : getCurrentVariableType();
    // Keep an existing manual contour choice when opening a result document.
    if (selected.size() == 1 && !documentVariables.contains(documentId))
    {
        const auto &model = session->getModel(selected.first());
        for (uint g = 0; g < model.getNEntityGroups() && preferred == R_VARIABLE_NONE; ++g)
            for (const auto &entry : model.getEntityGroupPtr(g)->getData().getVariableData())
                if ((entry.second & R_ENTITY_GROUP_VARIABLE_DISPLAY_SCALAR)
                    && model.findVariable(entry.first) != RConstants::eod)
                { preferred = entry.first; break; }
        if (preferred == R_VARIABLE_NONE && model.findVariable(R_VARIABLE_DISPLACEMENT) != RConstants::eod)
            preferred = R_VARIABLE_DISPLACEMENT;
        if (preferred == R_VARIABLE_NONE && model.getNVariables()) preferred = model.getVariable(0).getType();
    }

    {
        const QSignalBlocker blocker(this);
        clear();
        addItem(tr("None"), QVariant(R_VARIABLE_NONE));
        QSet<int> added;
        for (const uint modelId : selected)
        {
            const Model &model = session->getModel(modelId);
            for (uint index = 0; index < model.getNVariables(); ++index)
            {
                const auto &variable = model.getVariable(index);
                if (added.contains(int(variable.getType()))) continue;
                added.insert(int(variable.getType()));
                QString sizeType = tr("Unknown");
                if (variable.getNVectors() == 1) sizeType = tr("Scalar");
                if (variable.getNVectors() > 1) sizeType = tr("Vector [%1]").arg(QLocale().toString(variable.getNVectors()));
                addItem(variable.getName() + " - " + sizeType, QVariant(variable.getType()));
            }
        }
        if (!setCurrentVariableType(preferred))
            setCurrentIndex(count() > 1 ? 1 : 0);
    }
    // The selected entities and computed range can change even if the variable stays the same.
    const QScopedValueRollback<RefreshMode> guard(refreshMode, refreshMode == RefreshMode::PickedField
                                                  ? RefreshMode::PickedField : RefreshMode::Automatic);
    emit resultsVariableSelected(getCurrentVariableType());
}

void ResultsVariableSelector::applyCurrentVariable()
{
    auto *session = Application::instance()->getSession();
    const auto selected = session->getSelectedModelIDs();
    const bool refreshing = refreshMode != RefreshMode::Manual;
    const bool displayingPickedField = refreshMode == RefreshMode::PickedField;
    // A refresh of a multi-document inspector must retain each document's own
    // rendering setup. An explicit field choice can still apply to all of them.
    if (refreshing && selected.size() != 1) return;
    const auto type = getCurrentVariableType();
    for (uint modelId : selected)
    {
        auto &model = session->getModel(modelId);
        const QString documentId = session->modelCommandStamp(modelId).first;
        const bool initialized = displayedVariables.contains(documentId);
        const auto previous = displayedVariables.value(documentId, R_VARIABLE_NONE);
        const uint position = model.findVariable(type);
        if (type != R_VARIABLE_NONE && position == RConstants::eod) continue;
        if (type == R_VARIABLE_NONE && !initialized && refreshing) continue;
        const bool changedField = !initialized || previous != type || displayingPickedField;
        bool changed = false;
        if (changedField)
        {
            if (previous != R_VARIABLE_NONE && model.findVariable(previous) != RConstants::eod)
            {
                DisplayPreference preference;
                preference.scalar = false;
                for (uint g = 0; g < model.getNEntityGroups(); ++g)
                    for (const auto &entry : model.getEntityGroupPtr(g)->getData().getVariableData())
                        if (entry.first == previous && (entry.second & R_ENTITY_GROUP_VARIABLE_DISPLAY_SCALAR))
                            preference.scalar = true;
                preference.legend = model.getVariable(model.findVariable(previous)).getVariableData().getDisplayValueRange();
                displayPreferences[documentId].insert(int(previous), preference);
            }
            bool manualMapping = false;
            if (!initialized)
                for (uint g = 0; g < model.getNEntityGroups(); ++g)
                    for (const auto &entry : model.getEntityGroupPtr(g)->getData().getVariableData())
                        manualMapping |= (entry.second & R_ENTITY_GROUP_VARIABLE_DISPLAY_SCALAR)
                            && model.findVariable(entry.first) != RConstants::eod;
            const auto preference = displayPreferences.value(documentId).value(int(type));
            for (uint g = 0; g < model.getNEntityGroups(); ++g)
            {
                auto *group = model.getEntityGroupPtr(g);
                // Preserve imported manual mappings; generated cuts/vector
                // fields also retain their own independent variable choices.
                if (displayingPickedField || manualMapping || (type != R_VARIABLE_NONE && g >= model.getNElementGroups())) continue;
                auto &data = group->getData();
                const auto before = data.getVariableData();
                data.clearVariableDisplayType(R_ENTITY_GROUP_VARIABLE_DISPLAY_SCALAR);
                if (type != R_VARIABLE_NONE && preference.scalar)
                    data.getVariableData()[type] |= R_ENTITY_GROUP_VARIABLE_DISPLAY_SCALAR;
                changed |= before != data.getVariableData();
            }
            for (uint v = 0; v < model.getNVariables(); ++v)
            {
                auto &variable = model.getVariable(v);
                auto &data = variable.getVariableData();
                const bool show = variable.getType() == type && preference.legend;
                if (displayingPickedField || !manualMapping || variable.getType() == type)
                    if (data.getDisplayValueRange() != show)
                    { data.setDisplayValueRange(show); changed = true; }
            }
            displayedVariables.insert(documentId, type);
        }
        if (type != R_VARIABLE_NONE)
        {
            auto &variable = model.getVariable(position);
            auto &data = variable.getVariableData();
            double lower = std::numeric_limits<double>::infinity();
            double upper = -std::numeric_limits<double>::infinity();
            for (uint i = 0; i < variable.getNValues(); ++i)
            {
                const double value = variable.getValue(i); // Scalar value or vector magnitude, matching the renderer.
                if (std::isfinite(value)) { lower = std::min(lower, value); upper = std::max(upper, value); }
            }
            const QPair<double, double> current{data.getMinDisplayValue(), data.getMaxDisplayValue()};
            const auto ranges = automaticRanges.value(documentId);
            const bool automatic = ranges.contains(int(type)) && ranges.value(int(type)) == current;
            const bool pristine = changedField && !displayPreferences.value(documentId).contains(int(type))
                && current.first == 0.0 && current.second == 0.0;
            if (std::isfinite(lower) && std::isfinite(upper) && (automatic || pristine
                || !std::isfinite(current.first) || !std::isfinite(current.second)))
            {
                if (current != qMakePair(lower, upper))
                { data.setMinMaxDisplayValue(lower, upper); changed = true; }
                automaticRanges[documentId].insert(int(type), qMakePair(lower, upper));
            }
            if (changedField && !displayPreferences.value(documentId).contains(int(type))
                && data.getValueRangeName().isEmpty())
            { data.setValueRangeName(ColorScale::getDefaultColorScale()); changed = true; }
        }
        if (changed)
        {
            // Invalidate the actual entity display lists, while leaving the
            // accepted source and numerical result values unchanged.
            for (uint g = 0; g < model.getNEntityGroups(); ++g)
                session->setDisplayPropertiesChanged(modelId, model.getEntityGroupType(g), model.getEntityGroupPosition(g));
        }
    }
}
