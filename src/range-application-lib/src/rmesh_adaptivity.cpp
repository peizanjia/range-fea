#include "rmesh_adaptivity.h"
#include "rmesh_sensitivity.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <set>
#include <limits>
#include <stdexcept>

namespace
{
using Edge = std::pair<uint,uint>;
using Vector = std::array<double,2>;
using Mask = std::array<bool,2>;
Edge edge(uint a,uint b) { return std::minmax(a,b); }
[[noreturn]] void fail(const QString &message) { throw std::runtime_error(message.toStdString()); }

double property(const RMaterial &material,RMaterialProperty::Type type)
{
    const uint id=material.findPosition(type);
    return id<material.size() ? material.get(id).getValue(0) : 0.0;
}

Vector force(const RElementGroup &group)
{
    Vector value{{0.0,0.0}};
    if (!group.hasBoundaryCondition(R_BOUNDARY_CONDITION_FORCE)) return value;
    const auto &condition=group.getBoundaryCondition(R_BOUNDARY_CONDITION_FORCE);
    for (uint j=0;j<condition.size();++j)
    {
        const auto &c=condition.getComponent(j);
        if (!c.getEnabled()) continue;
        if (c.getType()==R_VARIABLE_FORCE_X) value[0]=c.getValue(0);
        if (c.getType()==R_VARIABLE_FORCE_Y) value[1]=c.getValue(0);
    }
    return value;
}

Mask constraints(const RElementGroup &group)
{
    Mask mask{{false,false}};
    if (!group.hasBoundaryCondition(R_BOUNDARY_CONDITION_DISPLACEMENT)) return mask;
    const auto &condition=group.getBoundaryCondition(R_BOUNDARY_CONDITION_DISPLACEMENT);
    for (uint j=0;j<condition.size();++j)
    {
        const auto &c=condition.getComponent(j);
        if (!c.getEnabled()) continue;
        if (c.getType()==R_VARIABLE_DISPLACEMENT_X) mask[0]=true;
        if (c.getType()==R_VARIABLE_DISPLACEMENT_Y) mask[1]=true;
    }
    return mask;
}

void constrain(Mask &target,const Mask &mask)
{
    for (uint axis=0;axis<2;++axis) target[axis]=target[axis] || mask[axis];
}

const RVariable &displacements(const RModel &model)
{
    const uint id=model.findVariable(R_VARIABLE_DISPLACEMENT);
    if (id==RConstants::eod) fail("The adaptive estimator requires a solved nodal displacement result.");
    const auto &value=model.getVariable(id);
    if (value.getApplyType()!=R_VARIABLE_APPLY_NODE || value.getNVectors()!=3 || value.getNValues()!=model.getNNodes())
        fail("The adaptive estimator requires complete nodal XYZ displacements.");
    for (uint axis=0;axis<3;++axis)
    {
        if (value[axis].size()!=model.getNNodes()) fail("Displacement component size does not match the mesh.");
        for (uint n=0;n<model.getNNodes();++n)
            if (!std::isfinite(value.getValue(axis,n))) fail("Displacements contain a nonfinite value.");
    }
    return value;
}

struct Cell
{
    uint element=0;
    double stiffness=0.0;
    double indicator=0.0;
    std::array<double,3> resultant{{0.0,0.0,0.0}}; // Nxx, Nyy, Nxy, in N/m.
};
struct Side
{
    size_t cell=0;
    Vector normal{{0.0,0.0}};
};
struct Face
{
    double length=0.0;
    std::vector<Side> sides;
    Vector load{{0.0,0.0}}; // Force per original segment divided by its length.
    Mask fixed{{false,false}};
};

Vector traction(const Cell &cell,const Vector &normal)
{
    return {{cell.resultant[0]*normal[0]+cell.resultant[2]*normal[1],
             cell.resultant[2]*normal[0]+cell.resultant[1]*normal[1]}};
}
double squared(const Vector &value) { return value[0]*value[0]+value[1]*value[1]; }

// Differentiate the actual mapped TRI2 or QUAD1 FE field, including the
// geometry-Hessian correction needed for nonaffine isoparametric maps.
using Tensor = std::array<std::array<double,2>,2>;
struct MappedCell
{
    Cell cell;
    std::array<uint,6> nodes;
    bool quad=false;
    uint nodeCount=6;
    double mu,lambda,thickness;
    Mask fixed;
};
struct Recovery
{
    double det;
    std::array<double,3> stress;
    Vector divergence;
    double energy;
};
Recovery recover(const RModel &m,const RVariable &u,const MappedCell &c,double r,double s)
{
    const double l=1-r-s;
    std::array<Vector,6> d{{{{1-4*l,1-4*l}},{{4*r-1,0}},{{0,4*s-1}},
                           {{4*(l-r),-4*r}},{{4*s,4*r}},{{-4*s,4*(l-s)}}}};
    // Natural-coordinate Hessians, in rr,rs,ss ordering.
    double h[6][3]={{4,4,4},{4,0,0},{0,0,4},{-8,-4,0},{0,4,0},{0,-4,-8}};
    if (c.quad)
    {
        d={{{{s-1,r-1}},{{1-s,-r}},{{s,r}},{{-s,1-r}},{{0,0}},{{0,0}}}};
        for (uint k=0;k<4;++k)
        {
            h[k][0]=h[k][2]=0;
            h[k][1]=(k==0 || k==2) ? 1 : -1;
        }
    }
    Tensor J{},gradNatural{};
    std::array<Tensor,2> mapH{},uH{};
    const auto &origin=m.getNode(c.nodes[0]);
    for (uint k=0;k<c.nodeCount;++k)
    {
        const auto &n=m.getNode(c.nodes[k]);
        const Vector x{{n.getX()-origin.getX(),n.getY()-origin.getY()}};
        const Vector v{{u.getValue(0,c.nodes[k])-u.getValue(0,c.nodes[0]),
                        u.getValue(1,c.nodes[k])-u.getValue(1,c.nodes[0])}};
        for (uint a=0;a<2;++a)
            for (uint b=0;b<2;++b)
            {
                J[a][b]+=x[a]*d[k][b]; gradNatural[a][b]+=v[a]*d[k][b];
                for (uint z=0;z<2;++z)
                {
                    const double second=h[k][b==0 ? (z==0 ? 0 : 1) : (z==0 ? 1 : 2)];
                    mapH[a][b][z]+=x[a]*second; uH[a][b][z]+=v[a]*second;
                }
            }
    }
    const double det=J[0][0]*J[1][1]-J[0][1]*J[1][0];
    if (!std::isfinite(det) || det==0) fail("An isoparametric recovery Jacobian is singular or nonfinite.");
    const Tensor inv{{{{J[1][1]/det,-J[0][1]/det}},{{-J[1][0]/det,J[0][0]/det}}}};
    Tensor gradient{};
    for (uint a=0;a<2;++a) for (uint b=0;b<2;++b)
        for (uint z=0;z<2;++z) gradient[a][b]+=gradNatural[a][z]*inv[z][b];
    std::array<Tensor,2> physicalH{};
    for (uint a=0;a<2;++a) for (uint b=0;b<2;++b) for (uint z=0;z<2;++z)
    {
        // H_ref(u) = J^T H_phys(u) J + grad_phys(u) . H_ref(x).
        double corrected=uH[a][b][z],scale=std::abs(corrected);
        for (uint v=0;v<2;++v)
        {
            const double term=gradient[a][v]*mapH[v][b][z];
            corrected-=term; scale+=std::abs(term);
        }
        // Exact affine physical fields cancel the map-Hessian term. Avoid
        // turning cancellation at machine precision into a volume residual.
        if (std::abs(corrected)<=64*std::numeric_limits<double>::epsilon()*scale) corrected=0;
        for (uint i=0;i<2;++i) for (uint j=0;j<2;++j)
            physicalH[a][i][j]+=inv[b][i]*corrected*inv[z][j];
    }
    const double ex=gradient[0][0],ey=gradient[1][1],gamma=gradient[0][1]+gradient[1][0];
    const double A=c.thickness*(2*c.mu+c.lambda),B=c.thickness*c.lambda,C=c.thickness*c.mu;
    Recovery out;
    out.det=det;
    out.stress={{A*ex+B*ey,B*ex+A*ey,C*gamma}};
    out.divergence={{A*physicalH[0][0][0]+C*physicalH[0][1][1]+(B+C)*physicalH[1][0][1],
                     C*physicalH[1][0][0]+A*physicalH[1][1][1]+(B+C)*physicalH[0][0][1]}};
    out.energy=(ex*out.stress[0]+ey*out.stress[1]+gamma*out.stress[2])/2;
    return out;
}
// Positive four-point Gauss rule on [0,1]; tensor product for QUAD1 and
// Duffy product for TRI2. Nonaffine-map residuals are rational, so this is numerical
// integration (guidance), not a certified estimator bound.
const double gaussX[4]={0.06943184420297371,0.33000947820757187,0.6699905217924281,0.9305681557970262};
const double gaussW[4]={0.17392742256872692,0.32607257743127307,0.32607257743127307,0.17392742256872692};
struct MappedSide { size_t cell; uint local; };
struct MappedFace
{
    std::vector<uint> nodes; // sorted endpoint IDs, then optional shared midside ID
    std::vector<MappedSide> sides;
    std::array<Vector,3> nodalLoad{};
    std::array<Vector,3> load{}; // P1 or P2 traction coefficients
    double length=0;
    Mask fixed{{false,false}};
    std::array<Mask,2> fixedHalves{{{{false,false}},{{false,false}}}};
};
std::array<double,3> edgeShape(double s,uint count)
{
    return count==2 ? std::array<double,3>{{1-s,s,0}} : std::array<double,3>{{(1-s)*(1-2*s),s*(2*s-1),4*s*(1-s)}};
}
Vector tangent(const RModel &m,const MappedFace &f,double s)
{
    Vector v{};
    const std::array<double,3> d=f.nodes.size()==2 ? std::array<double,3>{{-1,1,0}} : std::array<double,3>{{4*s-3,4*s-1,4-8*s}};
    const auto &origin=m.getNode(f.nodes[0]);
    for (uint k=1;k<f.nodes.size();++k)
    {
        const auto &n=m.getNode(f.nodes[k]);
        v[0]+=d[k]*(n.getX()-origin.getX()); v[1]+=d[k]*(n.getY()-origin.getY());
    }
    return v;
}
void mapped(const RModel &m,const RVariable &u,RMeshAdaptivity::Estimate &out,std::vector<Cell> &cells)
{
    std::vector<MappedCell> mappedCells;
    std::map<Edge,MappedFace> faces;
    for (uint g=0;g<m.getNSurfaces();++g)
    {
        const auto &surface=m.getSurface(g); const auto &mat=surface.getMaterial();
        const double E=property(mat,RMaterialProperty::ModulusOfElasiticity),nu=property(mat,RMaterialProperty::PoissonRatio);
        const double t=surface.getThickness(),mu=E/(2*(1+nu));
        const double lambda=surface.getStructuralFormulation()==RElementFormulation::PlaneStress ? E*nu/(1-nu*nu) : E*nu/((1+nu)*(1-2*nu));
        const double stiffness=t*std::min(2*mu,2*(mu+lambda));
        if (!(stiffness>0) || !std::isfinite(stiffness)) fail("The membrane stiffness must be finite and positive.");
        Vector body{};
        if (surface.hasEnvironmentCondition(R_ENVIRONMENT_CONDITION_G_ACCELERATION))
        {
            const auto &gravity=surface.getEnvironmentCondition(R_ENVIRONMENT_CONDITION_G_ACCELERATION);
            for (uint j=0;j<gravity.size();++j)
            {
                const auto &v=gravity.getComponent(j); if (!v.getEnabled()) continue;
                if (v.getType()==R_VARIABLE_G_ACCELERATION_X) body[0]=t*property(mat,RMaterialProperty::Density)*v.getValue(0);
                if (v.getType()==R_VARIABLE_G_ACCELERATION_Y) body[1]=t*property(mat,RMaterialProperty::Density)*v.getValue(0);
            }
        }
        for (uint j=0;j<surface.size();++j)
        {
            MappedCell c{}; c.cell.element=surface.get(j); c.cell.stiffness=stiffness;
            c.mu=mu; c.lambda=lambda; c.thickness=t; c.fixed=constraints(surface);
            const auto &el=m.getElement(c.cell.element);
            if (el.getType()!=R_ELEMENT_TRI2 && el.getType()!=R_ELEMENT_QUAD1)
                fail("Mapped recovery requires TRI2 or QUAD1 elements.");
            c.quad=el.getType()==R_ELEMENT_QUAD1; c.nodeCount=c.quad ? 4 : 6;
            for (uint k=0;k<c.nodeCount;++k) c.nodes[k]=el.getNodeId(k);
            // A safe geometric scale for curved cells: largest nodal distance.
            double h=0;
            for (uint a=0;a<c.nodeCount;++a) for (uint b=a+1;b<c.nodeCount;++b)
            {
                const auto &p=m.getNode(c.nodes[a]),&q=m.getNode(c.nodes[b]);
                h=std::max(h,std::hypot(p.getX()-q.getX(),p.getY()-q.getY()));
            }
            for (uint a=0;a<4;++a) for (uint b=0;b<4;++b)
            {
                const double r=gaussX[a],s=c.quad ? gaussX[b] : (1-r)*gaussX[b];
                const auto value=recover(m,u,c,r,s);
                const double weight=gaussW[a]*gaussW[b]*(c.quad ? 1 : 1-r)*std::abs(value.det);
                Vector residual{{value.divergence[0]+body[0],value.divergence[1]+body[1]}};
                for (uint axis=0;axis<2;++axis) if (c.fixed[axis]) residual[axis]=0;
                c.cell.indicator+=h*h*weight*squared(residual)/stiffness;
                if (!std::isfinite(value.energy) || value.energy<0) fail("Recovered isoparametric strain energy is invalid.");
                out.strainEnergy+=weight*value.energy;
            }
            const uint edgeCount=c.quad ? 4 : 3;
            for (uint k=0;k<edgeCount;++k)
            {
                const Edge key=edge(c.nodes[k],c.nodes[(k+1)%edgeCount]);
                auto &face=faces[key];
                if (!face.sides.empty() && !c.quad && face.nodes[2]!=c.nodes[3+k]) fail("Quadratic edges must share the same midside node.");
                face.nodes={key.first,key.second};
                if (!c.quad) face.nodes.push_back(c.nodes[3+k]);
                face.sides.push_back({mappedCells.size(),k});
                constrain(face.fixed,c.fixed);
            }
            mappedCells.push_back(c);
        }
    }
    // Map whole and half carriers to the face. Use actual solver equivalent
    // nodal forces, then their L2 Riesz representative on its P1 or P2 trace. In particular a TRUSS1 corner-only load is not uniform TRI2
    // traction. The native TRUSS2 FORCE normalization uses endpoint chord.
    std::map<Edge,Edge> carriers;
    for (const auto &entry:faces)
    {
        carriers[entry.first]=entry.first;
        if (entry.second.nodes.size()==3)
        {
            carriers[edge(entry.second.nodes[0],entry.second.nodes[2])]=entry.first;
            carriers[edge(entry.second.nodes[2],entry.second.nodes[1])]=entry.first;
        }
    }
    for (uint g=0;g<m.getNLines();++g)
    {
        const auto &line=m.getLine(g); const Vector load=force(line);
        for (uint j=0;j<line.size();++j)
        {
            const auto &el=m.getElement(line.get(j));
            const auto found=carriers.find(edge(el.getNodeId(0),el.getNodeId(1)));
            if (found==carriers.end()) fail("A line carrier does not match a surface edge.");
            auto &face=faces.at(found->second);
            const Mask lineFixed=constraints(line);
            const Edge lineEdge=edge(el.getNodeId(0),el.getNodeId(1));
            // Distributed restraints follow explicit carrier coverage. A
            // complete TRI2 edge needs all three matching TRUSS2 nodes; half
            // TRUSS1 carriers constrain only their own half of that trace.
            if (lineEdge==found->second)
            {
                if (face.nodes.size()==2 || (el.getType()==R_ELEMENT_TRUSS2
                    && el.getNodeId(2)==face.nodes[2]))
                {
                    constrain(face.fixedHalves[0],lineFixed);
                    constrain(face.fixedHalves[1],lineFixed);
                }
            }
            else if (face.nodes.size()==3)
            {
                if (lineEdge==edge(face.nodes[0],face.nodes[2])) constrain(face.fixedHalves[0],lineFixed);
                if (lineEdge==edge(face.nodes[2],face.nodes[1])) constrain(face.fixedHalves[1],lineFixed);
            }
            double chord=0; el.findLength(m.getNodes(),chord);
            if (!(chord>0)) fail("A line carrier has zero length.");
            for (uint q=0;q<RElement::getNIntegrationPoints(el.getType());++q)
            {
                const auto &shape=RElement::getShapeFunction(el.getType(),q);
                RRMatrix J,Rt;
                const double measure=el.findJacobian(m.getNodes(),q,J,Rt)*shape.getW()/chord;
                for (uint k=0;k<el.size();++k)
                {
                    const auto node=std::find(face.nodes.begin(),face.nodes.end(),el.getNodeId(k));
                    if (node==face.nodes.end()) fail("Unsupported carrier connectivity.");
                    for (uint axis=0;axis<2;++axis)
                        face.nodalLoad[size_t(node-face.nodes.begin())][axis]+=load[axis]*shape.getN()[k]*measure;
                }
            }
        }
    }
    // Refinement extends a point restraint only when one displacement-only
    // group contains the complete three-node trace of an exterior TRI2 edge.
    // Independent point groups (including two QUAD1 endpoints) retain their
    // node identities and must not erase a distributed traction residual.
    for (uint g=0;g<m.getNPoints();++g)
    {
        const auto &points=m.getPoint(g);
        if (!points.hasBoundaryCondition(R_BOUNDARY_CONDITION_DISPLACEMENT)
            || points.hasBoundaryCondition(R_BOUNDARY_CONDITION_FORCE)) continue;
        std::set<uint> nodes;
        for (uint j=0;j<points.size();++j) nodes.insert(m.getElement(points.get(j)).getNodeId(0));
        for (auto &entry:faces)
        {
            auto &f=entry.second;
            if (f.sides.size()!=1 || f.nodes.size()!=3) continue;
            if (std::all_of(f.nodes.begin(),f.nodes.end(),[&](uint n) { return nodes.count(n)!=0; }))
                constrain(f.fixed,constraints(points));
        }
    }
    for (auto &entry:faces)
    {
        auto &f=entry.second;
        const uint count=uint(f.nodes.size());
        double matrix[3][5]{};
        for (uint q=0;q<4;++q)
        {
            const auto N=edgeShape(gaussX[q],count); const auto v=tangent(m,f,gaussX[q]);
            const double w=gaussW[q]*std::hypot(v[0],v[1]); f.length+=w;
            for (uint a=0;a<count;++a) for (uint b=0;b<count;++b) matrix[a][b]+=w*N[a]*N[b];
        }
        for (uint a=0;a<count;++a) for (uint axis=0;axis<2;++axis) matrix[a][3+axis]=f.nodalLoad[a][axis];
        for (uint a=0;a<count;++a)
        {
            uint pivot=a; for (uint b=a+1;b<count;++b) if (std::abs(matrix[b][a])>std::abs(matrix[pivot][a])) pivot=b;
            for (uint k=0;k<5;++k) std::swap(matrix[a][k],matrix[pivot][k]);
            const double diagonal=matrix[a][a];
            if (!std::isfinite(diagonal) || diagonal==0) fail("Edge mass matrix is singular.");
            for (uint k=a;k<5;++k) matrix[a][k]/=diagonal;
            for (uint b=0;b<count;++b) if (b!=a)
            {
                const double scale=matrix[b][a]; for (uint k=a;k<5;++k) matrix[b][k]-=scale*matrix[a][k];
            }
        }
        for (uint a=0;a<count;++a) for (uint axis=0;axis<2;++axis) f.load[a][axis]=matrix[a][3+axis];
        const bool splitSupport=f.fixedHalves[0]!=f.fixedHalves[1];
        double integral=0;
        for (uint q=0;q<(splitSupport ? 8u : 4u);++q)
        {
            // Resolve a change in prescribed trace exactly at the midside
            // parameter rather than integrating through a mask discontinuity.
            const double s=splitSupport ? (gaussX[q%4]+q/4)/2 : gaussX[q];
            const double weight=splitSupport ? gaussW[q%4]/2 : gaussW[q];
            Mask fixed=f.fixed;
            constrain(fixed,f.fixedHalves[s<0.5 ? 0 : 1]);
            const auto v=tangent(m,f,s);
            const double length=std::hypot(v[0],v[1]);
            if (!(length>0)) fail("An edge tangent vanishes.");
            Vector residual{}; const auto N=edgeShape(s,count);
            for (const auto &side:f.sides)
            {
                const auto &c=mappedCells[side.cell];
                const bool forward=c.nodes[side.local]==f.nodes[0]; const double local=forward ? s : 1-s;
                const double r=c.quad ? (side.local==0 ? local : side.local==1 ? 1 : side.local==2 ? 1-local : 0)
                                      : (side.local==0 ? local : side.local==1 ? 1-local : 0);
                const double t=c.quad ? (side.local==0 ? 0 : side.local==1 ? local : side.local==2 ? 1 : 1-local)
                                      : (side.local==0 ? 0 : side.local==1 ? local : 1-local);
                const auto value=recover(m,u,c,r,t);
                // Both cells use one physical edge tangent. The orientation of
                // the local reference edge determines its outward normal.
                const double sign=(value.det>0 ? 1.0 : -1.0)*(forward ? 1.0 : -1.0);
                const Vector normal{{sign*v[1]/length,-sign*v[0]/length}};
                residual[0]+=value.stress[0]*normal[0]+value.stress[2]*normal[1];
                residual[1]+=value.stress[2]*normal[0]+value.stress[1]*normal[1];
            }
            if (f.sides.size()==1)
                for (uint k=0;k<count;++k) for (uint axis=0;axis<2;++axis) residual[axis]-=N[k]*f.load[k][axis];
            for (uint axis=0;axis<2;++axis) if (fixed[axis]) residual[axis]=0;
            integral+=weight*length*squared(residual);
        }
        double stiffness=0; for (const auto &side:f.sides) stiffness=std::max(stiffness,mappedCells[side.cell].cell.stiffness);
        for (const auto &side:f.sides) mappedCells[side.cell].cell.indicator+=f.length*integral/(stiffness*f.sides.size());
    }
    for (const auto &c:mappedCells) cells.push_back(c.cell);
}

}

