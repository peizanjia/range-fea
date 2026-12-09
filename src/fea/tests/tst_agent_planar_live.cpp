#include <QtTest>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSaveFile>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTimer>
#include <cmath>

#include "agent_widget.h"
#include "agent_planar_test_artifacts.h"
#include "application.h"
#include "main_window.h"
#include "session.h"
#include "solver_manager.h"

namespace {
const QString creationPrompt = QStringLiteral(
    "从零新建 L 形平面应力支架。轮廓顶点依次为 (0,0)、(40,0)、(40,80)、(120,80)、(120,120)、(0,120)，"
    "坐标单位 mm。厚 5 mm，钢材 E=210 GPa、泊松比 0.3、密度 7850 kg/m³。固定底边，在右上顶点施加向下 1000 N 集中力。"
    "调用软件生成目标边长 15 mm 的均匀二维三角网格，做静力计算并显示粗网格的结果。");

bool saveJson(const QDir &directory, const QString &name, const QJsonObject &value)
{
    QSaveFile file(directory.filePath(name));
    const auto bytes = QJsonDocument(value).toJson();
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit();
}
}

class TestAgentPlanarLive : public QObject
{
    Q_OBJECT
private slots:
    void inspectsResultInTheSameConversation()
    {
        const QString credentialPath = qEnvironmentVariable("RANGE_TEST_DEEPSEEK_CREDENTIALS_FILE");
        if (credentialPath.isEmpty()) QSKIP("Live provider acceptance is opt-in.");
        QFile credentials(credentialPath);
        QVERIFY(credentials.open(QIODevice::ReadOnly) && credentials.size() < 65536);
        QString key;
        for (const auto &line : credentials.readAll().split('\n'))
            if (line.trimmed().startsWith("DEEPSEEK_API_KEY=")) key = QString::fromUtf8(line.trimmed().mid(17));
        QVERIFY(!key.isEmpty());
        QDir output(qEnvironmentVariable("RANGE_TEST_PLANAR_OUTPUT"));
        QVERIFY(qEnvironmentVariableIsSet("RANGE_TEST_PLANAR_OUTPUT") && output.isAbsolute() && output.exists());
        QTemporaryDir project;
        QVERIFY(project.isValid());
        Session *session = Application::instance()->getSession();
        session->clear();
        QString error;
        QVERIFY2(session->openProject(project.path(), &error), qPrintable(error));
        QCOMPARE(session->getNModels(), 0u);
        auto *widget = Application::instance()->getMainWindow()->findChild<AgentWidget *>();
        QVERIFY(widget);
        RAgentSettings settings(RAgentSettings::Type::DeepSeek);
        settings.setModel(qEnvironmentVariable("RANGE_TEST_DEEPSEEK_MODEL", settings.getModel()));
        settings.setApiKey(key);
        widget->setProviderSettings(settings);
        const auto clearKey = qScopeGuard([&] { settings.setApiKey({}); widget->setProviderSettings(settings); });
        auto *effort = widget->findChild<QComboBox *>("agentThinkingEffort");
        auto *stream = widget->findChild<QCheckBox *>("agentStreamResponses");
        auto *automatic = widget->findChild<QCheckBox *>("agentAutomaticChanges");
        auto *composer = widget->findChild<QPlainTextEdit *>("agentGoal");
        auto *send = widget->findChild<QPushButton *>("agentSend");
        auto *approve = widget->findChild<QPushButton *>("agentApproveProposal");
        QVERIFY(effort && stream && automatic && composer && send && approve);
        const int effortIndex = effort->findData(qEnvironmentVariable("RANGE_TEST_DEEPSEEK_EFFORT", "off"));
        QVERIFY(effortIndex >= 0);
        effort->setCurrentIndex(effortIndex);
        stream->setChecked(qEnvironmentVariableIntValue("RANGE_TEST_DEEPSEEK_STREAM") == 1);
        automatic->setChecked(true);
        auto *runner = widget->taskRunner();
        QSignalSpy finished(runner, &AgentTaskRunner::finished);
        QJsonArray actions, receipts, approvals, prompts, answers;
        QStringList jobs;
        QSet<QString> recorded, displayed;
        int phase = 0;
        const auto writeEvidence = [&] {
            return saveJson(output, "conversation.json", {{"model", settings.getModel()}, {"effort", effort->currentData().toString()},
                {"prompts", prompts}, {"answers", answers}, {"approvals", approvals}, {"actions", actions}, {"receipts", receipts}});
        };
        // This observer exports only public tool results and final messages. Provider credentials and reasoning stay out of evidence.
        connect(runner, &AgentTaskRunner::turnRequested, this,
            [&](const QString &, const QJsonArray &history, const QJsonArray &) {
                QHash<QString,QString> names;
                for (const auto &value : history)
                {
                    const auto message = value.toObject();
                    for (const auto &call : message.value("tool_calls").toArray())
                    {
                        const auto object = call.toObject();
                        names.insert(object.value("id").toString(), object.value("function").toObject().value("name").toString());
                    }
                    if (message.value("role") != QJsonValue("tool")) continue;
                    const QString id = message.value("tool_call_id").toString(), name = names.value(id);
                    if (name.isEmpty() || recorded.contains(id)) continue;
                    recorded.insert(id);
                    const auto reply = QJsonDocument::fromJson(message.value("content").toString().toUtf8()).object();
                    const auto body = reply.value("result").toObject();
                    QJsonObject entry{{"phase",phase},{"tool",name},{"status",reply.value("status")}};
                    if (name == "planar_result_assess") entry.insert("assessment", body);
                    if (name == "native_result_display" && reply.value("status") == QJsonValue("accepted"))
                    {
                        displayed.insert(body.value("sourceJob").toObject().value("jobId").toString());
                        entry.insert("display", body);
                    }
                    if (reply.contains("code")) entry.insert("code",reply.value("code"));
                    receipts.append(entry);
                    qInfo().noquote() << "Provider tool" << phase << name << reply.value("status").toString() << reply.value("code").toString();
                }
                writeEvidence();
            });
        connect(runner, &AgentTaskRunner::actionCompleted, this, [&](const QString &, const QJsonObject &result) {
            const auto jobId = result.value("jobId").toString();
            if (!jobId.isEmpty()) jobs.append(jobId);
            QJsonObject entry{{"phase",phase}};
            for (const auto &field : {"jobId","documentId","documentRevision","summary"})
                if (result.contains(field)) entry.insert(field,result.value(field));
            actions.append(entry);
            writeEvidence();
        });
        connect(runner, &AgentTaskRunner::userInputRequested, this, [&](const QString &, const QString &question, const QJsonArray &) {
            answers.append(QJsonObject{{"clarificationRequested",question}});
            writeEvidence();
            QTimer::singleShot(0, runner, &AgentTaskRunner::cancel);
        });
        connect(runner, &AgentTaskRunner::proposalReady, this, [&](const QString &, const QString &id, const QJsonObject &preview) {
            const QString command = preview.value("command").toString();
            qInfo().noquote() << "Provider proposal" << phase << command;
            if (command == "analysis.run") return;  // Auto is limited to the revision shown at approval.
            if (command != (phase == 1 ? "planar.model.create" : "planar.mesh.refine"))
            {
                runner->authorizePending(id, false);
                return;
            }
            approvals.append(QJsonObject{{"phase",phase},{"command",command},{"summary",preview.value("summary")}});
            QTimer::singleShot(0, approve, &QPushButton::click);
        });
        for (const auto &prompt : {creationPrompt, QStringLiteral("检查结果")})
        {
            ++phase;
            prompts.append(prompt);
            composer->setPlainText(prompt);
            send->click();
            QTRY_COMPARE_WITH_TIMEOUT(finished.size(), phase, 660000);
            const auto status = finished.last()[0].toString();
            answers.append(QJsonObject{{"status",status},{"message",finished.last()[1].toString()}});
            QVERIFY(writeEvidence());
            QCOMPARE(status, QString("completed"));
            QCOMPARE(jobs.size(), phase);
            const auto job = SolverManager::getInstance().jobQuery(jobs.last());
            QCOMPARE(job.value("state").toString(), QString("succeeded"));
            QVERIFY(job.value("resultArtifactVerified").toBool());
            const auto stem = phase == 1 ? QString("coarse") : QString("refined");
            QVERIFY(exportVerifiedPlanarResult(output, stem + ".rbm", job));
            QVERIFY(session->getNModels() >= uint(phase));  // Display may open a separate verified results view.
        }
        QCOMPARE(approvals.size(), 2);
        QVERIFY(jobs.first() != jobs.last());
        QVERIFY(displayed.contains(jobs.first()));
        QSet<QString> assessed;
        for (const auto &receipt : receipts)
        {
            const auto item = receipt.toObject(), result = item.value("assessment").toObject();
            if (item.value("phase").toInt() == 2 && result.value("jobId").isString())
                assessed.insert(result.value("jobId").toString());
        }
        QVERIFY(assessed.contains(jobs.first()) && assessed.contains(jobs.last()));
        const auto refinement = approvals.last().toObject().value("summary").toObject();
        const auto center = refinement.value("positionM").toArray();
        QVERIFY(center.size() >= 2);
        const double x = center.at(0).toDouble(), y = center.at(1).toDouble();
        const double radius = refinement.value("radiusM").toDouble();
        QVERIFY(radius > 0 && std::hypot(x - .04, y - .08) <= radius);
        QVERIFY(std::hypot(x - .12, y - .12) > radius);
        QVERIFY(refinement.value("afterSurfaceElements").toInt() > refinement.value("beforeSurfaceElements").toInt());
    }
};

int runAgentPlanarLiveTests(int argc, char **argv)
{
    TestAgentPlanarLive suite;
    return QTest::qExec(&suite, argc, argv);
}

#include "tst_agent_planar_live.moc"
