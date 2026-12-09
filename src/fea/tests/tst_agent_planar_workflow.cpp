#include <QtTest>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSaveFile>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <rai_agent.h>
#include "agent_planar_test_artifacts.h"

#include "agent_task_runner.h"
#include "application.h"
#include "model_command_host.h"
#include "session.h"
#include "solver_manager.h"

namespace
{
QJsonObject polygonInput()
{
    const QJsonValue off = QJsonValue::Null;
    return {{"name", "L plate"}, {"verticesM", QJsonArray{
                QJsonArray{0, 0}, QJsonArray{.04, 0}, QJsonArray{.04, .08}, QJsonArray{.12, .08},
                QJsonArray{.12, .12}, QJsonArray{0, .12}}},
            {"thicknessM", .005}, {"targetEdgeLengthM", .015},
            {"material", QJsonObject{{"youngModulusPa", 210e9}, {"poissonRatio", .3}, {"densityKgM3", 7850}}},
            {"boundaries", QJsonArray{
                QJsonObject{{"edgeIndex", 0}, {"kind", "displacement"}, {"values", QJsonArray{0, 0, off}}},
                QJsonObject{{"vertexIndex", 4}, {"kind", "force"}, {"values", QJsonArray{off, -1000, off}}}}}};
}

// Only the provider reply is scripted. Normalize it through the production parser,
// then recover each tool outcome from the protocol history the next turn actually sees.
class OfflineConversation
{
public:
    enum class Decision { Task, Approve, Decline };

    explicit OfflineConversation(ModelCommandHost *host)
        : runner(host, &workflow), turns(&runner, &AgentTaskRunner::turnRequested),
          proposals(&runner, &AgentTaskRunner::proposalReady), actions(&runner, &AgentTaskRunner::actionCompleted) {}

    AgentTaskRunner &task() { return runner; }

    QJsonObject tool(const QString &id, const QString &name, const QJsonObject &arguments, Decision decision = Decision::Task)
    {
        const int beforeTurns = turns.size(), beforeProposals = proposals.size(), beforeActions = actions.size();
        const QJsonObject function{{"name", name},
            {"arguments", QString::fromUtf8(QJsonDocument(arguments).toJson(QJsonDocument::Compact))}};
        const QJsonObject call{{"id", id}, {"type", "function"}, {"function", function}};
        if (!send({}, {call})) return {};
        if (decision != Decision::Task)
        {
            if (!QTest::qWaitFor([&] { return proposals.size() > beforeProposals || turns.size() > beforeTurns; }, 10000)
                || proposals.size() != beforeProposals + 1 || turns.size() != beforeTurns || actions.size() != beforeActions)
                return {{"error", "Expected a pending manual approval"}, {"call", id}, {"reply", reply(id)}};
            const auto preview = proposals.last()[2].toJsonObject();
            if ((name == "planar_model_create" || name == "planar_mesh_refine")
                && (!preview.value("requiresManualApproval").toBool() || preview.value("summary").toObject().isEmpty()))
                return {{"error", "Missing model preview"}, {"preview", preview}};
            runner.authorizePending(proposals.last()[1].toString(), decision == Decision::Approve);
        }
        const int timeout = name == "native_job_wait" ? 125000 : 10000;
        if (!QTest::qWaitFor([&] { return turns.size() > beforeTurns || !runner.isActive(); }, timeout))
            return {{"error", "No next turn"}, {"call", id}};
        return reply(id);
    }

    bool finish(const QString &message)
    {
        return send(message, {}) && !runner.isActive();
    }

    bool correctsPrematureFinish()
    {
        const qsizetype before = turns.size();
        if (!send(QStringLiteral("请先批准预览。"), {}) || turns.size() != before + 1 || !runner.isActive()) return false;
        return turns.last()[1].toJsonArray().last().toObject().value("content").toString()
            .contains("PLANAR_VERIFICATION_SOLVE_PENDING");
    }

private:
    WorkflowProcess workflow;
    AgentTaskRunner runner;
    QSignalSpy turns, proposals, actions;

    bool send(const QString &message, const QJsonArray &calls)
    {
        if (turns.isEmpty() || !runner.isActive()) return false;
        QJsonObject assistant{{"role", "assistant"}, {"content", message}};
        if (!calls.isEmpty()) assistant.insert("tool_calls", calls);
        const QJsonObject response{{"choices", QJsonArray{QJsonObject{
            {"message", assistant}, {"finish_reason", calls.isEmpty() ? "stop" : "tool_calls"}}}}};
        QJsonObject normalized;
        QString error;
        if (!RAgent::parseToolResponse(QJsonDocument(response).toJson(QJsonDocument::Compact), &normalized, &error))
        {
            QTest::qFail(qPrintable(error), __FILE__, __LINE__);
            return false;
        }
        runner.receiveTurn(turns.last()[0].toString(), normalized);
        return true;
    }