QString RMeshAdaptivity::eligibility(const RModel &source)
{
    const QString error=RMeshSensitivity::eligibility(source);
    if (!error.isEmpty()) return error;
    // The common scope was checked above; supportsLocal() would repeat that
    // complete validation just to add the homogeneous surface restriction.
    for (uint g=0;g<source.getNPoints();++g)
    {
        const auto value=force(source.getPoint(g));
        if (value[0]!=0.0 || value[1]!=0.0)
            return "Adaptive residual estimation does not support nonzero point forces; use distributed boundary line forces.";
    }
    std::map<Edge,uint> incidence;
    RElementType surfaceType=R_ELEMENT_NONE;
    for (uint g=0;g<source.getNSurfaces();++g)
    {
        const auto &surface=source.getSurface(g);
        const auto &material=surface.getMaterial();
        const uint alpha=material.findPosition(RMaterialProperty::ThermalExpansionCoefficient);
        if (alpha<material.size())
        {
            const auto &table=material.get(alpha);
            if (table.empty()) return "Adaptive residual estimation requires a finite zero thermal-expansion coefficient or no thermal-expansion property.";
            for (uint j=0;j<table.size();++j)
                if (!std::isfinite(table.getKey(j)) || !std::isfinite(table.getValue(j)) || table.getValue(j)!=0.0)
                    return "Adaptive residual estimation supports mechanical strain only; nonzero thermal-expansion coefficients are unsupported.";
        }
        for (uint j=0;j<surface.size();++j)
        {
            const auto &el=source.getElement(surface.get(j));
            if (el.getType()!=R_ELEMENT_TRI1 && el.getType()!=R_ELEMENT_TRI2 && el.getType()!=R_ELEMENT_QUAD1)
                return "Adaptive residual estimation requires a homogeneous TRI1, TRI2 or QUAD1 plane stress or plane strain mesh.";
            if (surfaceType!=R_ELEMENT_NONE && surfaceType!=el.getType())
                return "Adaptive residual estimation does not support mixed surface families or orders.";
            surfaceType=el.getType();
            const uint edgeCount=el.getType()==R_ELEMENT_QUAD1 ? 4 : 3;
            for (uint k=0;k<edgeCount;++k)
            {
                ++incidence[edge(el.getNodeId(k),el.getNodeId((k+1)%edgeCount))];
                if (el.getType()==R_ELEMENT_TRI2)
                {
                    ++incidence[edge(el.getNodeId(k),el.getNodeId(k+3))];
                    ++incidence[edge(el.getNodeId(k+3),el.getNodeId((k+1)%3))];
                }
            }
        }
    }
    for (uint g=0;g<source.getNLines();++g)
    {
        const auto &line=source.getLine(g);
        const auto value=force(line);
        if (value[0]==0.0 && value[1]==0.0) continue;
        for (uint j=0;j<line.size();++j)
        {
            const auto &el=source.getElement(line.get(j));
            if (incidence[edge(el.getNodeId(0),el.getNodeId(1))]!=1)
                return "Adaptive residual estimation supports line forces on exterior boundary edges only.";
        }
    }
    return {};
}

