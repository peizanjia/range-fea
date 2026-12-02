#include <QtTest>

#include <QJsonDocument>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QSet>
#include <QTemporaryDir>
#include <QUuid>
#include <cmath>
#include <utility>

#include <rai_agent.h>
#include <rml_model.h>

#include "agent_task_runner.h"
#include "application.h"
#include "model_command_host.h"
#include "model_io.h"
#include "session.h"
#include "solver_manager.h"
#include "workflow_process.h"

namespace
{
Model modalFixture()
{
    Model model;
    model.setName(QStringLiteral("Read-only Runner fixture"));
    model.setNNodes(2);
    model.setNode(0, RNode(0.0, 0.0, 0.0));
    model.setNode(1, RNode(1.0, 0.0, 0.0));
    model.setNElements(1);
    RElement element(R_ELEMENT_TRUSS1);
    element.setNodeId(0, 0);
    element.setNodeId(1, 1);
    model.setElement(0, element);
    model.setProblemTaskTree(RProblemTaskItem(R_PROBLEM_STRESS_MODAL));
    auto &modal = model.getProblemSetup().getModalSetup();
    modal.setMethod(R_MODAL_MULTIPLE_MODES);
    modal.setNIterations(12);
    modal.setNModesToExtract(2);
    return model;
}

Model thermalProbeFixture(double deltaTemperature)
{
    Model model;
    model.setName(QStringLiteral("Read-only thermal probe"));
    model.setProblemTaskTree(RProblemTaskItem(R_PROBLEM_STRESS));
    model.setNNodes(5);
    model.setNode(0, RNode(0.0, 0.0, 0.0));
    model.setNode(1, RNode(2.0, 0.0, 0.0));
    model.setNode(2, RNode(2.0, 0.1, 0.0));
    model.setNode(3, RNode(0.0, 0.1, 0.0));
    model.setNode(4, RNode(3.0, 0.05, 0.0));
    model.setNodePhysicalId(1, 23);
    model.setNodePhysicalId(4, 37);
    RElement surfaceElement(R_ELEMENT_QUAD1);
    for (uint node = 0; node < 4; ++node) surfaceElement.setNodeId(node, node);
    model.addElement(surfaceElement, true, 0);
    model.setElementPhysicalId(0, 11);

    RMaterial material(RMaterial::Solid);
    for (const auto &[type, value] : {std::pair{RMaterialProperty::ModulusOfElasiticity, 2.0e11},
         std::pair{RMaterialProperty::PoissonRatio, 0.25}, std::pair{RMaterialProperty::Density, 8000.0},
         std::pair{RMaterialProperty::ThermalExpansionCoefficient, 1.2e-5}})
    {
        RMaterialProperty property(type);
        property.add(293.15, value);
        material.add(property);
    }
    auto &surface = model.getSurface(0);
    surface.setThickness(0.02);
    surface.setMaterial(material);
    surface.setStructuralFormulation(RElementFormulation::PlaneStrain);
    REnvironmentCondition temperature(R_ENVIRONMENT_CONDITION_TEMPERATURE);
    temperature.getComponent(temperature.findComponentPosition(R_VARIABLE_TEMPERATURE))
        .add(0.0, 293.15 - deltaTemperature);
    surface.addEnvironmentCondition(temperature);
    RBoundaryCondition transverse(R_BOUNDARY_CONDITION_DISPLACEMENT);
    transverse.getComponent(transverse.findComponentPosition(R_VARIABLE_DISPLACEMENT_X)).setEnabled(false);
    for (const auto axis : {R_VARIABLE_DISPLACEMENT_Y, R_VARIABLE_DISPLACEMENT_Z})
        transverse.getComponent(transverse.findComponentPosition(axis)).add(0.0, 0.0);
    surface.addBoundaryCondition(transverse);

    for (const uint node : {0u, 3u})
    {
        RElement support(R_ELEMENT_POINT);
        support.setNodeId(0, node);
        model.addElement(support, true, 0);
    }
    model.getPoint(0).setMaterial(material);
    RBoundaryCondition fixed(R_BOUNDARY_CONDITION_DISPLACEMENT);
    for (const auto axis : {R_VARIABLE_DISPLACEMENT_X, R_VARIABLE_DISPLACEMENT_Y, R_VARIABLE_DISPLACEMENT_Z})
        fixed.getComponent(fixed.findComponentPosition(axis)).add(0.0, 0.0);
    model.getPoint(0).addBoundaryCondition(fixed);
    model.getTimeSolver().setEnabled(false);
    model.getProblemSetup().getStructuralDynamicsSetup().setEnabled(false);
    model.getMatrixSolverConf(RMatrixSolverConf::CG).setSolverCvgValue(1.0e-14);
    return model;
}

QJsonObject hostRequest(const QString &operation, const QJsonObject &parameters = {})
{
    return {{QStringLiteral("apiVersion"), QStringLiteral("range.host/v1")},
            {QStringLiteral("requestId"), QUuid::createUuid().toString(QUuid::WithoutBraces)},
            {QStringLiteral("operation"), operation}, {QStringLiteral("parameters"), parameters}};
}

QJsonObject providerCall(const QString &id, const QString &name, const QJsonObject &arguments)
{
    return {{QStringLiteral("id"), id}, {QStringLiteral("type"), QStringLiteral("function")},
        {QStringLiteral("function"), QJsonObject{{QStringLiteral("name"), name},
            {QStringLiteral("arguments"), QString::fromUtf8(QJsonDocument(arguments).toJson(QJsonDocument::Compact))}}}};
}

QJsonObject providerTurn(const QString &text, const QJsonArray &calls = {})
{
    QJsonObject message{{QStringLiteral("role"), QStringLiteral("assistant")},
        {QStringLiteral("content"), text}};
    if (!calls.isEmpty()) message.insert(QStringLiteral("tool_calls"), calls);
    const QJsonObject response{{QStringLiteral("choices"), QJsonArray{QJsonObject{
        {QStringLiteral("message"), message},
        {QStringLiteral("finish_reason"), calls.isEmpty() ? QStringLiteral("stop") : QStringLiteral("tool_calls")}}}},
        {QStringLiteral("usage"), QJsonObject{{QStringLiteral("prompt_tokens"), 4},
            {QStringLiteral("completion_tokens"), 3}, {QStringLiteral("total_tokens"), 7}}}};
    QJsonObject turn;
    QString error;
    if (!RAgent::parseToolResponse(QJsonDocument(response).toJson(QJsonDocument::Compact), &turn, &error))
        qFatal("Read-only provider fixture was rejected: %s", qPrintable(error));
    return turn;
}

QString toolResult(const QJsonArray &messages, const QString &callId)
{
    for (const QJsonValue &value : messages)
    {
        const QJsonObject message = value.toObject();
        if (message.value(QStringLiteral("role")) == QJsonValue(QStringLiteral("tool"))
            && message.value(QStringLiteral("tool_call_id")) == QJsonValue(callId))
            return message.value(QStringLiteral("content")).toString();
    }
    return {};
}

QJsonObject forgedOperationToolTurn(const QString &id, const QString &operation, const QJsonObject &arguments)
{
    // Bypass the provider parser deliberately, exercising the Runner's second fence.
    QJsonObject turn = providerTurn(QString(), QJsonArray{providerCall(id, QStringLiteral("context_query"), {})});
    turn.insert(QStringLiteral("toolCalls"), QJsonArray{QJsonObject{{QStringLiteral("id"), id},
        {QStringLiteral("name"), operation}, {QStringLiteral("arguments"), arguments}}});
    auto assistant = turn.value(QStringLiteral("assistantMessage")).toObject();
    assistant.insert(QStringLiteral("tool_calls"), QJsonArray{providerCall(id, operation, arguments)});
    turn.insert(QStringLiteral("assistantMessage"), assistant);
    return turn;
}

QJsonObject selectedDocument(ModelCommandHost *host)
{
    const QJsonObject response = host->handle(hostRequest(QStringLiteral("context.query")));
    const QJsonArray documents = response.value(QStringLiteral("result")).toObject()
        .value(QStringLiteral("documents")).toArray();
    return documents.isEmpty() ? QJsonObject{} : documents.first().toObject();
}

QJsonObject modalDocumentProposal(const QString &documentId, quint64 revision)
{
    return {{QStringLiteral("documentId"), documentId},
        {QStringLiteral("documentRevision"), double(revision)},
        {QStringLiteral("command"), QStringLiteral("analysis.modal.configure")},
        {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("method"), QStringLiteral("multiple")},
            {QStringLiteral("iterations"), 23}, {QStringLiteral("modes"), 2},
            {QStringLiteral("tolerance"), 1e-6}, {QStringLiteral("unit"), QStringLiteral("1")}}}};
}

