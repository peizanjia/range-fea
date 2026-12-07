#include "gl_element.h"
#include <cmath>
#include <span>
#include <algorithm>
#include "gl_simplex_point.h"
#include "gl_simplex_segment.h"
#include "gl_simplex_polygon.h"
#include "gl_simplex_tetrahedra.h"
#include "gl_widget.h"

void GLElement::_init(const GLElement *pGlElement)
{
    this->pPrecomputed = nullptr; // never copy the precomputed pointer
    if (pGlElement)
    {
        this->pointVolume = pGlElement->pointVolume;
        this->lineCrossArea = pGlElement->lineCrossArea;
        this->surfaceThickness = pGlElement->surfaceThickness;
    }
}

GLElement::GLElement(GLWidget *glWidget, const Model *pModel, uint elementID, const REntityGroupData &elementGroupData, const QColor &color, GLElementDrawMode drawMode)
    : GLElementBase(glWidget,pModel,elementID,elementGroupData,color,drawMode)
    , RElement(pModel->getElement(elementID))
    , pointVolume(0.0)
    , lineCrossArea(0.0)
    , surfaceThickness(0.0)
{
    this->_init();
}

GLElement::GLElement(const GLElement &glElement)
    : GLElementBase(glElement)
    , RElement(glElement)
{
    this->_init(&glElement);
}

GLElement::~GLElement()
{
}

GLElement &GLElement::operator =(const GLElement &glElement)
{
    this->GLElementBase::operator =(glElement);
    this->RElement::operator =(glElement);
    this->_init(&glElement);
    return (*this);
}

void GLElement::setPointVolume(double pointVolume)
{
    this->pointVolume = pointVolume;
}

void GLElement::setLineCrossArea(double lineCrossArea)
{
    this->lineCrossArea = lineCrossArea;
}

void GLElement::setSurfaceThickness(double surfaceThickness)
{
    this->surfaceThickness = surfaceThickness;
}

void GLElement::setPrecomputedData(const GLElementPrecomputedData *pData)
{
    this->pPrecomputed = pData;
}

GLElementPrecomputedData GLElement::precompute() const
{
    GLElementPrecomputedData data;
    if (!this->pModel)
    {
        return data;
    }

    data.type = this->getType();
    data.twoSidedFace = this->twoSidedFace;
    data.pointVolume = this->pointVolume;
    data.lineCrossArea = this->lineCrossArea;
    data.surfaceThickness = this->surfaceThickness;
    data.color = this->color;

    // Fetch node positions
    uint nn = this->size();
    data.nodes.resize(nn);
    for (uint i = 0; i < nn; i++)
    {
        data.nodes[i] = this->pModel->getNode(this->getNodeId(i)).toVector();
    }

    // Apply displacement
    if (this->pDisplacementVariable)
    {
        std::vector<RR3Vector> dispValues;
        this->findDisplacementNodeValues(this->elementID, *this->pDisplacementVariable, dispValues);
        this->applyDisplayDisplacementMultiplier(dispValues);
        if (dispValues.size() == nn)
        {
            for (uint i = 0; i < nn; i++)
            {
                RNode n(data.nodes[i]);
                n.move(dispValues[i]);
                data.nodes[i] = n.toVector();
            }
        }
    }

    // Scalar texture coordinates
    if (this->pScalarVariable)
    {
        this->findScalarNodeValues(this->elementID, *this->pScalarVariable, data.textureCoords);
    }

    // Edge node flags (tetrahedra only)
    if (data.type == R_ELEMENT_TETRA1)
    {
        data.edgeNodes.resize(nn);
        for (uint i = 0; i < nn; i++)
        {
            data.edgeNodes[i] = this->pModel->nodeIsOnEdge(this->getNodeId(i));
        }
    }

    // Draw mask (assumes GL_ELEMENT_DRAW_NORMAL mode)
    if (this->elementGroupData.getDrawWire())
    {
        data.drawMask |= GLSimplex::Wired;
    }
    else
    {
        data.drawMask |= GLSimplex::Normal;
    }
    if (this->elementGroupData.getDrawEdges())
    {
        data.drawMask |= GLSimplex::ElementEdges;
    }
    if (this->elementGroupData.getDrawNodes())
    {
        data.drawMask |= GLSimplex::ElementNodes;
    }

    data.valid = true;
    return data;
}