RMeshAdaptivity::Estimate RMeshAdaptivity::estimate(const RModel &model,double markingFraction)
{
    const QString error=eligibility(model);
    if (!error.isEmpty()) fail(error);
    if (!std::isfinite(markingFraction) || markingFraction<=0.0 || markingFraction>1.0)
        fail("The Dörfler marking fraction must be finite and in (0,1].");
    const auto &u=displacements(model);
    Estimate result;
    std::vector<Cell> cells;
    std::map<Edge,Face> faces;
    if (model.getElement(model.getSurface(0).get(0)).getType()!=R_ELEMENT_TRI1)
        mapped(model,u,result,cells);
    else
    {
    for (uint g=0;g<model.getNSurfaces();++g)
    {
        const auto &surface=model.getSurface(g);
        const auto &material=surface.getMaterial();
        const double E=property(material,RMaterialProperty::ModulusOfElasiticity);
        const double nu=property(material,RMaterialProperty::PoissonRatio);
        const double t=surface.getThickness(),mu=E/(2.0*(1.0+nu));
        const double lambda=surface.getStructuralFormulation()==RElementFormulation::PlaneStress
            ? E*nu/(1.0-nu*nu) : E*nu/((1.0+nu)*(1.0-2.0*nu));
        // Coercivity in the symmetric-tensor norm, including auxetic materials.
        const double stiffness=t*std::min(2.0*mu,2.0*(mu+lambda));
        if (!(stiffness>0.0) || !std::isfinite(stiffness)) fail("The membrane stiffness is not finite and positive.");
        Vector body{{0.0,0.0}};
        if (surface.hasEnvironmentCondition(R_ENVIRONMENT_CONDITION_G_ACCELERATION))
        {
            const auto &gravity=surface.getEnvironmentCondition(R_ENVIRONMENT_CONDITION_G_ACCELERATION);
            const double density=property(material,RMaterialProperty::Density);
            for (uint j=0;j<gravity.size();++j)
            {
                const auto &c=gravity.getComponent(j);
                if (!c.getEnabled()) continue;
                if (c.getType()==R_VARIABLE_G_ACCELERATION_X) body[0]=t*density*c.getValue(0);
                if (c.getType()==R_VARIABLE_G_ACCELERATION_Y) body[1]=t*density*c.getValue(0);
            }
        }
        const Mask fixed=constraints(surface);
        // Residuals act on admissible displacement variations. A Cartesian
        // component prescribed over the whole surface has no such variation;
        // its body load is balanced by a reaction, not a discretization error.
        for (uint axis=0;axis<2;++axis) if (fixed[axis]) body[axis]=0.0;
        for (uint j=0;j<surface.size();++j)
        {
            const uint id=surface.get(j);
            const auto &el=model.getElement(id);
            const auto &a=model.getNode(el.getNodeId(0)),&b=model.getNode(el.getNodeId(1)),&c=model.getNode(el.getNodeId(2));
            const double det=(b.getX()-a.getX())*(c.getY()-a.getY())-(b.getY()-a.getY())*(c.getX()-a.getX());
            const double area=std::abs(det)/2.0;
            const std::array<double,3> dx{{(b.getY()-c.getY())/det,(c.getY()-a.getY())/det,(a.getY()-b.getY())/det}};
            const std::array<double,3> dy{{(c.getX()-b.getX())/det,(a.getX()-c.getX())/det,(b.getX()-a.getX())/det}};
            double ex=0.0,ey=0.0,gamma=0.0;
            // Subtract the first nodal displacement for translation robustness.
            for (uint k=1;k<3;++k)
            {
                const double ux=u.getValue(0,el.getNodeId(k))-u.getValue(0,el.getNodeId(0));
                const double uy=u.getValue(1,el.getNodeId(k))-u.getValue(1,el.getNodeId(0));
                ex+=dx[k]*ux; ey+=dy[k]*uy; gamma+=dy[k]*ux+dx[k]*uy;
            }
            Cell cell;
            cell.element=id; cell.stiffness=stiffness;
            cell.resultant={{t*((2.0*mu+lambda)*ex+lambda*ey),
                             t*(lambda*ex+(2.0*mu+lambda)*ey),t*mu*gamma}};
            const double energy=area*(ex*cell.resultant[0]+ey*cell.resultant[1]+gamma*cell.resultant[2])/2.0;
            if (!std::isfinite(energy) || energy<0.0) fail("Recovered elastic strain energy is not finite and nonnegative.");
            result.strainEnergy+=energy;
            double h=0.0;
            for (uint k=0;k<3;++k)
            {
                const uint n0=el.getNodeId(k),n1=el.getNodeId((k+1)%3);
                const auto &p=model.getNode(n0),&q=model.getNode(n1);
                const double vx=q.getX()-p.getX(),vy=q.getY()-p.getY(),length=std::hypot(vx,vy);
                h=std::max(h,length);
                auto &face=faces[edge(n0,n1)];
                face.length=length;
                const double sign=det>0.0 ? 1.0 : -1.0;
                face.sides.push_back({cells.size(),{{sign*vy/length,-sign*vx/length}}});
                constrain(face.fixed,fixed);
            }
            // Constant TRI3 stress has zero elementwise divergence.
            cell.indicator=h*h*area*squared(body)/stiffness;
            cells.push_back(cell);
        }
    }
    for (uint g=0;g<model.getNLines();++g)
    {
        const auto &line=model.getLine(g);
        const auto value=force(line);
        const auto fixed=constraints(line);
        for (uint j=0;j<line.size();++j)
        {
            const auto &el=model.getElement(line.get(j));
            auto &face=faces.at(edge(el.getNodeId(0),el.getNodeId(1)));
            for (uint axis=0;axis<2;++axis) face.load[axis]=value[axis]/face.length;
            constrain(face.fixed,fixed);
        }
    }
    for (const auto &entry:faces)
    {
        const auto &face=entry.second;
        auto &a=cells[face.sides[0].cell];
        auto residual=traction(a,face.sides[0].normal);
        if (face.sides.size()==2)
        {
            auto &b=cells[face.sides[1].cell];
            const auto other=traction(b,face.sides[1].normal);
            // Full-edge prescriptions from a line or either adjacent surface
            // also remove the corresponding interior test-function trace.
            // A jump in that component represents a Dirichlet reaction.
            for (uint axis=0;axis<2;++axis)
                residual[axis]=face.fixed[axis] ? 0.0 : residual[axis]+other[axis];
            const double contribution=face.length*face.length*squared(residual)/std::max(a.stiffness,b.stiffness);
            a.indicator+=contribution/2.0; b.indicator+=contribution/2.0;
        }
        else
        {
            // Only full edge constraints define Dirichlet boundary components.
            // An isolated constrained point must not erase a Neumann residual.
            for (uint axis=0;axis<2;++axis)
                residual[axis]=face.fixed[axis] ? 0.0 : residual[axis]-face.load[axis];
            a.indicator+=face.length*face.length*squared(residual)/a.stiffness;
        }
    }
    }
    for (const auto &cell:cells)
    {
        if (!std::isfinite(cell.indicator) || cell.indicator<0.0) fail("The residual indicator is not finite and nonnegative.");
        result.indicatorEnergy+=cell.indicator;
    }
    if (!std::isfinite(result.indicatorEnergy) || !std::isfinite(result.strainEnergy))
        fail("The accumulated estimator energy is not finite.");
    if (result.indicatorEnergy==0.0) return result;
    if (!(result.strainEnergy>0.0))
        fail("A nonzero equilibrium residual cannot be normalized by zero elastic strain energy.");
    result.relativeError=(std::sqrt(result.indicatorEnergy)/std::sqrt(result.strainEnergy))/std::sqrt(2.0);
    if (!std::isfinite(result.relativeError)) fail("The normalized residual indicator is not finite.");
    std::sort(cells.begin(),cells.end(),[](const Cell &a,const Cell &b) {
        return a.indicator==b.indicator ? a.element<b.element : a.indicator>b.indicator;
    });
    const double target=markingFraction*result.indicatorEnergy;
    double selected=0.0;
    for (const auto &cell:cells)
    {
        if (cell.indicator==0.0) break;
        result.markedElements.push_back(cell.element);
        selected+=cell.indicator;
        if (selected>=target) break;
    }
    return result;
}