    QJsonObject reply(const QString &id) const
    {
        if (!turns.isEmpty())
            for (const auto &entry : turns.last()[1].toJsonArray())
            {
                const auto message = entry.toObject();
                if (message.value("role") == QJsonValue("tool") && message.value("tool_call_id") == QJsonValue(id))
                    return QJsonDocument::fromJson(message.value("content").toString().toUtf8()).object();
            }
        return {{"error", "Missing tool outcome"}, {"call", id}};
    }
};

QJsonObject result(const QJsonObject &response, const char *status = "ok")
{
    if (response.value("status").toString() != QLatin1String(status))
    {
        QTest::qFail(QJsonDocument(response).toJson(QJsonDocument::Compact).constData(), __FILE__, __LINE__);
        return {};
    }
    return response.value("result").toObject();
}

QJsonObject solveAndWait(OfflineConversation &chat, const QString &id, const QJsonObject &source)
{
    const auto proposal = source.value("solveProposal").toObject();
    if (proposal.value("documentId") != source.value("documentId") || proposal.value("documentRevision") != source.value("documentRevision")
        || proposal.value("arguments").toObject().value("warningsAccepted") != QJsonValue(false))
    {
        QTest::qFail("The new document receipt did not bind its solve to the accepted revision.", __FILE__, __LINE__);
        return {};
    }
    const auto submitted = result(chat.tool(id + "-run", "document_propose", proposal), "accepted");
    const auto jobId = submitted.value("jobId").toString();
    if (jobId.isEmpty()) return {};
    const auto waited = chat.tool(id + "-wait", "native_job_wait", {{"jobId", jobId}, {"timeoutSeconds", 120}});
    const auto job = result(waited).value("job").toObject();
    if (waited.value("waitStatus") != QJsonValue("terminal") || job.value("state") != QJsonValue("succeeded")
        || !job.value("resultArtifactVerified").toBool() || job.value("resultArtifactId").toString().isEmpty()
        || job.value("jobId").toString() != jobId
        || job.value("sourceRuntimeStamp").toObject().value("documentId") != source.value("documentId"))
    {
        QTest::qFail(QJsonDocument(waited).toJson(QJsonDocument::Compact).constData(), __FILE__, __LINE__);
        return {};
    }
    return {{"jobId", jobId}, {"artifactId", job.value("resultArtifactId")}};
}

bool exportModel(const QDir &output, const QString &name, const QJsonObject &identity, const QJsonObject &assessment)
{
    const auto job = SolverManager::getInstance().jobQuery(identity.value("jobId").toString());
    if (!job.value("resultArtifactVerified").toBool() || job.value("resultArtifactId") != identity.value("artifactId")
        || job.value("resultManifestSha256") != assessment.value("manifestSha256")) return false;
    return exportVerifiedPlanarResult(output, name, job);
}
}

class AgentPlanarWorkflowTest : public QObject
{
    Q_OBJECT
private slots:
    void solvesThenChecksResults();
    void editedNewDocumentRequiresFreshSolveApproval();
};