void GLElement::drawFromPrecomputed(const GLElementPrecomputedData &data)
{
    switch (data.type)
    {
        case R_ELEMENT_POINT:
        {
            GLSimplexPoint point(this->getGLWidget(), data.nodes, data.pointVolume);
            if (!data.textureCoords.empty())
            {
                point.setNodeTextureCoordinates(data.textureCoords);
            }
            point.setDrawType(data.drawMask);
            point.setColor(data.color);
            point.paint();
            break;
        }
        case R_ELEMENT_TRUSS1:
        case R_ELEMENT_BEAM1:
        {
            this->drawLayeredBeamSection(data.nodes, data.textureCoords, data.color, data.drawMask);
            GLSimplexSegment segment(this->getGLWidget(), data.nodes, data.lineCrossArea);
            if (!data.textureCoords.empty())
            {
                segment.setNodeTextureCoordinates(data.textureCoords);
            }
            segment.setDrawType(data.drawMask);
            segment.setColor(data.color);
            segment.paint();
            break;
        }
        case R_ELEMENT_TRI2:
        case R_ELEMENT_QUAD2:
            this->drawQuadraticSurface(data);
            break;
        case R_ELEMENT_TRI1:
        case R_ELEMENT_QUAD1:
        {
            GLSimplexPolygon polygon(this->getGLWidget(), data.nodes, data.surfaceThickness);
            polygon.setTwoSidedFace(data.twoSidedFace);
            if (!data.textureCoords.empty())
            {
                polygon.setNodeTextureCoordinates(data.textureCoords);
            }
            polygon.setDrawType(data.drawMask);
            polygon.setColor(data.color);
            polygon.paint();
            break;
        }
        case R_ELEMENT_TETRA1:
        {
            GLSimplexTetrahedra tetra(this->getGLWidget(), data.nodes);
            if (!data.edgeNodes.empty())
            {
                tetra.setEdgeNodes(data.edgeNodes);
            }
            if (!data.textureCoords.empty())
            {
                tetra.setNodeTextureCoordinates(data.textureCoords);
            }
            tetra.setDrawType(data.drawMask);
            tetra.setColor(data.color);
            tetra.paint();
            break;
        }
        default:
            break;
    }
}

void GLElement::draw()
{
    if (this->pPrecomputed)
    {
        this->drawFromPrecomputed(*this->pPrecomputed);
        return;
    }
    if (!this->pModel)
    {
        return;
    }
    switch (this->getType())
    {
        case R_ELEMENT_POINT:
            this->drawPoint();
            break;
        case R_ELEMENT_TRUSS1:
        case R_ELEMENT_BEAM1:
            this->drawLine();
            break;
        case R_ELEMENT_TRI2:
        case R_ELEMENT_QUAD2:
            this->drawQuadraticSurface(this->precompute());
            break;
        case R_ELEMENT_TRI1:
            this->drawTriangle();
            break;
        case R_ELEMENT_QUAD1:
            this->drawQuadrilateral();
            break;
        case R_ELEMENT_TETRA1:
            this->drawTetrahedra();
            break;
        default:
            break;
    }
}

