#include "planar_region.h"
#include "planar_gmsh.h"
#include <rplanar_triangle_geometry.h>

#include <rml_model.h>
#include <QTransform>
#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <limits>
#include <numeric>
#include <set>
#include <stdexcept>
#include <vector>

namespace
{
constexpr double tolerance = 1e-10;
constexpr size_t maxTriangles = 200000;
template<typename Map> QPainterPath mapPath(const QPainterPath &source,Map map)
{
    QPainterPath result; result.setFillRule(source.fillRule());
    const auto point=[&](int i) { const auto p=source.elementAt(i); return map(QPointF(p.x,p.y)); };
    for (int i=0;i<source.elementCount();++i)
    {
        const auto p=source.elementAt(i);
        if (p.isMoveTo()) result.moveTo(point(i));
        else if (p.isLineTo()) result.lineTo(point(i));
        else if (p.type == QPainterPath::CurveToElement && i+2<source.elementCount())
        { result.cubicTo(point(i),point(i+1),point(i+2)); i+=2; }
    }
    return result;
}
double minimumContourSpan(const QPainterPath &path)
{
    double minimum=std::numeric_limits<double>::max();
    double left=0,right=0,top=0,bottom=0;
    const auto finish=[&] {
        if (right>left) minimum=std::min(minimum,right-left);
        if (bottom>top) minimum=std::min(minimum,bottom-top);
    };
    for (int i=0;i<path.elementCount();++i)
    {
        const auto p=path.elementAt(i);
        if (p.isMoveTo()) { if (i) finish(); left=right=p.x; top=bottom=p.y; }
        else { left=std::min(left,p.x); right=std::max(right,p.x); top=std::min(top,p.y); bottom=std::max(bottom,p.y); }
    }
    finish(); return minimum;
}
enum class Operation { Unite, Intersect, Subtract };
using LinearEdge=std::pair<QPointF,QPointF>;
std::vector<LinearEdge> explicitEdges(const QPainterPath &path)
{
    std::vector<LinearEdge> edges;
    QPointF previous;
    for (int i=0;i<path.elementCount();++i)
    {
        const auto element=path.elementAt(i);
        const QPointF point(element.x,element.y);
        if (element.isLineTo() && point!=previous) edges.emplace_back(previous,point);
        previous=point;
    }
    return edges;
}
bool followsExplicitEdge(const QPointF &a,const QPointF &b,const std::vector<LinearEdge> &edges,double epsilon)
{
    for (const auto &edge : edges)
    {
        const QPointF direction=edge.second-edge.first;
        const double length=std::hypot(direction.x(),direction.y());
        if (length<=epsilon) continue;
        const auto onEdge=[&](const QPointF &point) {
            const QPointF delta=point-edge.first;
            const double t=QPointF::dotProduct(delta,direction)/(length*length);
            return t>=-epsilon/length && t<=1+epsilon/length &&
                std::abs(direction.x()*delta.y()-direction.y()*delta.x())<=epsilon*length;
        };
        if (onEdge(a) && onEdge(b)) return true;
    }
    return false;
}
QPainterPath preserveCurveOrigins(const QPainterPath &path,const std::vector<LinearEdge> &lines)
{
    QPainterPath result; result.setFillRule(path.fillRule());
    const QRectF bounds=path.boundingRect();
    const double epsilon=std::max(bounds.width(),bounds.height())*1e-10;
    const auto at=[&](int i) { const auto p=path.elementAt(i); return QPointF(p.x,p.y); };
    QPointF previous;
    for (int i=0;i<path.elementCount();++i)
    {
        const auto element=path.elementAt(i); const QPointF point=at(i);
        if (element.isMoveTo()) result.moveTo(point);
        else if (element.isLineTo())
        {
            if (followsExplicitEdge(previous,point,lines,epsilon)) result.lineTo(point);
            else
            {
                // Qt Boolean operations flatten curves. A collinear cubic
                // retains that provenance without changing the boundary chord.
                const QPointF third=(point-previous)/3;
                result.cubicTo(previous+third,previous+2*third,point);
            }
        }
        else if (element.type==QPainterPath::CurveToElement && i+2<path.elementCount())
        { result.cubicTo(point,at(i+1),at(i+2)); i+=2; }
        previous=at(i);
    }
    return result;
}
QPainterPath geometryPath(const QPainterPath &path)
{
    QPainterPath result; result.setFillRule(path.fillRule());
    const QRectF bounds=path.boundingRect();
    const double epsilon=std::max(bounds.width(),bounds.height())*1e-12;
    const auto at=[&](int i) { const auto p=path.elementAt(i); return QPointF(p.x,p.y); };
    QPointF previous;
    for (int i=0;i<path.elementCount();++i)
    {
        const auto element=path.elementAt(i); const QPointF point=at(i);
        if (element.isMoveTo()) result.moveTo(point);
        else if (element.isLineTo()) result.lineTo(point);
        else if (element.type==QPainterPath::CurveToElement && i+2<path.elementCount())
        {
            const QPointF second=at(i+1),end=at(i+2),third=(end-previous)/3;
            const QPointF firstError=point-(previous+third),secondError=second-(previous+2*third);
            // Provenance markers must not enter Qt's curve subdivision or
            // intersection routines. Keep their original commands separately
            // for edge classification while using identical straight geometry.
            if (std::hypot(firstError.x(),firstError.y())<=epsilon &&
                std::hypot(secondError.x(),secondError.y())<=epsilon) result.lineTo(end);
            else result.cubicTo(point,second,end);
            i+=2;
        }
        previous=at(i);
    }
    return result;
}
std::vector<QPointF> lineVertices(const QPainterPath &path)
{
    std::vector<QPointF> points;
    for (int i=0;i<path.elementCount();++i)
    {
        const auto point=path.elementAt(i);
        if (point.isMoveTo() || point.isLineTo()) points.emplace_back(point.x,point.y);
    }
    return points;
}
QPainterPath preserveLineVertices(const QPainterPath &source,const std::vector<QPointF> &vertices)
{
    QPainterPath result; result.setFillRule(source.fillRule());
    const QRectF bounds=source.boundingRect();
    const double epsilon=std::max(bounds.width(),bounds.height())*1e-10;
    const auto at=[&](int i) { const auto p=source.elementAt(i); return QPointF(p.x,p.y); };
    QPointF previous;
    for (int i=0;i<source.elementCount();++i)
    {
        const auto element=source.elementAt(i);
        const QPointF point=at(i);
        if (element.isMoveTo()) result.moveTo(point);
        else if (element.isLineTo())
        {
            const QPointF direction=point-previous;
            const double length=std::hypot(direction.x(),direction.y());
            if (length>epsilon)
            {
                std::vector<double> splits;
                for (const QPointF &vertex : vertices)
                {
                    const QPointF delta=vertex-previous;
                    const double t=QPointF::dotProduct(delta,direction)/(length*length);
                    const double distance=std::abs(direction.x()*delta.y()-direction.y()*delta.x())/length;
                    if (t>epsilon/length && t<1-epsilon/length && distance<=epsilon) splits.push_back(t);
                }
                std::sort(splits.begin(),splits.end());
                double last=-1;
                for (double t : splits)
                    if ((t-last)*length>epsilon) { result.lineTo(previous+t*direction); last=t; }
            }
            result.lineTo(point);
        }
        else if (element.type==QPainterPath::CurveToElement && i+2<source.elementCount())
        { result.cubicTo(point,at(i+1),at(i+2)); i+=2; }
        previous=at(i);
    }
    return result;
}
QPainterPath combine(const QPainterPath &left,const QPainterPath &right,Operation operation)
{
    if (left.isEmpty()) return operation == Operation::Unite ? right : QPainterPath();
    if (right.isEmpty()) return operation == Operation::Intersect ? QPainterPath() : left;
    const QRectF bounds=left.boundingRect().united(right.boundingRect());
    const double extent=std::max(bounds.width(),bounds.height());
    const double span=std::min(minimumContourSpan(left),minimumContourSpan(right));
    if (!std::isfinite(extent) || extent<=0 || !std::isfinite(span) || span<=0) return {};
    const double scale=std::min(1024/span,1e8/extent);
    const QPointF origin=bounds.topLeft();
    const auto normalized=[&](const QPainterPath &path) { return mapPath(path,[&](QPointF p) { return (p-origin)*scale; }); };
    const QPainterPath a=normalized(left),b=normalized(right);
    const QPainterPath geometryA=geometryPath(a),geometryB=geometryPath(b);
    QPainterPath result;
    if (operation == Operation::Unite) result=geometryA.united(geometryB);
    else if (operation == Operation::Intersect) result=geometryA.intersected(geometryB);
    else result=geometryA.subtracted(geometryB);
    auto vertices=lineVertices(a);
    const auto rightVertices=lineVertices(b); vertices.insert(vertices.end(),rightVertices.begin(),rightVertices.end());
    result=preserveLineVertices(result,vertices);
    auto lines=explicitEdges(a);
    const auto rightLines=explicitEdges(b); lines.insert(lines.end(),rightLines.begin(),rightLines.end());
    result=preserveCurveOrigins(result,lines);
    return mapPath(result,[&](QPointF p) { return origin+p/scale; });
}
struct Segment { QPointF a, b; size_t contour; bool curveDerived=false; };
using Triangle = std::array<uint,3>;
using Edge = std::pair<uint,uint>;
double cross(const QPointF &a, const QPointF &b) { return a.x()*b.y()-a.y()*b.x(); }
double area(const QPointF &a, const QPointF &b, const QPointF &c) { return cross(b-a,c-a); }
bool close(const QPointF &a, const QPointF &b)
{ return std::abs(a.x()-b.x()) <= tolerance && std::abs(a.y()-b.y()) <= tolerance; }
struct Mesh
{
    std::vector<QPointF> nodes;
    std::vector<Triangle> triangles;
    std::map<std::pair<qint64,qint64>,uint> nodeIds;
    uint node(const QPointF &point)
    {
        const qint64 x = std::llround(point.x()/tolerance);
        const qint64 y = std::llround(point.y()/tolerance);
        for (qint64 dx=-1;dx<=1;++dx) for (qint64 dy=-1;dy<=1;++dy)
        {
            auto found = nodeIds.find({x+dx,y+dy});
            if (found != nodeIds.end() && close(nodes[found->second],point)) return found->second;
        }
        const uint id = uint(nodes.size());
        nodes.push_back(point); nodeIds[{x,y}] = id; return id;
    }
    void triangle(const QPointF &a,const QPointF &b,const QPointF &c)
    {
        const double twiceArea = area(a,b,c);
        if (std::abs(twiceArea) <= tolerance*tolerance) return;
        if (triangles.size() >= maxTriangles) throw std::runtime_error("Region mesh is too complex.");
        Triangle triangle{{node(a),node(b),node(c)}};
        if (triangle[0] == triangle[1] || triangle[1] == triangle[2] || triangle[2] == triangle[0])
            throw std::runtime_error("Region contains features below the mesh precision.");
        if (twiceArea < 0) std::swap(triangle[1],triangle[2]);
        triangles.push_back(triangle);
    }
};
struct EdgeUse { uint a,b,triangle,count; };

double squaredLength(const QPointF &p) { return QPointF::dotProduct(p,p); }

// Error-free sums and FMA product residuals form nonoverlapping floating-point
// expansions. Only near-zero determinant filters need this exact fallback;
// unlike TetGen's predicates it has no mutable global initialization state.
using Expansion=std::vector<double>;
Expansion grow(const Expansion &values,double value)
{
    Expansion result; result.reserve(values.size()+1);
    for (double component : values)
    {
        const double sum=value+component,virtualComponent=sum-value;
        const double error=(value-(sum-virtualComponent))+(component-virtualComponent);
        if (error!=0) result.push_back(error);
        value=sum;
    }
    if (value!=0 || result.empty()) result.push_back(value);
    return result;
}
Expansion sum(Expansion left,const Expansion &right,double sign=1)
{ for (double component : right) left=grow(left,sign*component); return left; }
Expansion product(const Expansion &left,const Expansion &right)
{
    Expansion result;
    for (double a : left) for (double b : right)
    {
        const double high=a*b,low=std::fma(a,b,-high);
        result=grow(result,low); result=grow(result,high);
    }
    return result;
}
Expansion difference(double a,double b) { return grow(Expansion{a},-b); }
int sign(const Expansion &value)
{
    for (auto it=value.rbegin();it!=value.rend();++it)
        if (*it!=0) return *it>0 ? 1 : -1;
    return 0;
}
int orientation(const QPointF &a,const QPointF &b,const QPointF &c)
{
    const double left=(b.x()-a.x())*(c.y()-a.y()),right=(b.y()-a.y())*(c.x()-a.x());
    const double determinant=left-right;
    if (std::abs(determinant)>16*std::numeric_limits<double>::epsilon()*(std::abs(left)+std::abs(right)))
        return determinant>0 ? 1 : -1;
    return sign(sum(product(difference(b.x(),a.x()),difference(c.y(),a.y())),
                    product(difference(b.y(),a.y()),difference(c.x(),a.x())),-1));
}
int inCircle(const QPointF &a,const QPointF &b,const QPointF &c,const QPointF &p)
{
    const double ax=a.x()-p.x(),ay=a.y()-p.y(),bx=b.x()-p.x(),by=b.y()-p.y(),cx=c.x()-p.x(),cy=c.y()-p.y();
    const double aa=ax*ax+ay*ay,bb=bx*bx+by*by,cc=cx*cx+cy*cy;
    const double determinant=aa*(bx*cy-by*cx)+bb*(cx*ay-cy*ax)+cc*(ax*by-ay*bx);
    const double permanent=aa*(std::abs(bx*cy)+std::abs(by*cx))+bb*(std::abs(cx*ay)+std::abs(cy*ax))
                          +cc*(std::abs(ax*by)+std::abs(ay*bx));
    if (std::abs(determinant)>64*std::numeric_limits<double>::epsilon()*permanent)
        return determinant>0 ? 1 : -1;
    const auto adx=difference(a.x(),p.x()),ady=difference(a.y(),p.y());
    const auto bdx=difference(b.x(),p.x()),bdy=difference(b.y(),p.y());
    const auto cdx=difference(c.x(),p.x()),cdy=difference(c.y(),p.y());
    const auto lift=[](const Expansion &x,const Expansion &y) { return sum(product(x,x),product(y,y)); };
    const auto determinant2=[](const Expansion &x,const Expansion &y,const Expansion &u,const Expansion &v) {
        return sum(product(x,v),product(y,u),-1);
    };
    return sign(sum(sum(product(lift(adx,ady),determinant2(bdx,bdy,cdx,cdy)),
                        product(lift(bdx,bdy),determinant2(cdx,cdy,adx,ady))),
                    product(lift(cdx,cdy),determinant2(adx,ady,bdx,bdy))));
}
std::vector<Triangle> delaunay(const std::vector<QPointF> &input)
{
    if (input.size()<3) throw std::runtime_error("Region has too few mesh sites.");
    std::vector<QPointF> sites(input);
    const uint count=uint(sites.size());
    // All domain sites are normalized to [0,1]^2. Distant enclosing vertices
    // are removed after insertion; exact predicates protect the large scale gap.
    sites.push_back({-1024,-1024}); sites.push_back({1025,-1024}); sites.push_back({0.5,1025});
    std::vector<Triangle> triangles{{{count,count+1,count+2}}};
    std::vector<uint> order(count); std::iota(order.begin(),order.end(),0);
    std::sort(order.begin(),order.end(),[&](uint a,uint b) {
        if (sites[a].x()!=sites[b].x()) return sites[a].x()<sites[b].x();
        if (sites[a].y()!=sites[b].y()) return sites[a].y()<sites[b].y();
        return a<b;
    });
    size_t inserted=0;
    for (uint point : order)
    {
        struct Boundary { uint a,b,count; };
        std::map<Edge,Boundary> boundary;
        std::vector<Triangle> retained; retained.reserve(triangles.size()+2);
        bool removed=false;
        for (const auto &triangle : triangles)
        {
            if (inCircle(sites[triangle[0]],sites[triangle[1]],sites[triangle[2]],sites[point])<=0)
            { retained.push_back(triangle); continue; }
            removed=true;
            for (uint edge=0;edge<3;++edge)
            {
                const uint a=triangle[edge],b=triangle[(edge+1)%3];
                const auto added=boundary.emplace(std::minmax(a,b),Boundary{a,b,1});
                if (!added.second && (++added.first->second.count>2 || added.first->second.a==a))
                    throw std::runtime_error("Region Delaunay cavity is nonmanifold.");
            }
        }
        if (!removed) throw std::runtime_error("Region mesh site could not be inserted.");
        for (const auto &entry : boundary)
        {
            const auto &edge=entry.second;
            if (edge.count!=1) continue;
            const int direction=orientation(sites[edge.a],sites[edge.b],sites[point]);
            if (!direction) continue;
            if (direction<0) throw std::runtime_error("Region Delaunay cavity orientation is invalid.");
            retained.push_back({{edge.a,edge.b,point}});
        }
        ++inserted;
        if (retained.size()>2*inserted+1)
            throw std::runtime_error("Region Delaunay triangulation exceeds its planar graph bound.");
        triangles.swap(retained);
    }
    triangles.erase(std::remove_if(triangles.begin(),triangles.end(),[&](const Triangle &triangle) {
        return triangle[0]>=count || triangle[1]>=count || triangle[2]>=count;
    }),triangles.end());
    return triangles;
}
double minimumAngle(const Mesh &mesh,const Triangle &triangle)
{
    double minimum=180;
    for (int i=0;i<3;++i)
    {
        const QPointF a=mesh.nodes[triangle[(i+1)%3]]-mesh.nodes[triangle[i]];
        const QPointF b=mesh.nodes[triangle[(i+2)%3]]-mesh.nodes[triangle[i]];
        minimum=std::min(minimum,std::atan2(std::abs(cross(a,b)),QPointF::dotProduct(a,b))*180/std::acos(-1.0));
    }
    return minimum;
}

// Conforming Delaunay refinement: every input boundary chord must be a mesh
// edge. Missing or encroached chords are bisected and triangulated again; bad
// interior triangles receive circumcenters. No filtering-only "hole mesh" is
// accepted, since that can silently lose concave boundaries or small holes.
void triangulateRegion(Mesh &mesh,std::vector<Segment> &segments,
                       std::vector<size_t> &groups,const QPainterPath &domain,double spacing,size_t maxNodes)
{
    const QRectF bounds=domain.boundingRect();
    const double dy=spacing*std::sqrt(3.0)/2;
    // Reject an impractically fine request before integer conversion, boundary
    // subdivision or lattice traversal. Include empty bounding-box cells since
    // those still require traversal for separated regions and holes.
    double estimatedSites=std::ceil(bounds.height()/dy)*(std::ceil(bounds.width()/spacing)+1);
    for (const auto &segment : segments)
        estimatedSites+=std::max(1.0,std::ceil(std::sqrt(squaredLength(segment.b-segment.a))/spacing));
    if (!std::isfinite(estimatedSites) || estimatedSites>maxNodes)
        throw std::runtime_error("The requested edge length exceeds the mesh complexity budget; choose a larger edge length.");
    const double classificationScale=std::min(1024/minimumContourSpan(domain),1e8);
    const QPainterPath classificationDomain=QTransform::fromScale(classificationScale,classificationScale).map(domain);
    const auto contains=[&](const QPointF &point) { return classificationDomain.contains(point*classificationScale); };
    std::vector<Segment> sampled;
    std::vector<size_t> sampledGroups;
    for (size_t s=0;s<segments.size();++s)
    {
        const auto &segment=segments[s];
        const int count=std::max(1,int(std::ceil(std::sqrt(squaredLength(segment.b-segment.a))/spacing)));
        for (int i=0;i<count;++i)
        {
            sampled.push_back({segment.a+(segment.b-segment.a)*(double(i)/count),
                               segment.a+(segment.b-segment.a)*(double(i+1)/count),segment.contour});
            sampledGroups.push_back(groups[s]);
        }
    }
    segments.swap(sampled); groups.swap(sampledGroups);
    for (const auto &segment : segments) { mesh.node(segment.a); mesh.node(segment.b); }
    // A coarse triangular lattice sets the bulk size; refinement supplies the
    // smaller sites near holes, without propagating their fine spacing globally.
    for (int row=0;row*dy<bounds.height();++row)
        for (double x=bounds.left()+spacing*(0.5+0.5*(row%2));x<bounds.right();x+=spacing)
        {
            const QPointF point(x,bounds.top()+(row+0.5)*dy);
            if (!contains(point)) continue;
            bool near=false;
            for (const auto &segment : segments)
            {
                const QPointF d=segment.b-segment.a;
                const double t=std::clamp(QPointF::dotProduct(point-segment.a,d)/squaredLength(d),0.0,1.0);
                if (squaredLength(point-segment.a-t*d)<spacing*spacing*0.16) { near=true; break; }
            }
            if (!near) mesh.node(point);
        }
    const auto split=[&](const std::set<size_t> &selected)
    {
        std::vector<Segment> next; std::vector<size_t> nextGroups;
        for (size_t s=0;s<segments.size();++s)
        {
            const auto &edge=segments[s];
            if (selected.count(s))
            {
                const QPointF middle=(edge.a+edge.b)/2;
                if (close(middle,edge.a) || close(middle,edge.b))
                    throw std::runtime_error("Region constraints are below the mesh precision.");
                mesh.node(middle);
                next.push_back({edge.a,middle,edge.contour}); nextGroups.push_back(groups[s]);
                next.push_back({middle,edge.b,edge.contour}); nextGroups.push_back(groups[s]);
            }
            else { next.push_back(edge); nextGroups.push_back(groups[s]); }
        }
        segments.swap(next); groups.swap(nextGroups);
    };
    for (int iteration=0;iteration<100;++iteration)
    {
        if (mesh.nodes.size()>maxNodes || segments.size()>maxNodes)
            throw std::runtime_error("Region mesh refinement exceeds the supported complexity; simplify very small features.");
        const auto triangles=delaunay(mesh.nodes);
        std::set<Edge> allEdges;
        mesh.triangles.clear();
        for (Triangle triangle : triangles)
        {
            for (int i=0;i<3;++i) allEdges.insert(std::minmax(triangle[i],triangle[(i+1)%3]));
            const QPointF a=mesh.nodes[triangle[0]],b=mesh.nodes[triangle[1]],c=mesh.nodes[triangle[2]];
            if (!contains((a+b+c)/3)) continue;
            const double signedArea=area(a,b,c);
            if (std::abs(signedArea)<=tolerance*tolerance) continue;
            if (signedArea<0) std::swap(triangle[1],triangle[2]);
            mesh.triangles.push_back(triangle);
        }
        std::set<size_t> missing;
        for (size_t s=0;s<segments.size();++s)
            if (!allEdges.count(std::minmax(mesh.node(segments[s].a),mesh.node(segments[s].b)))) missing.insert(s);
        if (!missing.empty()) { split(missing); continue; }
        if (mesh.triangles.empty()) throw std::runtime_error("Region has no meshable area.");
        struct Site { QPointF point; double radiusSquared; };
        std::vector<Site> sites;
        std::set<size_t> encroached;
        for (const auto &triangle : mesh.triangles)
        {
            if (minimumAngle(mesh,triangle)>=20.0) continue;
            const QPointF a=mesh.nodes[triangle[0]],b=mesh.nodes[triangle[1]]-a,c=mesh.nodes[triangle[2]]-a;
            const double denominator=2*cross(b,c);
            const QPointF center=a+QPointF(c.y()*squaredLength(b)-b.y()*squaredLength(c),
                                           b.x()*squaredLength(c)-c.x()*squaredLength(b))/denominator;
            bool blocked=false;
            for (size_t s=0;s<segments.size();++s)
                if (QPointF::dotProduct(center-segments[s].a,center-segments[s].b)<-tolerance*tolerance)
                { encroached.insert(s); blocked=true; }
            if (blocked || !contains(center)) continue;
            const double radiusSquared=squaredLength(center-a);
            bool near=false;
            for (const auto &site : sites)
                if (squaredLength(center-site.point)<0.2*std::min(radiusSquared,site.radiusSquared)) { near=true; break; }
            if (!near) sites.push_back({center,radiusSquared});
        }
        if (!encroached.empty()) { split(encroached); continue; }
        const size_t oldSize=mesh.nodes.size();
        for (const auto &site : sites) mesh.node(site.point);
        if (mesh.nodes.size()==oldSize)
        {
            size_t poor=0;
            for (const auto &triangle : mesh.triangles)
            {
                const double angle=minimumAngle(mesh,triangle);
                if (angle<1.0) throw std::runtime_error("Region geometry cannot produce a safe triangle mesh (minimum angle below one degree).");
                if (angle<15.0) ++poor;
            }
            if (poor*20>mesh.triangles.size()) throw std::runtime_error("Region triangle quality is insufficient; simplify acute or closely spaced features.");
            return;
        }
    }
    throw std::runtime_error("Region mesh refinement did not converge; simplify acute or closely spaced features.");
}
}