void AgentPlanarWorkflowTest::solvesThenChecksResults()
{
    auto *session = Application::instance()->getSession();
    auto *host = session->getModelCommandHost();
    QCOMPARE(session->getNModels(), 0u);
    const auto oldProject = session->projectWorkspace();
    QVERIFY(!oldProject.isEmpty());
    QTemporaryDir workspace(QDir(oldProject).filePath("planar-workflow-XXXXXX"));
    QVERIFY(workspace.isValid());
    QString error;
    QVERIFY2(session->openProject(workspace.path(), &error), qPrintable(error));
    const auto cleanup = qScopeGuard([&] {
        auto &manager = SolverManager::getInstance();
        if (!QTest::qWaitFor([&] { return !manager.getNRunning() && !manager.getNWaiting(); }, 10000))
        {
            workspace.setAutoRemove(false);
            return;
        }
        while (session->getNModels()) session->removeModel(session->getNModels() - 1);
        session->openProject(oldProject, &error);
    });
    OfflineConversation chat(host);
    const QString firstPrompt = QStringLiteral("从零建一块 L 形钢板，用软件生成粗二维网格，底边固定、自由端向下受力，算出静力结果。尺寸和载荷取合理演示值。");
    chat.task().startTask(firstPrompt, true);
    const auto emptyContext = result(chat.tool("empty", "context_query", {}));
    QVERIFY(emptyContext.contains("documents") && emptyContext.value("documents").toArray().isEmpty());
    const auto created = result(chat.tool("create", "planar_model_create", polygonInput(), OfflineConversation::Decision::Approve), "accepted");
    QVERIFY(!created.value("documentId").toString().isEmpty());
    QCOMPARE(session->getNModels(), 1u);
    const auto creation = created.value("summary").toObject();
    QCOMPARE(creation.value("parameters").toObject(), polygonInput());
    QCOMPARE(creation.value("meshBackend"), QJsonValue("native"));
    const auto coarse = solveAndWait(chat, "coarse", created);
    QVERIFY(!coarse.isEmpty());
    const auto initial = result(chat.tool("baseline", "planar_result_assess", coarse));
    QCOMPARE(initial.value("artifactId"), coarse.value("artifactId"));
    QVERIFY(initial.value("maxDisplacementM").toDouble() > 0);
    QVERIFY(chat.finish(QStringLiteral("粗网格计算完成，最大位移为 %1 m。").arg(initial.value("maxDisplacementM").toDouble(), 0, 'g', 8)));

    const QString secondPrompt = QStringLiteral("检查结果");
    chat.task().submitMessage(secondPrompt, true);
    const auto jobs = result(chat.tool("jobs", "native_jobs", {{"offset", 0}, {"limit", 20}})).value("jobs").toArray();
    QJsonObject selected;
    for (const auto &entry : jobs)
    {
        const auto job = entry.toObject();
        if (job.value("sourceRuntimeStamp").toObject().value("documentId") == created.value("documentId")
            && job.value("state") == QJsonValue("succeeded"))
        {
            selected = {{"jobId", job.value("jobId")}, {"artifactId", job.value("resultArtifactId")}};
            break;
        }
    }
    QCOMPARE(selected, coarse);
    const auto inspected = result(chat.tool("inspect", "planar_result_assess", selected));
    QJsonObject candidate;
    for (const auto &datum : inspected.value("refinementCandidates").toArray())
    {
        const auto entry = datum.toObject();
        if (entry.value("geometryFeature") == QJsonValue("reentrant") && !entry.value("atPointLoad").toBool()
            && entry.value("constrainedXY").toArray() == QJsonArray{false, false}
            && entry.value("stressJumpPa").toDouble() > candidate.value("stressJumpPa").toDouble())
            candidate = entry;
    }
    QVERIFY2(!candidate.isEmpty(), QJsonDocument(inspected).toJson(QJsonDocument::Compact).constData());
    const auto node = candidate.value("nodePhysicalId"), radius = candidate.value("suggestedRadiusM");
    QVERIFY(node.toInt() > 0 && radius.toDouble() > 0);
    QVERIFY(candidate.value("distanceToPointLoadM").toDouble() > radius.toDouble());
    auto coarseProbe = selected;
    coarseProbe.insert("nodePhysicalId", node);
    const auto before = result(chat.tool("before", "planar_result_assess", coarseProbe));
    const auto coarseLocal = before.value("assessedNode").toObject(), coarseRef = before.value("comparisonNode").toObject();
    QCOMPARE(coarseLocal.value("nodePhysicalId"), node);
    QVERIFY(coarseLocal.value("stressJumpPa").toDouble() > 0 && coarseRef.value("magnitudeM").toDouble() > 0);

    auto request = coarseProbe;
    request.insert("radiusM", radius);
    const auto refined = result(chat.tool("refine", "planar_mesh_refine", request, OfflineConversation::Decision::Approve), "accepted");
    QVERIFY(!refined.value("documentId").toString().isEmpty() && refined.value("documentId") != created.value("documentId"));
    QCOMPARE(session->getNModels(), 2u);
    const auto refinement = refined.value("summary").toObject();
    QCOMPARE(refinement.value("nodePhysicalId"), node);
    QCOMPARE(refinement.value("radiusM"), radius);
    QVERIFY(refinement.value("unchangedParentSurfaceElements").toInt() > 0);
    QVERIFY(refinement.value("changedParentSurfaceElements").toInt() > 0);
    QVERIFY(chat.correctsPrematureFinish());
    const auto fine = solveAndWait(chat, "fine", refined);
    QVERIFY(!fine.isEmpty() && fine.value("jobId") != coarse.value("jobId") && fine.value("artifactId") != coarse.value("artifactId"));
    auto fineProbe = fine;
    fineProbe.insert("nodePhysicalId", node);
    const auto after = result(chat.tool("after", "planar_result_assess", fineProbe));
    QCOMPARE(after.value("artifactId"), fine.value("artifactId"));
    const auto fineLocal = after.value("assessedNode").toObject(), fineRef = after.value("comparisonNode").toObject();
    QCOMPARE(fineLocal.value("nodePhysicalId"), node);
    QCOMPARE(fineLocal.value("positionM"), coarseLocal.value("positionM"));
    QCOMPARE(fineRef.value("nodePhysicalId"), coarseRef.value("nodePhysicalId"));
    QCOMPARE(fineRef.value("positionM"), coarseRef.value("positionM"));
    QVERIFY(node != fineRef.value("nodePhysicalId"));
    QVERIFY(after.value("surfaceElements").toInt() > before.value("surfaceElements").toInt());
    const double h1 = coarseLocal.value("localSizeM").toDouble(), h2 = fineLocal.value("localSizeM").toDouble();
    const double s1 = coarseLocal.value("peakVonMisesPa").toDouble(), s2 = fineLocal.value("peakVonMisesPa").toDouble();
    const double u1 = coarseRef.value("magnitudeM").toDouble(), u2 = fineRef.value("magnitudeM").toDouble();
    QVERIFY(h1 > h2 && h2 > 0 && s1 > 0 && s2 > 0 && u1 > 0 && u2 > 0);
    QVERIFY(!qFuzzyCompare(s1, s2) && !qFuzzyCompare(u1, u2));
    const auto display = result(chat.tool("display-fine", "native_result_display", after.value("displayArguments").toObject()), "accepted");
    QCOMPARE(display.value("sourceJob").toObject().value("jobId"), fine.value("jobId"));
    QCOMPARE(display.value("elementPhysicalId"), fineLocal.value("peakElementPhysicalId"));
    QCoreApplication::processEvents();
    const uint shownId = session->findModelByCommandIdentity(display.value("documentId").toString());
    QVERIFY(shownId != RConstants::eod);
    QCOMPARE(session->getSelectedModelIDs(), QList<uint>{shownId});
    const Model &shown = session->getModel(shownId);
    const uint field = shown.findVariable(R_VARIABLE_STRESS_VON_MISES);
    QVERIFY(field != RConstants::eod && shown.getVariable(field).getVariableData().getDisplayValueRange());
    REntityGroupType groupType;
    uint groupIndex;
    QVERIFY(shown.findElementGroupByPhysicalId(display.value("elementGroupPhysicalId").toInt(), &groupType, &groupIndex));
    const auto &masks = shown.getEntityGroupPtr(shown.getEntityGroupID(groupType, groupIndex))->getData().getVariableData();
    const auto mask = masks.find(R_VARIABLE_STRESS_VON_MISES);
    QVERIFY(mask != masks.end() && (mask->second & R_ENTITY_GROUP_VARIABLE_DISPLAY_SCALAR));
    const double stressChange = (s2 - s1) / s1, displacementChange = (u2 - u1) / u1;
    const QString report = QStringLiteral("局部网格尺寸从 %1 m 减至 %2 m。同一物理点的相邻单元峰值应力变化 %3%，参考点位移变化 %4%。两个网格仅给出网格敏感性，尖角的有限峰值仍未证实。")
        .arg(h1).arg(h2).arg(100 * stressChange).arg(100 * displacementChange);
    QVERIFY(chat.finish(report));

    const QString outputPath = qEnvironmentVariable("RANGE_TEST_PLANAR_OUTPUT");
    if (outputPath.isEmpty()) return;
    const QDir output(outputPath);
    QVERIFY(output.isAbsolute() && output.exists());
    QVERIFY(exportModel(output, "coarse-result.rbm", coarse, before));
    QVERIFY(exportModel(output, "refined-result.rbm", fine, after));
    const QJsonObject evidence{{"provider", "deterministic-offline"}, {"firstPrompt", firstPrompt}, {"secondPrompt", secondPrompt},
        {"create", created}, {"baseline", initial}, {"selectedCandidate", candidate}, {"refine", refined},
        {"coarse", QJsonObject{{"jobId", coarse.value("jobId")}, {"artifactId", coarse.value("artifactId")},
            {"resultFile", "coarse-result.rbm"}, {"assessment", before}}},
        {"refined", QJsonObject{{"jobId", fine.value("jobId")}, {"artifactId", fine.value("artifactId")},
            {"resultFile", "refined-result.rbm"}, {"assessment", after}}},
        {"comparison", QJsonObject{{"nodePhysicalId", node}, {"referenceNodePhysicalId", fineRef.value("nodePhysicalId")},
            {"localSizeRatio", h2 / h1}, {"relativeStressChange", stressChange}, {"relativeDisplacementChange", displacementChange},
            {"convergenceEstablished", false}}}, {"report", report}};
    QSaveFile file(output.filePath("verification.json"));
    QVERIFY(file.open(QIODevice::WriteOnly));
    const auto bytes = QJsonDocument(evidence).toJson(QJsonDocument::Indented);
    QCOMPARE(file.write(bytes), qint64(bytes.size()));
    QVERIFY(file.commit());
}