void GLElement::drawPoint()
{
    RNode node1 = this->pModel->getNode(this->getNodeId(0));

    std::vector<RR3Vector> displacementValues;
    bool validDisplacementValues = (this->pDisplacementVariable != 0);
    if (validDisplacementValues)
    {
        this->findDisplacementNodeValues(this->elementID,*this->pDisplacementVariable,displacementValues);
        this->applyDisplayDisplacementMultiplier(displacementValues);
    }

    if (validDisplacementValues && displacementValues.size() == this->size())
    {
        node1.move(displacementValues[0]);
    }

    std::vector<RR3Vector> nodes;
    nodes.push_back(node1.toVector());

    GLSimplexPoint point(this->getGLWidget(),nodes,this->pointVolume);

    int drawMask = 0;

    switch (this->getDrawMode())
    {
        case GL_ELEMENT_DRAW_TEXT:
            if (this->elementGroupData.getDrawNodeNumbers())
            {
                drawMask |= GLSimplex::NodeIds;
                point.setNodeIds(this->nodeIDs);
            }
            if (this->elementGroupData.getDrawElementNumbers())
            {
                drawMask |= GLSimplex::ElementId;
                point.setId(this->getElementID());
            }
            break;
        case GL_ELEMENT_DRAW_NORMAL:
        default:
        {
            if (this->pScalarVariable != 0)
            {
                std::vector<double> scalarValues;
                this->findScalarNodeValues(this->elementID,*this->pScalarVariable,scalarValues);
                point.setNodeTextureCoordinates(scalarValues);
            }
            if (this->elementGroupData.getDrawWire())
            {
                drawMask |= GLSimplex::Wired;
            }
            else
            {
                drawMask |= GLSimplex::Normal;
            }
            if (this->elementGroupData.getDrawEdges())
            {
                drawMask |= GLSimplex::ElementEdges;
            }
            if (this->elementGroupData.getDrawNodes())
            {
                drawMask |= GLSimplex::ElementNodes;
            }
            break;
        }
    }
    point.setDrawType(drawMask);
    point.setColor(this->color);
    point.paint();
}

void GLElement::drawLayeredBeamSection(const std::vector<RR3Vector> &nodes,
                                      const std::vector<double> &textureCoordinates,
                                      const QColor &color, int drawMask)
{
    if (this->getType() != R_ELEMENT_BEAM1 || nodes.size() != 2 || !this->pModel)
        return;
    const auto &setup = this->pModel->getProblemSetup().getStructuralPiezoLayeredSetup();
    if (!setup.enabled || setup.family != RStructuralPiezoLayeredModelFamily::PlanarBeam)
        return;
    const uint physicalId = this->pModel->getElementPhysicalId(this->elementID);
    const auto member = std::find_if(setup.members.begin(), setup.members.end(),
        [physicalId](const auto &candidate) { return candidate.physicalElementId == physicalId; });
    if (member == setup.members.end())
        return;

    // Display section dimensions exactly as saved. Only endpoint translations
    // are available in this rendering path; the material frame stays fixed.
    const RR3Vector ey(setup.frame.ey[0], setup.frame.ey[1], setup.frame.ey[2]);
    const RR3Vector ez(setup.frame.ez[0], setup.frame.ez[1], setup.frame.ez[2]);
    const int faces[6][4] = {{0,3,2,1}, {4,5,6,7}, {0,1,5,4},
                             {1,2,6,5}, {2,3,7,6}, {3,0,4,7}};
    for (const auto &layer : member->layers)
    {
        if (!std::isfinite(layer.width) || !std::isfinite(layer.lowerZ)
            || !std::isfinite(layer.upperZ) || layer.width <= 0 || layer.upperZ <= layer.lowerZ)
            continue;
        bool validCoverage = true;
        for (double value : layer.coverage)
            validCoverage = validCoverage && std::isfinite(value) && value >= -1 && value <= 1;
        if (!validCoverage || layer.coverage[0] >= layer.coverage[1]
            || layer.coverage[2] >= layer.coverage[3])
            continue;
        std::vector<RR3Vector> corners(8);
        double fractions[8];
        for (int end = 0; end < 2; ++end)
        {
            const double fraction = (layer.coverage[end] + 1.0) / 2.0;
            RR3Vector center;
            for (uint axis = 0; axis < 3; ++axis)
                center[axis] = nodes[0][axis]*(1.0-fraction) + nodes[1][axis]*fraction;
            for (int corner = 0; corner < 4; ++corner)
            {
                const double y = layer.width * layer.coverage[2 + (corner == 1 || corner == 2)] / 2.0;
                const double z = corner < 2 ? layer.lowerZ : layer.upperZ;
                for (uint axis = 0; axis < 3; ++axis)
                    corners[4*end + corner][axis] = center[axis] + ey[axis]*y + ez[axis]*z;
                fractions[4*end + corner] = fraction;
            }
        }
        const bool highlighted = !layer.portId.isEmpty()
            && layer.portId == this->getGLWidget()->getHighlightedPiezoPort();
        const QColor layerColor = highlighted ? this->getGLWidget()->palette().color(QPalette::Highlight)
            : layer.portId.isEmpty() ? color : QColor(190,145,67);
        for (const auto &face : faces)
        {
            std::vector<RR3Vector> faceNodes;
            std::vector<double> faceTexture;
            for (int index : face)
            {
                faceNodes.push_back(corners[index]);
                if (!highlighted && textureCoordinates.size() == 2)
                    faceTexture.push_back(textureCoordinates[0]*(1.0-fractions[index])
                                          + textureCoordinates[1]*fractions[index]);
            }
            GLSimplexPolygon polygon(this->getGLWidget(), faceNodes, 0.0);
            polygon.setTwoSidedFace(true);
            polygon.setDrawType(drawMask & (GLSimplex::Normal | GLSimplex::Wired | GLSimplex::ElementEdges));
            polygon.setColor(layerColor);
            if (!faceTexture.empty())
                polygon.setNodeTextureCoordinates(faceTexture);
            polygon.paint();
        }
    }
}

