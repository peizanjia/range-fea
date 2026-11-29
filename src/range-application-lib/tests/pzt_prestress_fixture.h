#ifndef PZT_PRESTRESS_FIXTURE_H
#define PZT_PRESTRESS_FIXTURE_H

#include <rml_model.h>

namespace RPztPrestressFixture
{
inline constexpr double area = 1e-6;

inline RModel source()
{
    RModel model;
    const double xy[5][2] = {{-.1, 0}, {0, .12}, {.08, .04}, {.02, -.09}, {0, 0}};
    for (uint i = 0; i < 5; ++i)
    {
        model.addNode(RNode(xy[i][0], xy[i][1], 0));
        model.setNodePhysicalId(i, 1001 + i);
    }
    for (uint i = 0; i < 4; ++i)
    {
        RElement rod(R_ELEMENT_TRUSS1);
        rod.setNodeId(0, i);
        rod.setNodeId(1, 4);
        model.addElement(rod, true, 0);
        model.setElementPhysicalId(i, 2001 + i);
    }
    model.getLine(0).setCrossArea(area);
    return model;
}
}

#endif