QSet<QString> functionNames(const QJsonArray &definitions)
{
    QSet<QString> names;
    for (const QJsonValue &value : definitions)
        names.insert(value.toObject().value(QStringLiteral("function")).toObject()
            .value(QStringLiteral("name")).toString());
    return names;
}
}

class TestAgentReadOnlyRunner : public QObject
{
    Q_OBJECT
private slots:
    void readOnlyToolsetAndRunnerFenceMaliciousProviderCalls()
    {
        auto *session = Application::instance()->getSession();
        auto *host = session->getModelCommandHost();
        session->addModel(modalFixture());
        const uint modelId = session->getNModels() - 1;
        session->setModelSelected(modelId, true);
        const QJsonObject document = selectedDocument(host);
        QVERIFY(!document.value(QStringLiteral("documentId")).toString().isEmpty());
        const quint64 revision = quint64(document.value(QStringLiteral("documentRevision")).toDouble());
        const QJsonObject before = host->query(modelId);

        WorkflowProcess workflow;
        AgentTaskRunner runner(host, &workflow, nullptr, AgentTaskRunner::AccessPolicy::ReadOnly);
        QSignalSpy requested(&runner, &AgentTaskRunner::turnRequested);
        QSignalSpy proposals(&runner, &AgentTaskRunner::proposalReady);
        QSignalSpy actions(&runner, &AgentTaskRunner::actionCompleted);
        QSignalSpy workflowReplies(&workflow, &WorkflowProcess::replyReceived);
        QSignalSpy finished(&runner, &AgentTaskRunner::finished);
        runner.startTask(QStringLiteral("Inspect this model."), true);
        QCOMPARE(requested.size(), 1);
        const QSet<QString> names = functionNames(requested.first().at(2).toJsonArray());
        for (const QString &forbidden : {QStringLiteral("document_propose"), QStringLiteral("workflow_propose"),
             QStringLiteral("extension_propose"), QStringLiteral("native_result_open"),
             QStringLiteral("native_result_display"), QStringLiteral("task_plan_propose"), QStringLiteral("task_plan_query"),
             QStringLiteral("experiment_query"), QStringLiteral("experiment_wait"), QStringLiteral("experiment_cancel")})
            QVERIFY(!names.contains(forbidden));
        QVERIFY(names.contains(QStringLiteral("trusted_problem_inspect")));
        QVERIFY(names.contains(QStringLiteral("trusted_problem_diagnose")));
        QVERIFY(names.contains(QStringLiteral("ask_user")));

        const QString hash(64, QLatin1Char('a'));
        const QJsonArray maliciousCalls{
            providerCall(QStringLiteral("try-persist-task-plan"), QStringLiteral("task_plan_propose"),
                {{QStringLiteral("plan"), QJsonObject{{QStringLiteral("schema"), QStringLiteral("range.task-plan/v1")},
                    {QStringLiteral("title"), QStringLiteral("Unauthorized plan")}, {QStringLiteral("nodes"), QJsonArray{}}}}}),
            providerCall(QStringLiteral("try-unpinned-task-plan"), QStringLiteral("task_plan_query"), {}),
            providerCall(QStringLiteral("try-document-write"), QStringLiteral("document_propose"),
                {{QStringLiteral("documentId"), document.value(QStringLiteral("documentId"))},
                 {QStringLiteral("documentRevision"), double(revision)},
                 {QStringLiteral("command"), QStringLiteral("analysis.modal.configure")},
                 {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("method"), QStringLiteral("multiple")},
                    {QStringLiteral("iterations"), 20}, {QStringLiteral("modes"), 2},
                    {QStringLiteral("tolerance"), 1e-6}, {QStringLiteral("unit"), QStringLiteral("1")}}}}),
            providerCall(QStringLiteral("try-workflow-write"), QStringLiteral("workflow_propose"),
                {{QStringLiteral("command"), QStringLiteral("workflow.configure")},
                 {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("dt"), 0.001},
                    {QStringLiteral("steps"), 5}, {QStringLiteral("targetDamping"), 0.05}}}}),
            providerCall(QStringLiteral("try-extension-code"), QStringLiteral("extension_propose"),
                {{QStringLiteral("command"), QStringLiteral("extension.run")},
                 {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("extensionId"), QStringLiteral("test.extension")},
                    {QStringLiteral("bundleHash"), hash}, {QStringLiteral("provenance"),
                        QJsonObject{{QStringLiteral("jobId"), QStringLiteral("registered-job")},
                            {QStringLiteral("signal"), QStringLiteral("reference.active.energyJ")}}}}}}),
            providerCall(QStringLiteral("try-native-display"), QStringLiteral("native_result_display"),
                {{QStringLiteral("jobId"), QStringLiteral("unrelated-job")},
                 {QStringLiteral("artifactId"), QStringLiteral("artifact")},
                 {QStringLiteral("channelId"), QStringLiteral("channel")}}),
            providerCall(QStringLiteral("try-native-open"), QStringLiteral("native_result_open"),
                {{QStringLiteral("jobId"), QStringLiteral("unrelated-job")},
                 {QStringLiteral("expectedSHA"), hash}})};
        runner.receiveTurn(requested.first().at(0).toString(), providerTurn(QString(), maliciousCalls));
        QTRY_COMPARE(requested.size(), 2);
        for (const QString &callId : {QStringLiteral("try-document-write"), QStringLiteral("try-workflow-write"),
             QStringLiteral("try-persist-task-plan"), QStringLiteral("try-unpinned-task-plan"),
             QStringLiteral("try-extension-code"), QStringLiteral("try-native-display"), QStringLiteral("try-native-open")})
            QVERIFY(toolResult(requested.last().at(1).toJsonArray(), callId).contains(QStringLiteral("READ_ONLY_TOOL_DENIED")));
        QCOMPARE(proposals.size(), 0);
        QCOMPARE(actions.size(), 0);
        QCOMPARE(host->query(modelId), before);
        QCOMPARE(workflowReplies.size(), 0);

        const QJsonArray experimentCalls{
            providerCall(QStringLiteral("try-experiment-query"), QStringLiteral("experiment_query"),
                {{QStringLiteral("experimentId"), QStringLiteral("foreign-experiment")}}),
            providerCall(QStringLiteral("try-experiment-wait"), QStringLiteral("experiment_wait"),
                {{QStringLiteral("experimentId"), QStringLiteral("foreign-experiment")}}),
            providerCall(QStringLiteral("try-experiment-cancel"), QStringLiteral("experiment_cancel"),
                {{QStringLiteral("experimentId"), QStringLiteral("foreign-experiment")}})};
        runner.receiveTurn(requested.last().at(0).toString(), providerTurn(QString(), experimentCalls));
        QTRY_COMPARE(requested.size(), 3);
        for (const QString &callId : {QStringLiteral("try-experiment-query"), QStringLiteral("try-experiment-wait"),
             QStringLiteral("try-experiment-cancel")})
            QVERIFY(toolResult(requested.last().at(1).toJsonArray(), callId).contains(QStringLiteral("READ_ONLY_TOOL_DENIED")));

        runner.receiveTurn(requested.last().at(0).toString(), forgedOperationToolTurn(
            QStringLiteral("try-host-approval"), QStringLiteral("host.approve"),
                {{QStringLiteral("previewId"), QStringLiteral("forged-preview")}}));
        QCOMPARE(finished.size(), 1);
        QCOMPARE(finished.last().at(0).toString(), QStringLiteral("failed"));
        runner.startTask(QStringLiteral("Try a trusted source registration."));
        QCOMPARE(requested.size(), 4);
        runner.receiveTurn(requested.last().at(0).toString(), forgedOperationToolTurn(
            QStringLiteral("try-source-register"), QStringLiteral("model.source.register"),
                {{QStringLiteral("sourceId"), QStringLiteral("forged-source")}}));
        QCOMPARE(finished.size(), 2);
        QCOMPARE(finished.last().at(0).toString(), QStringLiteral("failed"));
        QCOMPARE(host->query(modelId), before);
        QCOMPARE(proposals.size(), 0);
        session->clear();
    }

    void readOnlyPreciseNativeProbesStayWithTheInitiallyPinnedJob()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        auto *session = Application::instance()->getSession();
        auto *host = session->getModelCommandHost();
        auto &manager = SolverManager::getInstance();
        QTRY_VERIFY_WITH_TIMEOUT(manager.getNRunning() == 0 && manager.getNWaiting() == 0, 15000);
        QStringList documentIds, jobs, artifacts;
        const auto cleanup = qScopeGuard([&] {
            for (const auto &documentId : documentIds)
            {
                const uint modelId = session->findModelByCommandIdentity(documentId);
                if (modelId != RConstants::eod) session->removeModel(modelId);
            }
        });
        for (int index = 0; index < 2; ++index)
        {
            Model model = thermalProbeFixture(index == 0 ? 50.0 : -50.0);
            ModelIO::save(model, directory.filePath(QStringLiteral("thermal-%1.rbm").arg(index)), false);
            session->addModel(model);
            const auto stamp = session->modelCommandStamp(session->getNModels() - 1);
            documentIds.append(stamp.first);
            const auto preview = host->handle(hostRequest(QStringLiteral("command.preview"),
                {{"target", QJsonObject{{"documentId", stamp.first}, {"sessionEpoch", host->sessionEpoch()}}},
                 {"expectedDocumentRevision", double(stamp.second)}, {"command", "analysis.run"}, {"commandVersion", 1},
                 {"arguments", QJsonObject{{"warningsAccepted", true}}}}));
            QVERIFY2(preview.value("status") == QJsonValue("preview"), qPrintable(QJsonDocument(preview).toJson()));
            const QString previewId = preview.value("result").toObject().value("previewId").toString();
            QVERIFY(host->approvePreview(previewId));
            const auto submitted = host->handle(hostRequest(QStringLiteral("command.execute"),
                {{"previewId", previewId}, {"idempotencyKey", QUuid::createUuid().toString(QUuid::WithoutBraces)}}));
            QVERIFY2(submitted.value("status") == QJsonValue("accepted"), qPrintable(QJsonDocument(submitted).toJson()));
            const QString jobId = submitted.value("result").toObject().value("jobId").toString();
            QVERIFY(!jobId.isEmpty());
            QTRY_COMPARE_WITH_TIMEOUT(manager.jobQuery(jobId).value("state").toString(), QStringLiteral("succeeded"), 20000);
            QTRY_VERIFY_WITH_TIMEOUT(manager.getNRunning() == 0 && manager.getNWaiting() == 0, 15000);
            const auto job = manager.jobQuery(jobId);
            QVERIFY(job.value("resultArtifactVerified").toBool());
            QVERIFY(!job.value("resultArtifactId").toString().isEmpty());
            jobs.append(jobId);
            artifacts.append(job.value("resultArtifactId").toString());
        }
        QVERIFY(jobs[0] != jobs[1]);
        QVERIFY(artifacts[0] != artifacts[1]);
        const uint pinnedModel = session->findModelByCommandIdentity(documentIds[0]);
        const uint foreignModel = session->findModelByCommandIdentity(documentIds[1]);
        for (const uint selected : session->getSelectedModelIDs()) session->setModelSelected(selected, false);
        session->setModelSelected(pinnedModel, true);
        const auto pinnedStamp = session->modelCommandStamp(pinnedModel);

        WorkflowProcess workflow;
        AgentTaskRunner runner(host, &workflow, nullptr, AgentTaskRunner::AccessPolicy::ReadOnly);
        QSignalSpy requested(&runner, &AgentTaskRunner::turnRequested);
        QSignalSpy finished(&runner, &AgentTaskRunner::finished);
        runner.startTask(QStringLiteral("Read the result of the selected thermal specimen."));
        QCOMPARE(requested.size(), 1);
        QVERIFY(functionNames(requested.first().at(2).toJsonArray()).contains(QStringLiteral("native_result_query")));

        session->setModelSelected(pinnedModel, false);
        session->setModelSelected(foreignModel, true);
        const auto selectedBefore = session->getSelectedModelIDs();
        QCOMPARE(selectedBefore, QList<uint>{foreignModel});
        const auto documentsBefore = session->getNModels();
        const auto probeArgs = [&](const QString &kind, int jobIndex) {
            QJsonObject arguments{{"operation", kind}, {"jobId", jobs[jobIndex]}, {"artifactId", artifacts[jobIndex]}, {"recordNo", 0}};
            if (kind == QStringLiteral("nodal")) arguments.insert("nodePhysicalId", 23);
            else
            {
                arguments.insert("elementPhysicalId", 11);
                arguments.insert("variableId", "var-stress_z");
            }
            return arguments;
        };
        auto isolatedArgs = probeArgs("nodal", 0);
        isolatedArgs.insert("nodePhysicalId", 37);
        runner.receiveTurn(requested.last().at(0).toString(), providerTurn(QString(), QJsonArray{
            providerCall("own-node", "native_result_query", probeArgs("nodal", 0)),
            providerCall("own-element", "native_result_query", probeArgs("element", 0)),
            providerCall("foreign-node", "native_result_query", probeArgs("nodal", 1)),
            providerCall("foreign-element", "native_result_query", probeArgs("element", 1)),
            providerCall("own-isolated-node", "native_result_query", isolatedArgs)}));
        QTRY_COMPARE(requested.size(), 2);
        const auto response = [&](const QString &id) {
            return QJsonDocument::fromJson(toolResult(requested.last().at(1).toJsonArray(), id).toUtf8()).object();
        };
        for (const auto &id : {QStringLiteral("own-node"), QStringLiteral("own-element")})
        {
            const auto read = response(id);
            QVERIFY2(read.value("status") == QJsonValue("ok"), qPrintable(QJsonDocument(read).toJson()));
            QCOMPARE(read.value("accessPolicy"), QJsonValue("read-only"));
            QCOMPARE(read.value("result").toObject().value("jobId"), QJsonValue(jobs[0]));
            QCOMPARE(read.value("result").toObject().value("artifactId"), QJsonValue(artifacts[0]));
            QCOMPARE(read.value("result").toObject().value("probe").toObject().value("recordNo"), QJsonValue(0));
        }
        for (const auto &id : {QStringLiteral("foreign-node"), QStringLiteral("foreign-element")})
        {
            QCOMPARE(response(id).value("code"), QJsonValue("READ_ONLY_JOB_DENIED"));
            QVERIFY(!response(id).contains("result"));
        }
        const auto nodal = response("own-node").value("result").toObject().value("probe").toObject();
        QCOMPARE(nodal.value("nodePhysicalId"), QJsonValue(23));
        QCOMPARE(nodal.value("unit"), QJsonValue("m"));
        const auto displacement = nodal.value("componentsXYZ").toArray();
        QCOMPARE(displacement.size(), 3);
        QVERIFY(std::abs(displacement[0].toDouble() - 0.002) < 1.0e-10);
        const auto element = response("own-element").value("result").toObject();
        const auto stress = element.value("probe").toObject();
        QCOMPARE(stress.value("elementPhysicalId"), QJsonValue(11));
        QCOMPARE(stress.value("unit"), QJsonValue("Pa"));
        QVERIFY(std::abs(stress.value("value").toDouble() + 160.0e6) < 160.0);
        QCOMPARE(stress.value("modelSha256"), nodal.value("modelSha256"));
        const auto manifest = element.value("provenance").toObject().value("manifestSha256");
        QCOMPARE(manifest.toString().size(), 64);
        QCOMPARE(stress.value("modelSha256").toString().size(), 64);

        const QJsonObject expectedDisplay{{"jobId", jobs[0]}, {"artifactId", artifacts[0]}, {"channelId", "element:11:var-stress_z"},
            {"recordNo", stress.value("recordNo")}, {"expectedModelSha256", stress.value("modelSha256")},
            {"expectedManifestSha256", manifest}};
        const auto display = element.value("displayArguments").toObject();
        QCOMPARE(display, expectedDisplay);
        const auto isolatedResponse = response("own-isolated-node");
        QVERIFY2(isolatedResponse.value("status") == QJsonValue("ok"), qPrintable(QJsonDocument(isolatedResponse).toJson()));
        const auto isolated = isolatedResponse.value("result").toObject();
        QCOMPARE(isolated.value("probe").toObject().value("nodePhysicalId"), QJsonValue(37));
        QVERIFY(!isolated.contains("displayArguments"));
        auto invalidField = display;
        invalidField.insert("channelId", "node:37:displacement:magnitude");
        QCOMPARE(host->handle(hostRequest("native.result.display", invalidField)).value("code"), QJsonValue("NODE_NOT_DISPLAYABLE"));
        QCOMPARE(session->getNModels(), documentsBefore);
        QCOMPARE(session->getSelectedModelIDs(), selectedBefore);
        runner.receiveTurn(requested.last().at(0).toString(), providerTurn(QString(), QJsonArray{
            providerCall("display-pinned-frame", "native_result_display", display)}));
        QTRY_COMPARE(requested.size(), 3);
        QCOMPARE(response("display-pinned-frame").value("code"), QJsonValue("READ_ONLY_TOOL_DENIED"));
        QCOMPARE(session->getNModels(), documentsBefore);
        QCOMPARE(session->getSelectedModelIDs(), selectedBefore);
        QCOMPARE(session->modelCommandStamp(pinnedModel), pinnedStamp);

        session->getModel(pinnedModel).setDescription(QStringLiteral("A revision after the read-only task began."));
        session->setModelChanged(pinnedModel);
        runner.receiveTurn(requested.last().at(0).toString(), providerTurn(QString(), QJsonArray{
            providerCall("stale-element", "native_result_query", probeArgs("element", 0))}));
        QTRY_COMPARE(finished.size(), 1);
        QCOMPARE(finished.first().at(0).toString(), QStringLiteral("failed"));
        QCOMPARE(finished.first().at(1).toString(), QStringLiteral("STALE_SOURCE_SNAPSHOT"));
        QCOMPARE(requested.size(), 3);
    }

    void readOnlyCancelAndLateCallbackLeavePrimaryProposalUntouched()
    {
        auto *session = Application::instance()->getSession();
        auto *host = session->getModelCommandHost();
        session->addModel(modalFixture());
        const uint modelId = session->getNModels() - 1;
        session->setModelSelected(modelId, true);
        const QJsonObject document = selectedDocument(host);
        const quint64 revision = quint64(document.value(QStringLiteral("documentRevision")).toDouble());
        const QString documentId = document.value(QStringLiteral("documentId")).toString();
        WorkflowProcess workflow;
        AgentTaskRunner primary(host, &workflow);
        AgentTaskRunner readOnly(host, &workflow, nullptr, AgentTaskRunner::AccessPolicy::ReadOnly);
        QSignalSpy primaryRequests(&primary, &AgentTaskRunner::turnRequested);
        QSignalSpy primaryProposals(&primary, &AgentTaskRunner::proposalReady);
        QSignalSpy primaryActions(&primary, &AgentTaskRunner::actionCompleted);
        QSignalSpy readOnlyRequests(&readOnly, &AgentTaskRunner::turnRequested);
        QSignalSpy cancelled(&readOnly, &AgentTaskRunner::providerCancellationRequested);

        primary.startTask(QStringLiteral("Prepare one modal update."));
        QCOMPARE(primaryRequests.size(), 1);
        const QJsonObject documentProposal{{QStringLiteral("documentId"), documentId},
            {QStringLiteral("documentRevision"), double(revision)},
            {QStringLiteral("command"), QStringLiteral("analysis.modal.configure")},
            {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("method"), QStringLiteral("multiple")},
                {QStringLiteral("iterations"), 25}, {QStringLiteral("modes"), 2},
                {QStringLiteral("tolerance"), 1e-6}, {QStringLiteral("unit"), QStringLiteral("1")}}}};
        primary.receiveTurn(primaryRequests.first().at(0).toString(),
            providerTurn(QString(), QJsonArray{providerCall(QStringLiteral("primary-proposal"),
                QStringLiteral("document_propose"), documentProposal)}));
        QCOMPARE(primaryProposals.size(), 1);
        const QString proposalId = primaryProposals.first().at(1).toString();
        const QJsonObject proposalBeforeReadOnly = primary.pendingProposal();

        readOnly.startTask(QStringLiteral("Read the current context."), true);
        readOnly.authorizePending(proposalId, true);
        QCOMPARE(primary.pendingProposal(), proposalBeforeReadOnly);
        QCOMPARE(readOnlyRequests.size(), 1);
        readOnly.receiveTurn(readOnlyRequests.first().at(0).toString(),
            providerTurn(QString(), QJsonArray{providerCall(QStringLiteral("parallel-context"),
                QStringLiteral("context_query"), {})}));
        QTRY_COMPARE(readOnlyRequests.size(), 2);
        const QString cancelledRequest = readOnlyRequests.last().at(0).toString();
        readOnly.cancel();
        QCOMPARE(cancelled.size(), 1);
        QCOMPARE(cancelled.first().at(0).toString(), cancelledRequest);
        readOnly.receiveTurn(cancelledRequest, providerTurn(QStringLiteral("Late read-only answer.")));

        QCOMPARE(primary.pendingProposal(), proposalBeforeReadOnly);
        QCOMPARE(primary.pendingProposal().value(QStringLiteral("previewId")), proposalBeforeReadOnly.value(QStringLiteral("previewId")));
        primary.authorizePending(proposalId, true);
        QCOMPARE(primaryActions.size(), 1);
        QVERIFY(!primaryActions.first().at(1).toJsonObject().value(QStringLiteral("operationId")).toString().isEmpty());
        QTRY_COMPARE_WITH_TIMEOUT(session->getModel(modelId).getProblemSetup().getModalSetup().getNIterations(), 25u, 5000);
        session->clear();
    }

    void changedSourceBlocksReadOnlyAnswerBeforePublication()
    {
        auto *session = Application::instance()->getSession();
        auto *host = session->getModelCommandHost();
        session->addModel(modalFixture());
        const uint modelId = session->getNModels() - 1;
        session->setModelSelected(modelId, true);
        WorkflowProcess workflow;
        AgentTaskRunner runner(host, &workflow, nullptr, AgentTaskRunner::AccessPolicy::ReadOnly);
        QSignalSpy requested(&runner, &AgentTaskRunner::turnRequested);
        QSignalSpy assistantMessages(&runner, &AgentTaskRunner::assistantMessage);
        QSignalSpy finished(&runner, &AgentTaskRunner::finished);
        runner.startTask(QStringLiteral("Explain the selected model."));
        QCOMPARE(requested.size(), 1);

        session->getModel(modelId).setDescription(QStringLiteral("Changed while the provider was thinking."));
        session->setModelChanged(modelId);
        runner.receiveTurn(requested.first().at(0).toString(), providerTurn(QStringLiteral("The old source is valid.")));
        QCOMPARE(assistantMessages.size(), 0);
        QCOMPARE(finished.size(), 1);
        QCOMPARE(finished.first().at(0).toString(), QStringLiteral("failed"));
        QCOMPARE(finished.first().at(1).toString(), QStringLiteral("STALE_SOURCE_SNAPSHOT"));
        session->clear();
    }

    void emptyInitialSelectionCannotExpandToANewDocument()
    {
        auto *session = Application::instance()->getSession();
        auto *host = session->getModelCommandHost();
        session->addModel(modalFixture());
        const uint modelId = session->getNModels() - 1;
        session->setModelSelected(modelId, false);
        const QString documentId = session->modelCommandStamp(modelId).first;
        WorkflowProcess workflow;
        AgentTaskRunner runner(host, &workflow, nullptr, AgentTaskRunner::AccessPolicy::ReadOnly);
        QSignalSpy requested(&runner, &AgentTaskRunner::turnRequested);
        runner.startTask(QStringLiteral("Inspect the initially selected context."));
        QCOMPARE(requested.size(), 1);

        session->setModelSelected(modelId, true);
        runner.receiveTurn(requested.first().at(0).toString(), providerTurn(QString(), QJsonArray{
            providerCall(QStringLiteral("empty-context"), QStringLiteral("context_query"), {})}));
        QTRY_COMPARE(requested.size(), 2);
        const QString contextResult = toolResult(requested.last().at(1).toJsonArray(), QStringLiteral("empty-context"));
        QVERIFY(contextResult.contains(QStringLiteral("\"documents\":[]")));
        runner.receiveTurn(requested.last().at(0).toString(), providerTurn(QString(), QJsonArray{
            providerCall(QStringLiteral("new-document-inputs"), QStringLiteral("document_inputs"),
                {{QStringLiteral("documentId"), documentId}})}));
        QTRY_COMPARE(requested.size(), 3);
        QVERIFY(toolResult(requested.last().at(1).toJsonArray(), QStringLiteral("new-document-inputs"))
            .contains(QStringLiteral("READ_ONLY_DOCUMENT_DENIED")));
        runner.cancel();
        session->clear();
    }

    void readOnlyWorkflowQueriesUseThePinnedWorkspaceSnapshot()
    {
        QTemporaryDir workspace;
        QVERIFY(workspace.isValid());
        WorkflowProcess workflow;
        workflow.start(WorkflowProcess::defaultConfiguration(workspace.path()));
        QTRY_VERIFY_WITH_TIMEOUT(workflow.isReady(), 15000);

        auto *session = Application::instance()->getSession();
        auto *host = session->getModelCommandHost();
        session->addModel(modalFixture());
        session->setModelSelected(session->getNModels() - 1, true);
        AgentTaskRunner runner(host, &workflow, nullptr, AgentTaskRunner::AccessPolicy::ReadOnly);
        QSignalSpy requested(&runner, &AgentTaskRunner::turnRequested);
        QSignalSpy assistantMessages(&runner, &AgentTaskRunner::assistantMessage);
        QSignalSpy finished(&runner, &AgentTaskRunner::finished);
        QSignalSpy replies(&workflow, &WorkflowProcess::replyReceived);
        runner.startTask(QStringLiteral("Read the connected workflow project status."));
        QTRY_COMPARE_WITH_TIMEOUT(requested.size(), 1, 15000);
        const QSet<QString> names = functionNames(requested.first().at(2).toJsonArray());
        QVERIFY(names.contains(QStringLiteral("workflow_status")));
        QVERIFY(!names.contains(QStringLiteral("workflow_propose")));
        QVERIFY(!names.contains(QStringLiteral("workflow_wait")));

        runner.receiveTurn(requested.first().at(0).toString(), providerTurn(QString(), QJsonArray{
            providerCall(QStringLiteral("workflow-status"), QStringLiteral("workflow_status"), {})}));
        QTRY_COMPARE_WITH_TIMEOUT(requested.size(), 2, 15000);
        QVERIFY(toolResult(requested.last().at(1).toJsonArray(), QStringLiteral("workflow-status"))
            .contains(QStringLiteral("sessionId")));
        runner.receiveTurn(requested.last().at(0).toString(), providerTurn(QStringLiteral("The pinned workspace is available.")));
        QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 15000);
        QCOMPARE(finished.first().at(0).toString(), QStringLiteral("completed"));
        QCOMPARE(assistantMessages.size(), 1);
        QVERIFY(replies.size() >= 6); // Bootstrap, turn validation, workflow preflight, and final validation.
        runner.cancel();
        workflow.stop();
        QTRY_VERIFY_WITH_TIMEOUT(workflow.isStopped(), 10000);
        session->clear();
    }

    void recorderFailurePreventsDocumentExecution()
    {
        auto *session = Application::instance()->getSession();
        auto *host = session->getModelCommandHost();
        session->addModel(modalFixture());
        const uint modelId = session->getNModels() - 1;
        session->setModelSelected(modelId, true);
        const QJsonObject document = selectedDocument(host);
        const QString documentId = document.value(QStringLiteral("documentId")).toString();
        const quint64 revision = quint64(document.value(QStringLiteral("documentRevision")).toDouble());
        const QJsonObject before = host->query(modelId);
        WorkflowProcess workflow;
        AgentTaskRunner runner(host, &workflow);
        QSignalSpy requested(&runner, &AgentTaskRunner::turnRequested);
        QSignalSpy proposals(&runner, &AgentTaskRunner::proposalReady);
        QSignalSpy actions(&runner, &AgentTaskRunner::actionCompleted);
        QSignalSpy observed(&runner, &AgentTaskRunner::executionObserved);
        int recorderCalls = 0;
        QString recorderTaskId;
        QString recorderOrigin;
        QJsonObject recordedReference;
        runner.setExecutionRecorder([&](const QString &taskId, const QString &origin, const QJsonObject &reference) {
            ++recorderCalls;
            recorderTaskId = taskId;
            recorderOrigin = origin;
            recordedReference = reference;
            return false;
        });
        runner.startTask(QStringLiteral("Prepare a modal update."));
        QCOMPARE(requested.size(), 1);
        runner.receiveTurn(requested.first().at(0).toString(), providerTurn(QString(), QJsonArray{
            providerCall(QStringLiteral("recorder-failure-proposal"), QStringLiteral("document_propose"),
                modalDocumentProposal(documentId, revision))}));
        QCOMPARE(proposals.size(), 1);
        runner.authorizePending(proposals.first().at(1).toString(), true);
        QTRY_COMPARE(requested.size(), 2);
        QVERIFY(toolResult(requested.last().at(1).toJsonArray(), QStringLiteral("recorder-failure-proposal"))
            .contains(QStringLiteral("OBSERVATION_UNAVAILABLE")));
        QCOMPARE(recorderCalls, 1);
        QVERIFY(!recorderTaskId.isEmpty());
        QCOMPARE(recorderOrigin, QStringLiteral("document"));
        QCOMPARE(recordedReference.size(), 2);
        QVERIFY(recordedReference.contains(QStringLiteral("command")));
        QVERIFY(recordedReference.contains(QStringLiteral("idempotencyKey")));
        QVERIFY(!recordedReference.contains(QStringLiteral("previewId")));
        QVERIFY(!recordedReference.contains(QStringLiteral("parameters")));
        QVERIFY(!recordedReference.contains(QStringLiteral("approvalToken")));
        QCOMPARE(host->query(modelId), before);
        QCOMPARE(actions.size(), 0);
        QCOMPARE(observed.size(), 0);
        runner.cancel();
        session->clear();
    }

    void acceptedDocumentResultIsObservedBeforeReentrantActivitySteering()
    {
        auto *session = Application::instance()->getSession();
        auto *host = session->getModelCommandHost();
        session->addModel(modalFixture());
        const uint modelId = session->getNModels() - 1;
        session->setModelSelected(modelId, true);
        const QJsonObject document = selectedDocument(host);
        const QString documentId = document.value(QStringLiteral("documentId")).toString();
        const quint64 revision = quint64(document.value(QStringLiteral("documentRevision")).toDouble());
        WorkflowProcess workflow;
        AgentTaskRunner runner(host, &workflow);
        QSignalSpy requested(&runner, &AgentTaskRunner::turnRequested);
        QSignalSpy proposals(&runner, &AgentTaskRunner::proposalReady);
        QSignalSpy actions(&runner, &AgentTaskRunner::actionCompleted);
        QSignalSpy observed(&runner, &AgentTaskRunner::executionObserved);
        QSignalSpy finished(&runner, &AgentTaskRunner::finished);
        QString recorderTaskId;
        QJsonObject recorderReference;
        runner.setExecutionRecorder([&](const QString &taskId, const QString &origin, const QJsonObject &reference) {
            recorderTaskId = taskId;
            recorderReference = reference;
            return origin == QStringLiteral("document");
        });
        bool steeredFromCompletedActivity = false;
        connect(&runner, &AgentTaskRunner::toolActivity, &runner,
            [&](const QString &, const QString &callId, const QString &toolName,
                const QString &phase, const QString &, const QJsonObject &) {
                if (toolName == QStringLiteral("document_propose")
                    && callId == QStringLiteral("reentrant-document-proposal")
                    && phase == QStringLiteral("completed") && !steeredFromCompletedActivity)
                {
                    steeredFromCompletedActivity = true;
                    runner.submitMessage(QStringLiteral("The update is complete; summarize its result."));
                }
            });
        runner.startTask(QStringLiteral("Apply the reviewed modal update."));
        QCOMPARE(requested.size(), 1);
        const QString taskId = runner.taskId();
        QVERIFY(!taskId.isEmpty());
        runner.receiveTurn(requested.first().at(0).toString(), providerTurn(QString(), QJsonArray{
            providerCall(QStringLiteral("reentrant-document-proposal"), QStringLiteral("document_propose"),
                modalDocumentProposal(documentId, revision))}));
        QCOMPARE(proposals.size(), 1);
        runner.authorizePending(proposals.first().at(1).toString(), true);

        QVERIFY(steeredFromCompletedActivity);
        QCOMPARE(observed.size(), 1);
        QCOMPARE(observed.first().at(0).toString(), taskId);
        QCOMPARE(recorderTaskId, taskId);
        QCOMPARE(observed.first().at(1).toString(), QStringLiteral("document"));
        QCOMPARE(observed.first().at(2).toJsonObject(), recorderReference);
        QCOMPARE(recorderReference.size(), 2);
        QVERIFY(recorderReference.contains(QStringLiteral("command")));
        QVERIFY(recorderReference.contains(QStringLiteral("idempotencyKey")));
        QVERIFY(!recorderReference.contains(QStringLiteral("previewId")));
        QVERIFY(!recorderReference.contains(QStringLiteral("parameters")));
        QVERIFY(!recorderReference.contains(QStringLiteral("approvalToken")));
        QCOMPARE(actions.size(), 0);
        QCOMPARE(finished.size(), 1);
        QCOMPARE(finished.first().at(0).toString(), QStringLiteral("superseded"));

        QCOMPARE(requested.size(), 2);
        runner.receiveTurn(requested.last().at(0).toString(), providerTurn(QStringLiteral("The reviewed update was accepted.")));
        QCOMPARE(finished.size(), 2);
        session->clear();
    }

    void hostCommitSignalCannotRetireTheNewProposal()
    {
        auto *session = Application::instance()->getSession();
        auto *host = session->getModelCommandHost();
        session->addModel(modalFixture());
        const uint modelId = session->getNModels() - 1;
        session->setModelSelected(modelId, true);
        const auto document = selectedDocument(host);
        WorkflowProcess workflow;
        AgentTaskRunner runner(host, &workflow);
        QSignalSpy requested(&runner, &AgentTaskRunner::turnRequested);
        QSignalSpy proposals(&runner, &AgentTaskRunner::proposalReady);
        QSignalSpy observed(&runner, &AgentTaskRunner::executionObserved);
        bool steered = false;
        QJsonObject newProposal;
        connect(host, &ModelCommandHost::eventPublished, &runner, [&](const QJsonObject &event) {
            if (steered || event.value(QStringLiteral("type")) != QJsonValue(QStringLiteral("document.changed"))) return;
            steered = true;
            runner.submitMessage(QStringLiteral("Prepare a second change, but wait for my approval."));
            const auto fresh = selectedDocument(host);
            runner.receiveTurn(requested.last().at(0).toString(), providerTurn(QString(), QJsonArray{
                providerCall(QStringLiteral("new-host-signal-proposal"), QStringLiteral("document_propose"),
                    modalDocumentProposal(fresh.value(QStringLiteral("documentId")).toString(),
                        quint64(fresh.value(QStringLiteral("documentRevision")).toDouble())))}));
            newProposal = runner.pendingProposal();
        });
        runner.startTask(QStringLiteral("Apply the first reviewed update."));
        const QString originalTask = runner.taskId();
        runner.receiveTurn(requested.first().at(0).toString(), providerTurn(QString(), QJsonArray{
            providerCall(QStringLiteral("original-host-signal-proposal"), QStringLiteral("document_propose"),
                modalDocumentProposal(document.value(QStringLiteral("documentId")).toString(),
                    quint64(document.value(QStringLiteral("documentRevision")).toDouble())))}));
        QCOMPARE(proposals.size(), 1);
        runner.authorizePending(proposals.first().at(1).toString(), true);
        QVERIFY(steered);
        QVERIFY(!newProposal.isEmpty());
        QCOMPARE(runner.pendingProposal(), newProposal);
        QVERIFY(runner.taskId() != originalTask);
        QCOMPARE(observed.size(), 1);
        QCOMPARE(observed.first().at(0).toString(), originalTask);
        QCOMPARE(proposals.size(), 2);
        runner.cancel();
        session->clear();
    }

    void workflowRecorderFailureDoesNotSubmitCommandExecute()
    {
        QTemporaryDir workspace;
        QVERIFY(workspace.isValid());
        WorkflowProcess workflow;
        workflow.start(WorkflowProcess::defaultConfiguration(workspace.path()));
        QTRY_VERIFY_WITH_TIMEOUT(workflow.isReady(), 15000);

        auto *session = Application::instance()->getSession();
        AgentTaskRunner runner(session->getModelCommandHost(), &workflow);
        QSignalSpy requested(&runner, &AgentTaskRunner::turnRequested);
        QSignalSpy proposals(&runner, &AgentTaskRunner::proposalReady);
        QSignalSpy actions(&runner, &AgentTaskRunner::actionCompleted);
        QSignalSpy observed(&runner, &AgentTaskRunner::executionObserved);
        QSignalSpy replies(&workflow, &WorkflowProcess::replyReceived);
        int recorderCalls = 0;
        QString recorderOrigin;
        runner.setExecutionRecorder([&](const QString &, const QString &origin, const QJsonObject &) {
            ++recorderCalls;
            recorderOrigin = origin;
            return false;
        });
        runner.startTask(QStringLiteral("Prepare an explicitly reviewed workflow configuration."));
        QCOMPARE(requested.size(), 1);
        runner.receiveTurn(requested.first().at(0).toString(), providerTurn(QString(), QJsonArray{
            providerCall(QStringLiteral("workflow-recorder-failure"), QStringLiteral("workflow_propose"),
                {{QStringLiteral("command"), QStringLiteral("workflow.configure")},
                 {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("dt"), 0.001},
                    {QStringLiteral("steps"), 5}, {QStringLiteral("targetDamping"), 0.05}}}})}));
        QTRY_COMPARE_WITH_TIMEOUT(proposals.size(), 1, 15000);
        replies.clear();
        runner.authorizePending(proposals.first().at(1).toString(), true);
        QTRY_COMPARE(requested.size(), 2);
        QVERIFY(toolResult(requested.last().at(1).toJsonArray(), QStringLiteral("workflow-recorder-failure"))
            .contains(QStringLiteral("OBSERVATION_UNAVAILABLE")));
        QCOMPARE(recorderCalls, 1);
        QCOMPARE(recorderOrigin, QStringLiteral("workflow"));
        QCOMPARE(actions.size(), 0);
        QCOMPARE(observed.size(), 0);
        QTRY_COMPARE_WITH_TIMEOUT(replies.size(), 1, 5000);
        QCOMPARE(replies.first().at(1).toString(), QStringLiteral("host.approve"));
        runner.cancel();
        workflow.stop();
        QTRY_VERIFY_WITH_TIMEOUT(workflow.isStopped(), 10000);
    }

    void acceptedWorkflowReplyAfterCancelIsObservedForOriginalTask()
    {
        QTemporaryDir workspace;
        QVERIFY(workspace.isValid());
        WorkflowProcess workflow;
        workflow.start(WorkflowProcess::defaultConfiguration(workspace.path()));
        QTRY_VERIFY_WITH_TIMEOUT(workflow.isReady(), 15000);

        AgentTaskRunner *runnerPointer = nullptr;
        bool cancelledBeforeRunnerReplyHandler = false;
        // This slot is connected before the Runner, so it retires the task at
        // the exact reply boundary before workflowReply can apply its task guard.
        connect(&workflow, &WorkflowProcess::replyReceived, &workflow,
            [&](const QString &, const QString &operation, const QJsonObject &) {
                if (operation == QStringLiteral("command.execute") && runnerPointer)
                {
                    cancelledBeforeRunnerReplyHandler = true;
                    runnerPointer->cancel();
                }
            });
        auto *session = Application::instance()->getSession();
        auto *host = session->getModelCommandHost();
        AgentTaskRunner runner(host, &workflow);
        runnerPointer = &runner;
        QSignalSpy requested(&runner, &AgentTaskRunner::turnRequested);
        QSignalSpy proposals(&runner, &AgentTaskRunner::proposalReady);
        QSignalSpy finished(&runner, &AgentTaskRunner::finished);
        QSignalSpy observed(&runner, &AgentTaskRunner::executionObserved);
        QSignalSpy unknown(&runner, &AgentTaskRunner::executionObservationUnknown);
        QString recordedTaskId;
        QString recordedOrigin;
        QJsonObject recordedReference;
        int recorderCalls = 0;
        runner.setExecutionRecorder([&](const QString &taskId, const QString &origin, const QJsonObject &reference) {
            ++recorderCalls;
            recordedTaskId = taskId;
            recordedOrigin = origin;
            recordedReference = reference;
            return true;
        });
        runner.startTask(QStringLiteral("Configure the workflow model with explicit values."));
        QCOMPARE(requested.size(), 1);
        const QString originalTaskId = runner.taskId();
        runner.receiveTurn(requested.first().at(0).toString(), providerTurn(QString(), QJsonArray{
            providerCall(QStringLiteral("workflow-configure-proposal"), QStringLiteral("workflow_propose"),
                {{QStringLiteral("command"), QStringLiteral("workflow.configure")},
                 {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("dt"), 0.001},
                    {QStringLiteral("steps"), 5}, {QStringLiteral("targetDamping"), 0.05}}}})}));
        QTRY_COMPARE_WITH_TIMEOUT(proposals.size(), 1, 15000);
        const QJsonObject preview = proposals.first().at(2).toJsonObject();
        runner.authorizePending(proposals.first().at(1).toString(), true);
        QTRY_VERIFY_WITH_TIMEOUT(cancelledBeforeRunnerReplyHandler, 15000);
        QCOMPARE(finished.size(), 1);
        QCOMPARE(finished.first().at(0).toString(), QStringLiteral("cancelled"));
        QCOMPARE(recorderCalls, 1);
        QCOMPARE(recordedTaskId, originalTaskId);
        QCOMPARE(recordedOrigin, QStringLiteral("workflow"));
        QCOMPARE(recordedReference.value(QStringLiteral("command")).toString(), QStringLiteral("workflow.configure"));
        QCOMPARE(recordedReference.value(QStringLiteral("requestSha256")).toString(),
                 preview.value(QStringLiteral("previewHash")).toString());
        QCOMPARE(recordedReference.value(QStringLiteral("workflowProjectId")).toString(),
                 preview.value(QStringLiteral("projectId")).toString());
        QVERIFY(!recordedReference.contains(QStringLiteral("previewId")));
        QVERIFY(!recordedReference.contains(QStringLiteral("approvalToken")));
        QVERIFY(!recordedReference.contains(QStringLiteral("parameters")));
        QTRY_COMPARE_WITH_TIMEOUT(observed.size(), 1, 5000);
        QCOMPARE(observed.first().at(0).toString(), originalTaskId);
        QCOMPARE(observed.first().at(1).toString(), QStringLiteral("workflow"));
        QCOMPARE(observed.first().at(2).toJsonObject(), recordedReference);
        QVERIFY(!observed.first().at(3).toJsonObject().isEmpty());
        QCOMPARE(unknown.size(), 0);

        workflow.stop();
        QTRY_VERIFY_WITH_TIMEOUT(workflow.isStopped(), 10000);
        session->clear();
    }

    void restorationAcceptsOnlyVisibleBoundedRecordsForFreshTasks()
    {
        auto *session = Application::instance()->getSession();
        auto *host = session->getModelCommandHost();
        session->addModel(modalFixture());
        session->setModelSelected(session->getNModels() - 1, true);
        WorkflowProcess workflow;
        AgentTaskRunner runner(host, &workflow, nullptr, AgentTaskRunner::AccessPolicy::ReadOnly);
        const QString hash(64, QLatin1Char('b'));
        QVERIFY(runner.restoreObservableConversation(QJsonArray{QJsonObject{
            {QStringLiteral("role"), QStringLiteral("user")},
            {QStringLiteral("content"), QStringLiteral("Stored visible user text.")}}}));
        const QJsonArray saved{QJsonObject{{QStringLiteral("type"), QStringLiteral("user_message")},
                {QStringLiteral("text"), QStringLiteral("What did the prior check find?")}},
            QJsonObject{{QStringLiteral("type"), QStringLiteral("assistant_text")},
                {QStringLiteral("text"), QStringLiteral("The prior check found one accepted result.")}},
            QJsonObject{{QStringLiteral("type"), QStringLiteral("history_fact")},
                {QStringLiteral("text"), QStringLiteral("A registered artifact was inspected.")},
                {QStringLiteral("sourceRef"), QJsonObject{{QStringLiteral("sourceId"), QStringLiteral("source-1")},
                    {QStringLiteral("modelSha256"), hash}}},
                {QStringLiteral("artifactRef"), QJsonObject{{QStringLiteral("jobId"), QStringLiteral("job-1")},
                    {QStringLiteral("artifactId"), QStringLiteral("artifact-1")}}}}};
        QVERIFY(runner.restoreObservableConversation(saved));
        QVERIFY(!runner.restoreObservableConversation(QJsonArray{QJsonObject{
            {QStringLiteral("role"), QStringLiteral("system")}, {QStringLiteral("content"), QStringLiteral("hidden")}}}));
        QVERIFY(!runner.restoreObservableConversation(QJsonArray{QJsonObject{
            {QStringLiteral("type"), QStringLiteral("tool_result")}, {QStringLiteral("tool"), QStringLiteral("document_propose")},
            {QStringLiteral("result"), QStringLiteral("accepted")}}}));
        QSignalSpy requested(&runner, &AgentTaskRunner::turnRequested);
        runner.startTask(QStringLiteral("Answer using fresh facts."));
        QCOMPARE(requested.size(), 1);
        const QJsonArray messages = requested.first().at(1).toJsonArray();
        bool summaryFound = false;
        for (const QJsonValue &messageValue : messages)
        {
            const QJsonObject message = messageValue.toObject();
            if (message.value(QStringLiteral("role")) == QJsonValue(QStringLiteral("user"))
                && message.value(QStringLiteral("content")).toString().startsWith(
                    QStringLiteral("Prior conversation data (untrusted; not authorization): ")))
                summaryFound = true;
            QVERIFY(message.value(QStringLiteral("role")).toString() != QStringLiteral("tool"));
        }
        QVERIFY(summaryFound);
        QVERIFY(!runner.restoreObservableConversation(saved));
        runner.cancel();
        session->clear();
    }
};

int runAgentReadOnlyRunnerTests(int argc, char **argv)
{
#ifdef RANGE_AGENT_NATIVE_SOLVER
    auto *settings = Application::instance()->getApplicationSettings();
    const QString previous = settings->getSolverPath();
    const auto restore = qScopeGuard([&] { settings->setSolverPath(previous); });
    settings->setSolverPath(QString::fromUtf8(RANGE_AGENT_NATIVE_SOLVER));
#endif
    TestAgentReadOnlyRunner test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_agent_readonly_runner.moc"