void GLElement::drawLine()
{
    RNode node1 = this->pModel->getNode(this->getNodeId(0));
    RNode node2 = this->pModel->getNode(this->getNodeId(1));

    std::vector<RR3Vector> displacementValues;
    bool validDisplacementValues = (this->pDisplacementVariable != 0);
    if (validDisplacementValues)
    {
        this->findDisplacementNodeValues(this->elementID,*this->pDisplacementVariable,displacementValues);
        this->applyDisplayDisplacementMultiplier(displacementValues);
    }

    if (validDisplacementValues && displacementValues.size() == this->size())
    {
        node1.move(displacementValues[0]);
        node2.move(displacementValues[1]);
    }

    std::vector<RR3Vector> nodes;
    nodes.push_back(node1.toVector());
    nodes.push_back(node2.toVector());

    GLSimplexSegment segment(this->getGLWidget(),nodes,this->lineCrossArea);

    int drawMask = 0;

    switch (this->getDrawMode())
    {
        case GL_ELEMENT_DRAW_TEXT:
            if (this->elementGroupData.getDrawNodeNumbers())
            {
                drawMask |= GLSimplex::NodeIds;
                segment.setNodeIds(this->nodeIDs);
            }
            if (this->elementGroupData.getDrawElementNumbers())
            {
                drawMask |= GLSimplex::ElementId;
                segment.setId(this->getElementID());
            }
            break;
        case GL_ELEMENT_DRAW_NORMAL:
        default:
        {
            if (this->pScalarVariable != 0)
            {
                std::vector<double> scalarValues;
                this->findScalarNodeValues(this->elementID,*this->pScalarVariable,scalarValues);
                segment.setNodeTextureCoordinates(scalarValues);
            }
            if (this->elementGroupData.getDrawWire())
            {
                drawMask |= GLSimplex::Wired;
            }
            else
            {
                drawMask |= GLSimplex::Normal;
            }
            if (this->elementGroupData.getDrawEdges())
            {
                drawMask |= GLSimplex::ElementEdges;
            }
            if (this->elementGroupData.getDrawNodes())
            {
                drawMask |= GLSimplex::ElementNodes;
            }
            break;
        }
    }
    if (this->getDrawMode() == GL_ELEMENT_DRAW_NORMAL)
    {
        std::vector<double> textureCoordinates;
        if (this->pScalarVariable)
            this->findScalarNodeValues(this->elementID, *this->pScalarVariable, textureCoordinates);
        this->drawLayeredBeamSection(nodes, textureCoordinates, this->color, drawMask);
    }
    segment.setDrawType(drawMask);
    segment.setColor(this->color);
    segment.paint();
}

