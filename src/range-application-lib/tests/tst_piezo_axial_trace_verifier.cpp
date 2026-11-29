#include "piezo_axial_trace_verifier.h"
#include <QtTest>

using namespace PiezoAxialTraceVerifier;
class TestPiezoAxialTraceVerifier : public QObject
{
    Q_OBJECT

private slots:
    void checksFrozenMemberPhysics()
    {
        QJsonObject member{{"node1", 0}, {"node2", 1}, {"length0", 1},
                           {"k", 8}, {"g", 2}, {"ce", 4}, {"boundary", "voltage"}};
        QJsonObject package{{"schema", "range.piezo-axial-member-operators/v1"},
                            {"referenceXYZ", QJsonArray{0,0,0,1,0,0}},
                            {"nodalMass", QJsonArray{2,2}}, {"freeDofs", QJsonArray{3}},
                            {"damping", QJsonArray{}}, {"members", QJsonArray{member}}};
        const Sample sample{{0,0,0,.25,0,0}, {0,0,0,.5,0,0}, {0,0,0,1,0,0},
                            {0,0,0,8,0,0}, {2}, {2}, {7.5}, 8.25, .25};
        const auto sha = digest(package);
        QVERIFY(verify(package, sha, {sample}).status == Status::Passed);
        auto equilibrium = sample;
        equilibrium.velocity[3] = 0;
        equilibrium.acceleration[3] = 0;
        equilibrium.totalForce[3] = 6;
        equilibrium.kineticEnergy = 0;
        auto later = equilibrium;
        later.time = 0.01;
        const auto diagnostics = verify(package, sha, {later}, &equilibrium);
        QVERIFY(diagnostics.status == Status::Passed);
        QVERIFY(diagnostics.energyBalance.has_value());
        QCOMPARE(diagnostics.energyBalance->peakAbsoluteResidualJ, 0.0);
        QVERIFY(diagnostics.referenceComparison.has_value());
        QCOMPARE(diagnostics.referenceComparison->peakDisplacementErrorM, 0.0);
        QCOMPARE(diagnostics.referenceComparison->peakVelocityErrorMPerS, 0.0);
        QVERIFY(verify(package, {}, {sample}).status == Status::NotComputed);
        QVERIFY(verify(package, sha, {}).status == Status::NotComputed);
        auto bad = sample;
        bad.charge.clear();
        QVERIFY(verify(package, sha, {sample, bad}).status == Status::NotComputed);
        bad = sample;
        bad.totalForce[3] += 1;
        QVERIFY(verify(package, sha, {bad}).forceResidualN == 1);
        QVERIFY(verify(package, sha, {bad}).status == Status::Failed);
        bad = sample;
        bad.charge[0] += 1;
        QVERIFY(verify(package, sha, {bad}).status == Status::Failed);
        bad = sample;
        bad.storedEnergy = 9;
        QVERIFY(verify(package, sha, {bad}).status == Status::Failed);

        member["boundary"] = "charge";
        package["members"] = QJsonArray{member};
        QVERIFY(verify(package, sha, {sample}).status == Status::Failed);
        auto chargeDriven = sample;
        chargeDriven.held = chargeDriven.charge;
        QVERIFY(verify(package, digest(package), {chargeDriven}).status == Status::Passed);
    }
};

QTEST_APPLESS_MAIN(TestPiezoAxialTraceVerifier)
#include "tst_piezo_axial_trace_verifier.moc"