QPainterPath PlanarRegion::unite(const QPainterPath &left,const QPainterPath &right)
{ return combine(left,right,Operation::Unite); }
QPainterPath PlanarRegion::intersect(const QPainterPath &left,const QPainterPath &right)
{ return combine(left,right,Operation::Intersect); }
QPainterPath PlanarRegion::subtract(const QPainterPath &left,const QPainterPath &right)
{ return combine(left,right,Operation::Subtract); }

bool PlanarRegion::append(RModel &model,const QPainterPath &region,QString *error,double targetEdgeLengthM,bool quadratic)
{
    return append(model,region,error,targetEdgeLengthM,quadratic ? ElementFamily::Tri2 : ElementFamily::Tri1);
}

bool PlanarRegion::append(RModel &model,const QPainterPath &region,QString *error,double targetEdgeLengthM,
                          ElementFamily family,Backend backend,const std::vector<QRectF> &authoredCircleCuts)
{
    const bool quadratic=family==ElementFamily::Tri2, quadrilateral=family==ElementFamily::Quad1;
    if (error) error->clear();
    const auto fail = [error](const QString &message) { if (error) *error = message; return false; };
    try
    {
        if (family!=ElementFamily::Tri1 && family!=ElementFamily::Tri2 && family!=ElementFamily::Quad1)
            return fail(QStringLiteral("Unsupported planar element family."));
        if (backend!=Backend::Native && backend!=Backend::Gmsh)
            return fail(QStringLiteral("Unsupported planar meshing backend."));
        if (quadrilateral && backend==Backend::Gmsh)
            return fail(QStringLiteral("Gmsh sketch generation currently supports TRI1 and TRI2; select Native for QUAD1."));
        if (!std::isfinite(targetEdgeLengthM) || targetEdgeLengthM<0)
            return fail(QStringLiteral("The target edge length must be finite and positive, or zero for automatic sizing."));
        if (region.isEmpty()) return fail(QStringLiteral("Draw a nonempty closed region first."));
        for (int i=0;i<region.elementCount();++i)
        {
            const auto p = region.elementAt(i);
            if (!std::isfinite(p.x) || !std::isfinite(p.y))
                return fail(QStringLiteral("Region coordinates must be finite."));
        }
        const QRectF bounds = region.boundingRect();
        const double extent = std::max(bounds.width(),bounds.height());
        if (!std::isfinite(extent) || extent <= 0 || bounds.width() <= extent*tolerance || bounds.height() <= extent*tolerance)
            return fail(QStringLiteral("Region has zero area or is too thin."));
        const double automaticLength=extent*0.04;
        const bool automaticSize=targetEdgeLengthM==0 ||
            std::abs(targetEdgeLengthM-automaticLength)<=8*std::numeric_limits<double>::epsilon()*automaticLength;
        const double spacing=automaticSize ? 0.04 : targetEdgeLengthM/extent;
        if (!std::isfinite(spacing) || spacing<=0)
            return fail(QStringLiteral("The target edge length cannot be represented at this model scale."));
        const double minimumSpan=minimumContourSpan(region);
        const double resolution=std::max(1024.0,std::min(1024*(extent/minimumSpan),1e8));

        // Build the path in local coordinates before Qt flattens cubic curves.
        // This keeps flattening accuracy independent of the user's model units.
        QPainterPath local;
        local.setFillRule(region.fillRule());
        const auto mapped = [&](int i) {
            const auto p = region.elementAt(i);
            return QPointF((p.x-bounds.left())/extent*resolution,(p.y-bounds.top())/extent*resolution);
        };
        QPointF first,last;
        bool subpath = false;
        for (int i=0;i<region.elementCount();++i)
        {
            const auto p = region.elementAt(i);
            const QPointF point = mapped(i);
            if (p.isMoveTo())
            {
                if (subpath && !close(first/resolution,last/resolution))
                    return fail(QStringLiteral("Every region contour must be closed."));
                local.moveTo(point); first = last = point; subpath = true;
            }
            else if (p.isLineTo()) { local.lineTo(point); last = point; }
            else if (p.type == QPainterPath::CurveToElement && i+2 < region.elementCount())
            {
                local.cubicTo(point,mapped(i+1),mapped(i+2)); last = mapped(i+2); i += 2;
            }
            else return fail(QStringLiteral("Region contains an invalid curve."));
        }
        if (!close(first/resolution,last/resolution)) return fail(QStringLiteral("Every region contour must be closed."));
        const auto polygons = preserveLineVertices(geometryPath(local).simplified(),lineVertices(local))
            .toSubpathPolygons(QTransform::fromScale(1.0/resolution,1.0/resolution));
        auto explicitLines=explicitEdges(local);
        for (auto &edge : explicitLines) { edge.first/=resolution; edge.second/=resolution; }
        std::vector<Segment> segments;
        std::vector<size_t> boundaryGroups;
        std::vector<QPointF> corners;
        size_t contour = 0;
        for (const QPolygonF &polygon : polygons)
        {
            if (polygon.size() < 4) continue;
            // Only curve-derived contours can form one selectable smooth loop.
            // A many-sided explicit polygon retains every authored edge/point.
            bool smooth=true;
            const int count=polygon.size()-1;
            for (int i=0;i<count;++i)
            {
                const QPointF incoming=polygon[i]-polygon[(i+count-1)%count];
                const QPointF outgoing=polygon[(i+1)%count]-polygon[i];
                if (followsExplicitEdge(polygon[i],polygon[(i+1)%count],explicitLines,tolerance)) smooth=false;
                const double lengths=std::hypot(incoming.x(),incoming.y())*std::hypot(outgoing.x(),outgoing.y());
                if (lengths > tolerance*tolerance && QPointF::dotProduct(incoming,outgoing)/lengths < std::cos(15*std::acos(-1.0)/180))
                    smooth=false;
            }
            const size_t smoothGroup=segments.size();
            for (int i=0;i+1<polygon.size();++i)
            {
                const QPointF a = polygon[i],b = polygon[i+1];
                if (close(a,b)) continue;
                boundaryGroups.push_back(smooth ? smoothGroup : segments.size());
                segments.push_back({a,b,contour,smooth});
                if (!smooth) corners.push_back(a);
            }
            ++contour;
        }
        if (segments.empty()) return fail(QStringLiteral("Region has no filled area."));
        if (segments.size() > 4096) return fail(QStringLiteral("Region has too many boundary segments."));
        QPainterPath domain;
        domain.setFillRule(Qt::OddEvenFill);
        for (const auto &polygon : polygons) domain.addPolygon(polygon);
        Mesh mesh;
        PlanarGmsh::Mesh generated;
        if (backend==Backend::Gmsh)
        {
            std::vector<PlanarGmsh::Segment> gmshSegments;
            for (const auto &segment : segments) gmshSegments.push_back({segment.a,segment.b,segment.contour,segment.curveDerived});
            std::vector<QRectF> normalizedCircles;
            for (const auto &circle : authoredCircleCuts)
                normalizedCircles.emplace_back((circle.topLeft()-bounds.topLeft())/extent,circle.size()/extent);
            if (!PlanarGmsh::generate(gmshSegments,normalizedCircles,spacing,quadratic,generated,error)) return false;
            mesh.nodes=std::move(generated.nodes); mesh.triangles=std::move(generated.triangles);
            for (uint i=0;i<mesh.nodes.size();++i)
                mesh.nodeIds[{std::llround(mesh.nodes[i].x()/tolerance),std::llround(mesh.nodes[i].y()/tolerance)}]=i;
        }
        else triangulateRegion(mesh,segments,boundaryGroups,domain,spacing,(quadratic || quadrilateral) ? 4000 : 16000);
        if (mesh.triangles.empty()) return fail(QStringLiteral("Region has no meshable area."));

        std::map<Edge,EdgeUse> edges;
        std::vector<uint> parent(mesh.triangles.size()); std::iota(parent.begin(),parent.end(),0);
        const auto root = [&parent](uint i) { while (parent[i] != i) { parent[i]=parent[parent[i]]; i=parent[i]; } return i; };
        for (uint t=0;t<mesh.triangles.size();++t)
        {
            const auto &triangle=mesh.triangles[t];
            if (area(mesh.nodes[triangle[0]],mesh.nodes[triangle[1]],mesh.nodes[triangle[2]]) <= tolerance*tolerance)
                return fail(QStringLiteral("Region contains features below the mesh precision."));
            for (uint e=0;e<3;++e)
            {
                const uint a=triangle[e],b=triangle[(e+1)%3];
                auto inserted=edges.emplace(std::minmax(a,b),EdgeUse{a,b,t,1});
                if (!inserted.second)
                {
                    if (++inserted.first->second.count > 2) return fail(QStringLiteral("Region mesh is nonmanifold."));
                    parent[root(t)]=root(inserted.first->second.triangle);
                }
            }
        }
        if (backend==Backend::Gmsh)
        {
            for (const auto &tag : generated.boundarySegments)
            {
                const auto edge=edges.find(tag.first);
                if (tag.second>=segments.size() || edge==edges.end() || edge->second.count!=1)
                    return fail(QStringLiteral("Gmsh tagged an internal or nonexistent edge as a sketch boundary."));
            }
        }
        std::vector<std::vector<EdgeUse>> boundary(segments.size());
        std::vector<double> contourArea(contour,0);
        for (const auto &entry : edges)
        {
            const EdgeUse &edge=entry.second;
            if (edge.count != 1) continue;
            const QPointF a=mesh.nodes[edge.a],b=mesh.nodes[edge.b],middle=(a+b)/2;
            bool found=false;
            if (backend==Backend::Gmsh)
            {
                const auto segment=generated.boundarySegments.find(entry.first);
                if (segment==generated.boundarySegments.end())
                    return fail(QStringLiteral("Gmsh mesh boundary is missing its sketch tag."));
                const size_t s=segment->second;
                boundary[s].push_back(edge); contourArea[segments[s].contour]+=cross(a,b); found=true;
            }
            for (size_t s=0;backend==Backend::Native && !found && s<segments.size();++s)
            {
                const QPointF direction=segments[s].b-segments[s].a;
                const double length=std::hypot(direction.x(),direction.y());
                const QPointF offset=middle-segments[s].a;
                const double projection=QPointF::dotProduct(offset,direction)/(length*length);
                if (std::abs(cross(direction,offset)) <= tolerance*length*8 && projection >= -tolerance && projection <= 1+tolerance)
                {
                    boundary[s].push_back(edge); contourArea[segments[s].contour]+=cross(a,b); found=true; break;
                }
            }
            if (!found) return fail(QStringLiteral("Region mesh has an unmatched boundary."));
        }
        for (size_t s=0;backend==Backend::Native && s<segments.size();++s)
        {
            double covered=0;
            for (const auto &edge : boundary[s]) covered+=std::sqrt(squaredLength(mesh.nodes[edge.b]-mesh.nodes[edge.a]));
            const double expected=std::sqrt(squaredLength(segments[s].b-segments[s].a));
            if (std::abs(covered-expected)>std::max(tolerance*8,expected*1e-8))
                return fail(QStringLiteral("Region mesh did not recover every boundary segment."));
        }

        // Commit a complete candidate, preserving all preexisting groups and IDs.
        RModel candidate(model);
        const uint firstNode=candidate.getNNodes();
        const uint meshNodeCount=uint(mesh.nodes.size());
        for (const QPointF &point : mesh.nodes)
        {
            const double x=bounds.left()+point.x()*extent,y=bounds.top()+point.y()*extent;
            if (!std::isfinite(x) || !std::isfinite(y)) return fail(QStringLiteral("Region coordinates overflow."));
            candidate.addNode(RNode(x,y,0));
        }
        for (const Triangle &triangle : mesh.triangles)
        {
            const RNode &a=candidate.getNode(firstNode+triangle[0]);
            const RNode &b=candidate.getNode(firstNode+triangle[1]);
            const RNode &c=candidate.getNode(firstNode+triangle[2]);
            const QPointF ab((b.getX()-a.getX())/extent,(b.getY()-a.getY())/extent);
            const QPointF ac((c.getX()-a.getX())/extent,(c.getY()-a.getY())/extent);
            if (cross(ab,ac) <= tolerance*tolerance)
                return fail(QStringLiteral("Region coordinates cannot represent a nondegenerate mesh at this location."));
        }
        std::map<Edge,uint> quadraticNodes;
        if (quadratic || quadrilateral)
        {
            for (const auto &entry : edges)
            {
                const auto &a=candidate.getNode(firstNode+entry.first.first);
                const auto &b=candidate.getNode(firstNode+entry.first.second);
                const auto curvedMiddle=generated.midsides.find(entry.first);
                const auto boundarySegment=generated.boundarySegments.find(entry.first);
                const auto circle=boundarySegment==generated.boundarySegments.end()
                    ? generated.circles.end() : generated.circles.find(boundarySegment->second);
                const bool straightBoundary=boundarySegment!=generated.boundarySegments.end() && circle==generated.circles.end();
                const bool hasCurvedMiddle=backend==Backend::Gmsh && !straightBoundary && curvedMiddle!=generated.midsides.end();
                QPointF localMiddle=hasCurvedMiddle ? curvedMiddle->second : QPointF();
                if (backend==Backend::Gmsh && circle!=generated.circles.end())
                {
                    if (!hasCurvedMiddle)
                        return fail(QStringLiteral("A CAD circle boundary is missing its quadratic midpoint."));
                    // Gmsh's arc parameters are iterative approximations. Bind
                    // the initial P2 trace to the same minor-arc half point used
                    // by subsequent CAD-aware refinement, without moving corners.
                    const QPointF center=circle->second.center();
                    const QPointF da=mesh.nodes[entry.first.first]-center,db=mesh.nodes[entry.first.second]-center;
                    const double an=std::hypot(da.x(),da.y()),bn=std::hypot(db.x(),db.y());
                    const double sweep=std::atan2(cross(da,db),QPointF::dotProduct(da,db));
                    if (!(an>0) || !(bn>0) || std::abs(sweep)>std::acos(-1.)/2+1e-10)
                        return fail(QStringLiteral("A CAD circle boundary has a degenerate or unsupported long arc."));
                    const QPointF sum=da/an+db/bn;
                    const double norm=std::hypot(sum.x(),sum.y());
                    if (!std::isfinite(norm) || norm<=64*std::numeric_limits<double>::epsilon())
                        return fail(QStringLiteral("A CAD circle boundary has an ambiguous arc midpoint."));
                    localMiddle=center+(circle->second.width()/2)*sum/norm;
                }
                // Explicit straight boundary curves use an exact arithmetic
                // midpoint, as required by native distributed load carriers.
                const double x=hasCurvedMiddle ? bounds.left()+localMiddle.x()*extent : a.getX()/2+b.getX()/2;
                const double y=hasCurvedMiddle ? bounds.top()+localMiddle.y()*extent : a.getY()/2+b.getY()/2;
                // World-coordinate rounding can move the midside node off the chord,
                // even when it remains distinct from both endpoints.
                const double dx=b.getX()-a.getX(),dy=b.getY()-a.getY();
                const double midpointError=std::hypot((x-a.getX())-.5*dx,(y-a.getY())-.5*dy);
                if (hasCurvedMiddle)
                {
                    const QPointF expected=localMiddle-mesh.nodes[entry.first.first];
                    const double mappingError=std::hypot((x-a.getX())/extent-expected.x(),(y-a.getY())/extent-expected.y());
                    if (mappingError>tolerance*std::hypot(dx/extent,dy/extent))
                        return fail(QStringLiteral("Curved edge midpoints cannot be represented at this model scale."));
                }
                if ((!hasCurvedMiddle && midpointError>tolerance*std::hypot(dx,dy))
                    || !std::isfinite(x) || !std::isfinite(y) || (x==a.getX() && y==a.getY()) || (x==b.getX() && y==b.getY()))
                    return fail(QStringLiteral("Mesh edge midpoints cannot be represented at this model scale."));
                quadraticNodes[entry.first]=candidate.getNNodes();
                candidate.addNode(RNode(x,y,0));
            }
        }
        std::map<uint,uint> surfaces;
        const uint firstSurface=candidate.getNSurfaces();
        for (uint t=0;t<mesh.triangles.size();++t)
        {
            const uint component=root(t);
            if (!surfaces.count(component))
            {
                const uint id=candidate.getNSurfaces();
                RSurface surface; surface.setName(QStringLiteral("Planar region %1 face").arg(id+1));
                surface.getData().setVisible(true);
                surface.setStructuralFormulation(RElementFormulation::PlaneStress);
                surface.setThickness(0.001);
                RBoundaryCondition planar(R_BOUNDARY_CONDITION_DISPLACEMENT);
                for (RVariableType type : {R_VARIABLE_DISPLACEMENT_X,R_VARIABLE_DISPLACEMENT_Y,R_VARIABLE_DISPLACEMENT_Z})
                {
                    auto &component=planar.getComponent(planar.findComponentPosition(type));
                    component.setEnabled(type == R_VARIABLE_DISPLACEMENT_Z);
                    component.clear();
                    if (type == R_VARIABLE_DISPLACEMENT_Z) component.add(0,0);
                }
                surface.addBoundaryCondition(planar);
                candidate.addSurface(surface); surfaces[component]=id;
            }
            const auto &triangle=mesh.triangles[t];
            if (quadrilateral)
            {
                // A shared midpoint on every precursor edge makes the subdivision
                // conforming, including hole boundaries and neighbouring triangles.
                const QPointF center=(mesh.nodes[triangle[0]]+mesh.nodes[triangle[1]]+mesh.nodes[triangle[2]])/3;
                const uint centerNode=candidate.getNNodes();
                candidate.addNode(RNode(bounds.left()+center.x()*extent,bounds.top()+center.y()*extent,0));
                for (uint i=0;i<3;++i)
                {
                    const std::array<uint,4> ids{{firstNode+triangle[i],
                        quadraticNodes.at(std::minmax(triangle[i],triangle[(i+1)%3])),centerNode,
                        quadraticNodes.at(std::minmax(triangle[(i+2)%3],triangle[i]))}};
                    // A bilinear quad has positive Jacobian throughout its natural
                    // square if all four corner Jacobians are positive. Check in
                    // world coordinates too, where rounding can collapse a cell.
                    for (uint j=0;j<4;++j)
                    {
                        const auto &a=candidate.getNode(ids[j]),&b=candidate.getNode(ids[(j+1)%4]),&c=candidate.getNode(ids[(j+3)%4]);
                        const QPointF ab((b.getX()-a.getX())/extent,(b.getY()-a.getY())/extent);
                        const QPointF ac((c.getX()-a.getX())/extent,(c.getY()-a.getY())/extent);
                        if (!std::isfinite(cross(ab,ac)) || cross(ab,ac)<=tolerance*tolerance)
                            return fail(QStringLiteral("Quad corner Jacobians cannot be represented positively at this model scale."));
                    }
                    RElement element(R_ELEMENT_QUAD1);
                    for (uint j=0;j<4;++j) element.setNodeId(j,ids[j]);
                    candidate.addElement(element,true,surfaces[component]);
                }
            }
            else
            {
                RElement element(quadratic ? R_ELEMENT_TRI2 : R_ELEMENT_TRI1);
                for (uint i=0;i<3;++i) element.setNodeId(i,firstNode+triangle[i]);
                if (quadratic)
                {
                    for (uint i=0;i<3;++i)
                        element.setNodeId(3+i,quadraticNodes.at(std::minmax(triangle[i],triangle[(i+1)%3])));
                    std::array<std::array<double,2>,6> xy;
                    for (uint i=0;i<6;++i)
                    {
                        const auto &node=candidate.getNode(element.getNodeId(i));
                        xy[i]={{node.getX(),node.getY()}};
                    }
                    if (!RPlanarTriangleGeometry::valid(xy))
                        return fail(QStringLiteral("A quadratic triangle Jacobian folds or degenerates at this model location and scale."));
                }
                candidate.addElement(element,true,surfaces[component]);
            }
        }
        std::map<size_t,uint> lineGroups;
        for (size_t s=0;s<segments.size();++s)
        {
            if (boundary[s].empty()) continue;
            const uint face=surfaces[root(boundary[s].front().triangle)];
            if (!lineGroups.count(boundaryGroups[s]))
            {
                const uint group=candidate.getNLines();
                RLine line; line.setCrossArea(0);
                if (backend==Backend::Gmsh && quadratic)
                {
                    const auto circle=generated.circles.find(s);
                    if (circle!=generated.circles.end())
                    {
                        const QPointF center=bounds.topLeft()+circle->second.center()*extent;
                        line.setCadCircle(RR3Vector(center.x(),center.y(),0),circle->second.width()*extent/2);
                    }
                }
                line.getData().setVisible(true);
                line.setName(QStringLiteral("Planar region %1 %2 edge %3").arg(face+1)
                             .arg(contourArea[segments[s].contour] < 0 ? QStringLiteral("hole") : QStringLiteral("outer")).arg(lineGroups.size()+1));
                candidate.addLine(line); lineGroups[boundaryGroups[s]]=group;
            }
            const uint group=lineGroups[boundaryGroups[s]];
            for (const EdgeUse &edge : boundary[s])
            {
                if (quadrilateral)
                {
                    const uint midpoint=quadraticNodes.at(std::minmax(edge.a,edge.b));
                    for (const auto &part : {std::make_pair(firstNode+edge.a,midpoint),std::make_pair(midpoint,firstNode+edge.b)})
                    {
                        RElement element(R_ELEMENT_TRUSS1);
                        element.setNodeId(0,part.first); element.setNodeId(1,part.second);
                        candidate.addElement(element,true,group);
                    }
                }
                else
                {
                    RElement element(quadratic ? R_ELEMENT_TRUSS2 : R_ELEMENT_TRUSS1);
                    element.setNodeId(0,firstNode+edge.a); element.setNodeId(1,firstNode+edge.b);
                    if (quadratic) element.setNodeId(2,quadraticNodes.at(std::minmax(edge.a,edge.b)));
                    candidate.addElement(element,true,group);
                }
            }
        }
        for (const QPointF &corner : corners)
        {
            const uint node=mesh.node(corner);
            if (node >= meshNodeCount) return fail(QStringLiteral("Region corner is missing from the mesh."));
            const uint group=candidate.getNPoints();
            RPoint point; point.setVolume(0); point.setName(QStringLiteral("Planar region %1 vertex %2").arg(firstSurface+1).arg(group+1));
            point.getData().setVisible(true);
            candidate.addPoint(point);
            RElement element(R_ELEMENT_POINT); element.setNodeId(0,firstNode+node); candidate.addElement(element,true,group);
        }
        model=candidate;
        return true;
    }
    catch (const std::exception &exception) { return fail(QString::fromUtf8(exception.what())); }
    catch (...) { return fail(QStringLiteral("Could not generate the planar region mesh.")); }
}