void GLElement::drawQuadraticSurface(const GLElementPrecomputedData &data)
{
    // The interpolation triangles use every native sample. Their interior
    // diagonals are not element edges and must be omitted from the wire view.
    const bool quad = data.type == R_ELEMENT_QUAD2;
    int mask = data.drawMask;
    if (this->getDrawMode() == GL_ELEMENT_DRAW_TEXT)
    {
        mask = 0;
        if (this->elementGroupData.getDrawNodeNumbers()) mask |= GLSimplex::NodeIds;
        if (this->elementGroupData.getDrawElementNumbers()) mask |= GLSimplex::ElementId;
    }
    if (mask & GLSimplex::Normal)
    {
        static constexpr uint triangleFaces[][3] = {{0,3,5},{3,1,4},{5,4,2},{3,4,5}};
        static constexpr uint quadFaces[][3] = {{0,4,8},{0,8,7},{4,1,5},{4,5,8},
                                                {8,5,2},{8,2,6},{7,8,6},{7,6,3}};
        const std::span<const uint[3]> faces = quad ? std::span<const uint[3]>(quadFaces)
                                                    : std::span<const uint[3]>(triangleFaces);
        for (const auto &face : faces)
        {
            GLSimplexPolygon polygon(getGLWidget(),
                {data.nodes[face[0]],data.nodes[face[1]],data.nodes[face[2]]},0.0);
            polygon.setTwoSidedFace(data.twoSidedFace);
            polygon.setColor(data.color);
            if (data.textureCoords.size() == data.nodes.size())
                polygon.setNodeTextureCoordinates({data.textureCoords[face[0]],data.textureCoords[face[1]],
                                                   data.textureCoords[face[2]]});
            polygon.setDrawType(GLSimplex::Normal);
            polygon.paint();
        }
        mask &= ~GLSimplex::Normal;
    }
    if (!mask) return;
    if (quad && (mask & (GLSimplex::ElementNodes | GLSimplex::NodeIds)))
    {
        GLSimplexPoint center(getGLWidget(),{data.nodes[8]},0.0);
        center.setNodeIds({this->getNodeId(8)});
        center.setColor(data.color);
        center.setDrawType(mask & (GLSimplex::ElementNodes | GLSimplex::NodeIds));
        center.paint();
    }
    static constexpr uint triangleBoundary[] = {0,3,1,4,2,5};
    static constexpr uint quadBoundary[] = {0,4,1,5,2,6,3,7};
    const std::span<const uint> boundary = quad ? std::span<const uint>(quadBoundary)
                                                : std::span<const uint>(triangleBoundary);
    std::vector<RR3Vector> points;
    std::vector<uint> ids;
    for (uint slot : boundary)
    {
        points.push_back(data.nodes[slot]);
        if (mask & GLSimplex::NodeIds) ids.push_back(this->getNodeId(slot));
    }
    GLSimplexPolygon outline(getGLWidget(),points,0.0);
    outline.setColor(data.color);
    outline.setId(this->getElementID());
    outline.setNodeIds(ids);
    outline.setDrawType(mask);
    outline.paint();
}

