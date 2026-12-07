#include <QtTest>
#include <QImage>
#include <QPainter>
#include <rml_model.h>
#include "planar_annotations.h"

namespace
{
RModel fixture(double fy, bool enabled = true)
{
    RModel model;
    model.setNNodes(1);
    model.setNode(0,RNode(0,0,0));
    model.setNPoints(1);
    RElement point(R_ELEMENT_POINT);
    point.setNodeId(0,0);
    model.addElement(point,true,0);
    model.getPoint(0).getData().setVisible(true);
    RBoundaryCondition force(R_BOUNDARY_CONDITION_FORCE);
    for (uint i = 0; i < force.size(); ++i)
    {
        auto &component = force.getComponent(i);
        component.add(0,component.getType() == R_VARIABLE_FORCE_Y ? fy : 0);
        component.setEnabled(enabled);
    }
    model.getPoint(0).addBoundaryCondition(force);
    return model;
}

QImage render(const RModel &model, bool includeHidden = false)
{
    QImage result(640,480,QImage::Format_ARGB32_Premultiplied);
    result.fill(Qt::white);
    QPainter painter(&result);
    PlanarAnnotations::paint(painter,model,QTransform(100,0,0,-100,340,140),includeHidden);
    return result;
}

int loadPixels(const QImage &image, const QRect &region)
{
    int count = 0;
    for (int y = region.top(); y <= region.bottom(); ++y)
        for (int x = region.left(); x <= region.right(); ++x)
        {
            const QColor color = image.pixelColor(x,y);
            if (color.red() > 130 && color.red() > 1.8*color.green() && color.green() < 115 && color.blue() < 110) ++count;
        }
    return count;
}
}

class PlanarAnnotationsTest : public QObject
{
    Q_OBJECT
private slots:
    void signedVectorUsesModelAxes()
    {
        const QImage positive = render(fixture(12));
        const QImage negative = render(fixture(-12));
        // Positive model Y points up on screen. Arrowheads meet the loaded node,
        // so the shaft approaches from below for +Y and from above for -Y.
        QVERIFY(loadPixels(positive,QRect(337,153,7,12)) > 10);
        QCOMPARE(loadPixels(positive,QRect(337,115,7,12)),0);
        QVERIFY(loadPixels(negative,QRect(337,115,7,12)) > 10);
        QCOMPARE(loadPixels(negative,QRect(337,153,7,12)),0);
    }

    void zeroAndDisabledHaveNoLoadArrow()
    {
        const QImage zero = render(fixture(0));
        const QImage disabled = render(fixture(12,false));
        QCOMPARE(loadPixels(zero,QRect(337,153,7,12)),0);
        QVERIFY(loadPixels(zero,QRect(333,133,14,14)) > 0);
        QCOMPARE(loadPixels(disabled,QRect(330,130,20,40)),0);
    }

    void hiddenGroupsFollowCanvasDisplayMode()
    {
        RModel model = fixture(12);
        model.getPoint(0).getData().setVisible(false);
        QCOMPARE(loadPixels(render(model),QRect(330,130,20,40)),0);
        QVERIFY(loadPixels(render(model,true),QRect(330,130,20,40)) > 0);
    }

    void emptyModelLeavesCanvasClear()
    {
        const QImage image = render(RModel());
        for (int y = 0; y < image.height(); ++y)
            for (int x = 0; x < image.width(); ++x) QCOMPARE(image.pixelColor(x,y),QColor(Qt::white));
    }

    void curvedQuadraticRollerUsesLocalTangents()
    {
        RModel model;
        model.setNNodes(3);
        model.setNode(0,RNode(-1,0,0));
        model.setNode(1,RNode(1,0,0));
        model.setNode(2,RNode(0,0.5,0));
        model.setNLines(1);
        RElement edge(R_ELEMENT_TRUSS2);
        for (uint i = 0; i < 3; ++i) edge.setNodeId(i,i);
        model.addElement(edge,true,0);
        model.getLine(0).getData().setVisible(true);
        RBoundaryCondition roller(R_BOUNDARY_CONDITION_DISPLACEMENT_ROLLER);
        model.getLine(0).addBoundaryCondition(roller);
        const auto image = render(model);
        const auto blue = [&image](QRect region) {
            int count = 0;
            for (int y = region.top(); y <= region.bottom(); ++y)
                for (int x = region.left(); x <= region.right(); ++x)
                {
                    const QColor c = image.pixelColor(x,y);
                    if (c.blue() > 130 && c.red() < 100 && c.green() < 130) ++count;
                }
            return count;
        };
        // End normals diverge, while the midside normal is vertical. All three
        // would be identical if the first element chord were used everywhere.
        QVERIFY(blue(QRect(224,123,14,14)) > 0);
        QVERIFY(blue(QRect(443,123,14,14)) > 0);
        QVERIFY(blue(QRect(334,68,13,14)) > 0);
    }

    void enteredRollerDirectionIsFreeTangent()
    {
        RModel model;
        model.setNNodes(2);
        model.setNode(0,RNode(0,0,0)); model.setNode(1,RNode(1,0,0));
        model.setNLines(1);
        RElement edge(R_ELEMENT_TRUSS1);
        edge.setNodeId(0,0); edge.setNodeId(1,1); model.addElement(edge,true,0);
        model.getLine(0).getData().setVisible(true);
        RBoundaryCondition roller(R_BOUNDARY_CONDITION_DISPLACEMENT_ROLLER);
        roller.setExplicitLocalDirection(true);
        roller.setLocalDirection(RR3Vector(1,0,0));
        model.getLine(0).addBoundaryCondition(roller);
        const auto image = render(model);
        int blue = 0;
        for (int y = 121; y <= 134; ++y)
            for (int x = 334; x <= 346; ++x)
            {
                const auto c = image.pixelColor(x,y);
                if (c.blue() > 130 && c.red() < 100 && c.green() < 130) ++blue;
            }
        QVERIFY(blue > 0); // +X sliding tangent => support along screen -Y.
    }

    void painterStateIsRestored()
    {
        QImage image(640,480,QImage::Format_ARGB32_Premultiplied);
        QPainter painter(&image);
        const QTransform original = QTransform::fromTranslate(8,9);
        const QPen pen(Qt::magenta,7);
        painter.setTransform(original);
        painter.setPen(pen);
        PlanarAnnotations::paint(painter,fixture(12),QTransform(100,0,0,-100,340,140));
        QCOMPARE(painter.transform(),original);
        QCOMPARE(painter.pen(),pen);
    }
};

QTEST_MAIN(PlanarAnnotationsTest)
#include "tst_planar_annotations.moc"
