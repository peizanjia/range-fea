#include "control_model_bridge.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QTemporaryDir>
#include <QTest>

#include <rml_model.h>

class TestControlModelBridge : public QObject
{
    Q_OBJECT

private slots:
    void nativeRoundTripPreservesPhysicalIds()
    {
        const QString path = QFINDTESTDATA("../examples/antenna-control/antenna.rbm");
        QVERIFY(!path.isEmpty());
        RModel model;
        model.read(path);
        const auto binding = AntennaControlModel::bind(model);
        QVERIFY2(binding, qPrintable(binding.error));
        QCOMPARE(binding.geometry.value("fixed_node_id").toInt(), 6648);
        QCOMPARE(binding.geometry.value("hammer_node_id").toInt(), 5);
        QCOMPARE(binding.geometry.value("nodes").toArray().size(), 6648);
        const auto beams = binding.geometry.value("beams").toArray();
        QCOMPARE(beams.size(), 904);
        QCOMPARE(binding.geometry.value("cables").toArray().size(), 6416);
        QCOMPARE(beams.at(900).toArray(), QJsonArray({7317, 1, 6646, "antenna_yoke"}));
        QCOMPARE(beams.at(901).toArray(), QJsonArray({7318, 19, 6646, "antenna_yoke"}));
        QCOMPARE(beams.at(902).toArray(), QJsonArray({7319, 6646, 6647, "boom_small"}));
        QCOMPARE(beams.at(903).toArray(), QJsonArray({7320, 6647, 6648, "boom_small"}));

        const QDir artifacts(QFileInfo(path).dir().absoluteFilePath("../../../../artifacts"));
        QVERIFY(QDir().mkpath(artifacts.absolutePath()));
        const QTemporaryDir temporary(artifacts.filePath("antenna-bridge-test-XXXXXX"));
        QVERIFY(temporary.isValid());
        model.setName("Revised display name");
        const auto renamedPath = model.write(temporary.filePath("renamed.rbm"), false);
        RModel reloaded;
        reloaded.read(renamedPath);
        const auto renamed = AntennaControlModel::bind(reloaded);
        QVERIFY2(renamed, qPrintable(renamed.error));
        QCOMPARE(renamed.name, QString("Revised display name"));
        QCOMPARE(renamed.fingerprint, binding.fingerprint);
        QCOMPARE(renamed.mechanics, binding.mechanics);
    }

    void rejectsUnrelatedAndStaleModels()
    {
        const auto path = QFINDTESTDATA("../examples/antenna-control/antenna.rbm");
        QVERIFY(!path.isEmpty());
        RModel antenna;
        antenna.read(path);
        RModel unrelated;
        unrelated.setName(antenna.getName());
        unrelated.setDescription(antenna.getDescription());
        QVERIFY(!AntennaControlModel::bind(unrelated));

        RModel moved(antenna);
        auto &node = moved.getNode(moved.findNodePositionByPhysicalId(5));
        node.set(node.getX(), node.getY(), node.getZ() + 1e-6);
        const auto stale = AntennaControlModel::bind(moved);
        QVERIFY(!stale);
        QVERIFY(stale.error.contains("archived working point"));

        RModel unsupported(antenna);
        unsupported.getPoint(0).removeBoundaryCondition(R_BOUNDARY_CONDITION_ROTATION);
        const auto released = AntennaControlModel::bind(unsupported);
        QVERIFY(!released);
        QVERIFY(released.error.contains("fixed components"));
    }

    void compilesTypedMechanicsEditsFromTheDocument()
    {
        const auto path = QFINDTESTDATA("../examples/antenna-control/antenna.rbm");
        QVERIFY(!path.isEmpty());
        RModel model;
        model.read(path);
        const auto original = AntennaControlModel::bind(model);
        QVERIFY2(original, qPrintable(original.error));
        auto &ring = model.getLine(0);
        const double area = ring.getCrossArea() * 1.25;
        ring.setCrossArea(area);

        auto &material = ring.getMaterial();
        const auto position = material.findPosition(RMaterialProperty::ModulusOfElasiticity);
        const double modulus = material.get(position).getValue(0) * 1.25;
        material.get(position).add(293.15, modulus);

        auto &cable = model.getProblemSetup().getStructuralCableSetup().members.front();
        cable.initialTension *= 1.1;
        auto &point = model.getPoint(1);
        point.setVolume(point.getVolume() * 1.5);
        const auto massNode = model.getElement(point.get(0)).getNodeId(0);

        const auto updated = AntennaControlModel::bind(model);
        QVERIFY2(updated, qPrintable(updated.error));
        QVERIFY(updated.fingerprint != original.fingerprint);
        QCOMPARE(updated.mechanics.value("beam_A").toArray().at(0).toDouble(), area);
        QCOMPARE(updated.mechanics.value("beam_E").toArray().at(0).toDouble(), modulus);
        QCOMPARE(updated.mechanics.value("cable_T0").toArray().at(0).toDouble(), cable.initialTension);
        QCOMPARE(updated.mechanics.value("point_mass").toArray().at(massNode).toDouble(), point.getVolume());
        QCOMPARE(updated.geometry, original.geometry);
    }
};

QTEST_GUILESS_MAIN(TestControlModelBridge)
#include "tst_control_model_bridge.moc"