void GLElement::drawTriangle()
{
    RNode node1 = this->pModel->getNode(this->getNodeId(0));
    RNode node2 = this->pModel->getNode(this->getNodeId(1));
    RNode node3 = this->pModel->getNode(this->getNodeId(2));

    std::vector<RR3Vector> displacementValues;
    bool validDisplacementValues = (this->pDisplacementVariable != 0);
    if (validDisplacementValues)
    {
        this->findDisplacementNodeValues(this->elementID,*this->pDisplacementVariable,displacementValues);
        this->applyDisplayDisplacementMultiplier(displacementValues);
    }

    if (validDisplacementValues && displacementValues.size() == this->size())
    {
        node1.move(displacementValues[0]);
        node2.move(displacementValues[1]);
        node3.move(displacementValues[2]);
    }

    std::vector<RR3Vector> nodes;
    nodes.push_back(node1.toVector());
    nodes.push_back(node2.toVector());
    nodes.push_back(node3.toVector());

    GLSimplexPolygon polygon(this->getGLWidget(),nodes,this->surfaceThickness);
    polygon.setTwoSidedFace(this->twoSidedFace);

    int drawMask = 0;

    switch (this->getDrawMode())
    {
        case GL_ELEMENT_DRAW_TEXT:
            if (this->elementGroupData.getDrawNodeNumbers())
            {
                drawMask |= GLSimplex::NodeIds;
                polygon.setNodeIds(this->nodeIDs);
            }
            if (this->elementGroupData.getDrawElementNumbers())
            {
                drawMask |= GLSimplex::ElementId;
                polygon.setId(this->getElementID());
            }
            break;
        case GL_ELEMENT_DRAW_NORMAL:
        default:
        {
            if (this->pScalarVariable != 0)
            {
                std::vector<double> scalarValues;
                this->findScalarNodeValues(this->elementID,*this->pScalarVariable,scalarValues);
                polygon.setNodeTextureCoordinates(scalarValues);
            }
            if (this->elementGroupData.getDrawWire())
            {
                drawMask |= GLSimplex::Wired;
            }
            else
            {
                drawMask |= GLSimplex::Normal;
            }
            if (this->elementGroupData.getDrawEdges())
            {
                drawMask |= GLSimplex::ElementEdges;
            }
            if (this->elementGroupData.getDrawNodes())
            {
                drawMask |= GLSimplex::ElementNodes;
            }
            break;
        }
    }
    polygon.setDrawType(drawMask);
    polygon.setColor(this->color);
    polygon.paint();
}

void GLElement::drawQuadrilateral()
{
    RNode node1 = this->pModel->getNode(this->getNodeId(0));
    RNode node2 = this->pModel->getNode(this->getNodeId(1));
    RNode node3 = this->pModel->getNode(this->getNodeId(2));
    RNode node4 = this->pModel->getNode(this->getNodeId(3));

    std::vector<RR3Vector> displacementValues;
    bool validDisplacementValues = (this->pDisplacementVariable != 0);
    if (validDisplacementValues)
    {
        this->findDisplacementNodeValues(this->elementID,*this->pDisplacementVariable,displacementValues);
        this->applyDisplayDisplacementMultiplier(displacementValues);
    }

    if (validDisplacementValues && displacementValues.size() == this->size())
    {
        node1.move(displacementValues[0]);
        node2.move(displacementValues[1]);
        node3.move(displacementValues[2]);
        node4.move(displacementValues[3]);
    }

    std::vector<RR3Vector> nodes;
    nodes.push_back(node1.toVector());
    nodes.push_back(node2.toVector());
    nodes.push_back(node3.toVector());
    nodes.push_back(node4.toVector());

    GLSimplexPolygon polygon(this->getGLWidget(),nodes,this->surfaceThickness);
    polygon.setTwoSidedFace(this->twoSidedFace);

    int drawMask = 0;

    switch (this->getDrawMode())
    {
        case GL_ELEMENT_DRAW_TEXT:
            if (this->elementGroupData.getDrawNodeNumbers())
            {
                drawMask |= GLSimplex::NodeIds;
                polygon.setNodeIds(this->nodeIDs);
            }
            if (this->elementGroupData.getDrawElementNumbers())
            {
                drawMask |= GLSimplex::ElementId;
                polygon.setId(this->getElementID());
            }
            break;
        case GL_ELEMENT_DRAW_NORMAL:
        default:
        {
            if (this->pScalarVariable != 0)
            {
                std::vector<double> scalarValues;
                this->findScalarNodeValues(this->elementID,*this->pScalarVariable,scalarValues);
                polygon.setNodeTextureCoordinates(scalarValues);
            }
            if (this->elementGroupData.getDrawWire())
            {
                drawMask |= GLSimplex::Wired;
            }
            else
            {
                drawMask |= GLSimplex::Normal;
            }
            if (this->elementGroupData.getDrawEdges())
            {
                drawMask |= GLSimplex::ElementEdges;
            }
            if (this->elementGroupData.getDrawNodes())
            {
                drawMask |= GLSimplex::ElementNodes;
            }
            break;
        }
    }
    polygon.setDrawType(drawMask);
    polygon.setColor(this->color);
    polygon.paint();
}