void AgentPlanarWorkflowTest::editedNewDocumentRequiresFreshSolveApproval()
{
    auto *session = Application::instance()->getSession();
    QCOMPARE(session->getNModels(), 0u);
    const auto original = session->projectWorkspace();
    QVERIFY(!original.isEmpty());
    QTemporaryDir directory(QDir(original).filePath("planar-approval-XXXXXX"));
    QVERIFY(directory.isValid());
    QString error;
    QVERIFY2(session->openProject(directory.path(), &error), qPrintable(error));
    const auto cleanup = qScopeGuard([&] {
        auto &manager = SolverManager::getInstance();
        if (!QTest::qWaitFor([&] { return !manager.getNRunning() && !manager.getNWaiting(); }, 10000))
        {
            directory.setAutoRemove(false);
            return;
        }
        while (session->getNModels()) session->removeModel(session->getNModels() - 1);
        session->openProject(original, &error);
    });
    OfflineConversation chat(session->getModelCommandHost());
    chat.task().startTask(QStringLiteral("建模并计算，按确认的修改调整材料。"), true);
    const auto emptyContext = result(chat.tool("empty-before-edit", "context_query", {}));
    QVERIFY(emptyContext.contains("documents") && emptyContext.value("documents").toArray().isEmpty());
    const auto first = result(chat.tool("geometry", "planar_model_create", polygonInput(), OfflineConversation::Decision::Approve), "accepted");
    auto waived = first.value("solveProposal").toObject();
    waived.insert("arguments", QJsonObject{{"warningsAccepted",true}});
    QCOMPARE(chat.tool("waived-run", "document_propose", waived, OfflineConversation::Decision::Decline).value("code"), QJsonValue("DECLINED"));
    QCOMPARE(chat.tool("rejected-revision", "document_propose", first.value("solveProposal").toObject(),
                       OfflineConversation::Decision::Decline).value("code"), QJsonValue("DECLINED"));
    const auto created = result(chat.tool("geometry-for-edit", "planar_model_create", polygonInput(),
                                        OfflineConversation::Decision::Approve), "accepted");
    const auto documentId = created.value("documentId");
    QVERIFY(!documentId.toString().isEmpty() && documentId != first.value("documentId"));
    const auto face = created.value("summary").toObject().value("targets").toObject().value("face").toObject();
    auto material = polygonInput().value("material").toObject();
    material.insert("targetId", face.value("targetId"));
    material.insert("youngModulusPa", 200e9);
    material.insert("name", "Revised steel");
    material.insert("thermalExpansionPerK", 0);
    const auto createdRevision = created.value("documentRevision").toVariant().toULongLong();
    const auto edit = result(chat.tool("material-edit", "document_propose",
        {{"documentId", documentId}, {"documentRevision", created.value("documentRevision")},
         {"command", "entity.material.set"}, {"arguments", material}}, OfflineConversation::Decision::Approve), "accepted");
    QVERIFY(!edit.isEmpty());
    const auto stamp = session->modelCommandStamp(session->findModelByCommandIdentity(documentId.toString()));
    QCOMPARE(stamp.second, createdRevision + 1);
    const auto pagination = QJsonObject{{"offset", 0}, {"limit", 1}};
    const auto beforeJobs = result(chat.tool("jobs-before", "native_jobs", pagination));
    QVERIFY(beforeJobs.contains("total"));
    const auto response = chat.tool("new-revision-run", "document_propose",
        {{"documentId", documentId}, {"documentRevision", double(stamp.second)}, {"command", "analysis.run"},
         {"arguments", QJsonObject{{"warningsAccepted", false}}}}, OfflineConversation::Decision::Decline);
    QCOMPARE(response.value("code"), QJsonValue("DECLINED"));
    const auto afterJobs = result(chat.tool("jobs-after", "native_jobs", pagination));
    QCOMPARE(afterJobs.value("total"), beforeJobs.value("total"));
    QVERIFY(chat.finish(QStringLiteral("计算提案已拒绝。")));
}

int runAgentPlanarWorkflowTests(int argc, char **argv)
{
    AgentPlanarWorkflowTest suite;
    return QTest::qExec(&suite, argc, argv);
}

#include "tst_agent_planar_workflow.moc"