void GLElement::drawTetrahedra()
{
    RNode node1 = this->pModel->getNode(this->getNodeId(0));
    RNode node2 = this->pModel->getNode(this->getNodeId(1));
    RNode node3 = this->pModel->getNode(this->getNodeId(2));
    RNode node4 = this->pModel->getNode(this->getNodeId(3));

    std::vector<RR3Vector> displacementValues;
    bool validDisplacementValues = (this->pDisplacementVariable != 0);
    if (validDisplacementValues)
    {
        this->findDisplacementNodeValues(this->elementID,*this->pDisplacementVariable,displacementValues);
        this->applyDisplayDisplacementMultiplier(displacementValues);
    }

    if (validDisplacementValues && displacementValues.size() == this->size())
    {
        node1.move(displacementValues[0]);
        node2.move(displacementValues[1]);
        node3.move(displacementValues[2]);
        node4.move(displacementValues[3]);
    }

    std::vector<RR3Vector> nodes;
    nodes.push_back(node1.toVector());
    nodes.push_back(node2.toVector());
    nodes.push_back(node3.toVector());
    nodes.push_back(node4.toVector());

    GLSimplexTetrahedra tetrahedra(this->getGLWidget(),nodes);
    std::vector<bool> edgeNodes(this->size());
    for (uint i=0;i<this->size();i++)
    {
        edgeNodes[i] = this->pModel->nodeIsOnEdge(this->getNodeId(i));
    }
    tetrahedra.setEdgeNodes(edgeNodes);

    int drawMask = 0;

    switch (this->getDrawMode())
    {
        case GL_ELEMENT_DRAW_TEXT:
            if (this->elementGroupData.getDrawNodeNumbers())
            {
                drawMask |= GLSimplex::NodeIds;
                tetrahedra.setNodeIds(this->nodeIDs);
            }
            if (this->elementGroupData.getDrawElementNumbers())
            {
                drawMask |= GLSimplex::ElementId;
                tetrahedra.setId(this->getElementID());
            }
            break;
        case GL_ELEMENT_DRAW_NORMAL:
        default:
        {
            if (this->pScalarVariable != 0)
            {
                std::vector<double> scalarValues;
                this->findScalarNodeValues(this->elementID,*this->pScalarVariable,scalarValues);
                tetrahedra.setNodeTextureCoordinates(scalarValues);
            }
            if (this->elementGroupData.getDrawWire())
            {
                drawMask |= GLSimplex::Wired;
            }
            else
            {
                drawMask |= GLSimplex::Normal;
            }
            if (this->elementGroupData.getDrawEdges())
            {
                drawMask |= GLSimplex::ElementEdges;
            }
            if (this->elementGroupData.getDrawNodes())
            {
                drawMask |= GLSimplex::ElementNodes;
            }
            break;
        }
    }
    tetrahedra.setDrawType(drawMask);
    tetrahedra.setColor(this->color);
    tetrahedra.paint();
}
