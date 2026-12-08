#include "planar_gmsh.h"
#include <rplanar_triangle_geometry.h>

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLocale>
#include <QPolygonF>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTextStream>
#include <algorithm>
#include <cmath>
#include <limits>
#include <set>
#include <stdexcept>

namespace
{
using PlanarGmsh::Segment;
using Edge = std::pair<uint,uint>;
constexpr int maxNodes = 220000;
constexpr int maxCells = 200000;
double cross(QPointF a,QPointF b) { return a.x()*b.y()-a.y()*b.x(); }
double length(QPointF a) { return std::hypot(a.x(),a.y()); }

QString sdkProgram()
{
    QString name = QStringLiteral("range-gmsh-sketch");
#ifdef Q_OS_WIN
    name += ".exe";
#endif
    const auto path = QDir(QCoreApplication::applicationDirPath()).filePath(name);
    return QFileInfo(path).isExecutable() ? path : QString();
}

struct Loop
{
    QPolygonF polygon;
    std::vector<size_t> segmentIds;
    double twiceArea = 0;
    int parent = -1;
    int depth = 0;
};

// Use the original circle tool parameters only for a complete surviving loop.
// A split arc, authored polygon or clipped/intersecting cut keeps its actual chords.
bool completeCircle(const Loop &loop, const QRectF &circle, const std::vector<Segment> &segments)
{
    if (loop.polygon.size()<12 || circle.width()<=0 || std::abs(circle.width()-circle.height())>1e-12*circle.width())
        return false;
    const QPointF center = circle.center();
    const double radius = circle.width()/2;
    double sweep = 0;
    for (size_t id : loop.segmentIds)
    {
        const auto &s = segments[id];
        if (!s.curveDerived || std::abs(length(s.a-center)-radius)>radius*0.0005) return false;
        const double angle = std::atan2(cross(s.a-center,s.b-center),QPointF::dotProduct(s.a-center,s.b-center));
        if (angle*loop.twiceArea<=0 || std::abs(angle)>0.4) return false;
        sweep += angle;
    }
    return std::abs(std::abs(sweep)-2*std::acos(-1.0)) < 1e-7;
}

std::set<int> writeGeometry(QFile &file, const std::vector<Segment> &segments,
                            const std::vector<QRectF> &circles,double spacing,bool quadratic,
                            std::map<size_t,QRectF> &boundCircles)
{
    std::vector<Loop> loops;
    for (size_t i=0;i<segments.size();++i)
    {
        const auto &s=segments[i];
        if (s.contour==loops.size()) loops.emplace_back();
        if (s.contour>=loops.size()) throw std::runtime_error("Invalid sketch contour identity.");
        auto &loop=loops[s.contour];
        loop.polygon.append(s.a); loop.segmentIds.push_back(i); loop.twiceArea+=cross(s.a,s.b);
    }
    double totalArea=0;
    for (size_t i=0;i<loops.size();++i)
    {
        auto &loop=loops[i];
        if (loop.polygon.size()<3 || loop.twiceArea==0) throw std::runtime_error("Empty sketch contour.");
        double parentArea=std::numeric_limits<double>::infinity();
        for (size_t j=0;j<loops.size();++j)
        {
            if (j==i || !loops[j].polygon.containsPoint(loop.polygon.first(),Qt::OddEvenFill)) continue;
            const double area=std::abs(loops[j].twiceArea);
            if (area<parentArea) { loop.parent=int(j); parentArea=area; }
            ++loop.depth;
        }
        totalArea+=(loop.depth%2 ? -1 : 1)*std::abs(loop.twiceArea)*0.5;
    }
    if (!(totalArea>0) || !std::isfinite(spacing) || spacing<=0 ||
        totalArea/(spacing*spacing) > maxCells/2.5)
        throw std::runtime_error("Choose a larger target size for the sketch mesh budget.");

    QTextStream geo(&file);
    geo.setLocale(QLocale::c()); geo.setRealNumberPrecision(17);
    geo << "General.NumThreads=1; General.Terminal=1; General.SaveOptions=0;\n"
        << "Mesh.MshFileVersion=2.2; Mesh.Binary=0; Mesh.Algorithm=6; Mesh.ElementOrder="
        << (quadratic ? 2 : 1) << ";\nMesh.MeshSizeMax=" << spacing << ";\n";
    int pointId=0,curveId=0;
    const auto point=[&](QPointF p,double size) {
        geo << "Point(" << ++pointId << ")={" << p.x() << ',' << p.y() << ",0," << size << "};\n";
        return pointId;
    };
    std::set<int> expectedTags;
    for (size_t i=0;i<loops.size();++i)
    {
        const auto &loop=loops[i];
        const auto arc=std::find_if(circles.begin(),circles.end(),[&](const QRectF &circle) {
            return loop.depth%2 && completeCircle(loop,circle,segments);
        });
        QStringList curves;
        if (arc!=circles.end())
        {
            const double radius=arc->width()/2;
            const double size=std::min(spacing,radius*0.25);
            const int center=point(arc->center(),size);
            std::array<int,4> ends;
            const double sign=loop.twiceArea>0 ? 1.0 : -1.0;
            const std::array<QPointF,4> offsets{{{radius,0},{0,sign*radius},{-radius,0},{0,-sign*radius}}};
            for (int k=0;k<4;++k) ends[k]=point(arc->center()+offsets[k],size);
            for (int k=0;k<4;++k)
            {
                geo << "Circle(" << ++curveId << ")={" << ends[k] << ',' << center << ',' << ends[(k+1)%4] << "};\n";
                curves.append(QString::number(curveId));
            }
            const int physical=int(loop.segmentIds.front()+1);
            geo << "Physical Curve(" << physical << ")={" << curves.join(',') << "};\n";
            expectedTags.insert(physical);
            boundCircles.emplace(loop.segmentIds.front(),*arc);
        }
        else
        {
            std::vector<int> ends;
            for (const auto p : loop.polygon) ends.push_back(point(p,spacing));
            for (size_t k=0;k<ends.size();++k)
            {
                geo << "Line(" << ++curveId << ")={" << ends[k] << ',' << ends[(k+1)%ends.size()] << "};\n";
                curves.append(QString::number(curveId));
                const int physical=int(loop.segmentIds[k]+1);
                geo << "Physical Curve(" << physical << ")={" << curveId << "};\n";
                expectedTags.insert(physical);
            }
        }
        // The material lies on the left of outer and hole wires.
        if ((loop.twiceArea>0)!=(loop.depth%2==0))
        {
            std::reverse(curves.begin(),curves.end());
            for (auto &id : curves) id.prepend('-');
        }
        geo << "Curve Loop(" << i+1 << ")={" << curves.join(',') << "};\n";
    }
    for (size_t i=0;i<loops.size();++i)
    {
        if (loops[i].depth%2) continue;
        geo << "Plane Surface(" << i+1 << ")={" << i+1;
        for (size_t j=0;j<loops.size();++j) if (loops[j].parent==int(i)) geo << ',' << j+1;
        geo << "};\nPhysical Surface(" << i+1 << ")={" << i+1 << "};\n";
    }
    geo.flush();
    if (geo.status()!=QTextStream::Ok || !file.flush()) throw std::runtime_error("Could not save the sketch geometry.");
    return expectedTags;
}

PlanarGmsh::Mesh readMesh(QFile &file, bool quadratic, const std::set<int> &tags)
{
    if (!file.open(QIODevice::ReadOnly) || file.size()>96*1024*1024)
        throw std::runtime_error("Missing or oversized Gmsh result.");
    QTextStream in(&file); in.setLocale(QLocale::c());
    auto expect=[&](const char *expected) {
        QString token; in >> token;
        if (token!=QLatin1String(expected)) throw std::runtime_error("Unexpected Gmsh MSH2 section.");
    };
    expect("$MeshFormat"); expect("2.2"); expect("0"); expect("8"); expect("$EndMeshFormat"); expect("$Nodes");
    int count=0; in >> count;
    if (count<=0 || count>maxNodes) throw std::runtime_error("Gmsh exceeded the sketch node budget.");
    std::map<int,QPointF> coords;
    for (int i=0;i<count;++i)
    {
        int tag; double x,y,z; in >> tag >> x >> y >> z;
        if (in.status()!=QTextStream::Ok || tag<=0 || !std::isfinite(x) || !std::isfinite(y) || z!=0 ||
            !coords.emplace(tag,QPointF(x,y)).second) throw std::runtime_error("Invalid Gmsh node.");
    }
    expect("$EndNodes"); expect("$Elements"); in >> count;
    if (count<=0 || count>maxCells) throw std::runtime_error("Gmsh exceeded the sketch element budget.");
    PlanarGmsh::Mesh mesh;
    std::map<int,uint> vertices;
    std::map<Edge,int> midpointTags;
    std::set<int> foundTags;
    const auto corner=[&](int tag) {
        auto [it,added]=vertices.emplace(tag,uint(mesh.nodes.size()));
        if (added) mesh.nodes.push_back(coords.at(tag));
        return it->second;
    };
    for (int i=0;i<count;++i)
    {
        int id,type,nTags; in >> id >> type >> nTags;
        if (in.status()!=QTextStream::Ok || nTags<1 || nTags>16) throw std::runtime_error("Invalid Gmsh entity tags.");
        int physical=0,skip=0; in >> physical;
        for (int j=1;j<nTags;++j) in >> skip;
        const bool line=type==(quadratic ? 8 : 1);
        if (!line && type!=(quadratic ? 9 : 2)) throw std::runtime_error("Gmsh returned an unexpected element family.");
        const int corners=line ? 2 : 3;
        std::array<uint,3> cell{};
        for (int j=0;j<corners;++j) { int node; in >> node; cell[j]=corner(node); }
        if (quadratic)
        {
            for (int j=0;j<(line ? 1 : 3);++j)
            {
                int node; in >> node; const Edge edge=std::minmax(cell[j],cell[(j+1)%corners]);
                const auto [it,added]=midpointTags.emplace(edge,node);
                if (!added && it->second!=node) throw std::runtime_error("Gmsh returned incompatible quadratic edges.");
                if (added) mesh.midsides.emplace(edge, coords.at(node));
            }
        }
        if (in.status()!=QTextStream::Ok) throw std::runtime_error("Incomplete Gmsh connectivity.");
        if (line)
        {
            if (!tags.count(physical) || !mesh.boundarySegments.emplace(std::minmax(cell[0],cell[1]),size_t(physical-1)).second)
                throw std::runtime_error("Gmsh boundary entity lost its sketch group.");
            foundTags.insert(physical);
        }
        else
        {
            if (cross(mesh.nodes[cell[1]]-mesh.nodes[cell[0]],mesh.nodes[cell[2]]-mesh.nodes[cell[0]])<0)
                std::swap(cell[1],cell[2]);
            mesh.triangles.push_back(cell);
        }
    }
    expect("$EndElements");
    if (mesh.triangles.empty() || foundTags!=tags) throw std::runtime_error("Gmsh did not mesh every sketch boundary.");
    if (quadratic)
    {
        for (const auto &cell : mesh.triangles)
        {
            std::array<std::array<double,2>,6> xy;
            for (int j=0;j<3;++j)
            {
                const auto p=mesh.nodes[cell[j]];
                const auto m=mesh.midsides.at(std::minmax(cell[j],cell[(j+1)%3]));
                xy[j]={p.x(),p.y()}; xy[3+j]={m.x(),m.y()};
            }
            if (!RPlanarTriangleGeometry::valid(xy))
                throw std::runtime_error("A curved Gmsh triangle folds or degenerates. Reduce the target size near the opening.");
        }
    }
    return mesh;
}
}

bool PlanarGmsh::available()
{
    return !sdkProgram().isEmpty() || !QStandardPaths::findExecutable("gmsh").isEmpty();
}

bool PlanarGmsh::generate(const std::vector<Segment> &segments,const std::vector<QRectF> &circles,
                          double spacing,bool quadratic,Mesh &mesh,QString *error)
{
    try
    {
        QString program=sdkProgram();
        QStringList arguments;
        if (program.isEmpty())
        {
            program=QStandardPaths::findExecutable("gmsh");
            arguments={"sketch.geo","-2","-format","msh2","-o","sketch.msh","-nopopup","-v","2"};
        }
        if (program.isEmpty()) throw std::runtime_error("Gmsh is unavailable in this installation.");
        QTemporaryDir workspace;
        if (!workspace.isValid()) throw std::runtime_error("Cannot create Gmsh workspace.");
        QFile geo(workspace.filePath("sketch.geo"));
        if (!geo.open(QIODevice::WriteOnly|QIODevice::Truncate)) throw std::runtime_error("Cannot create Gmsh sketch.");
        std::map<size_t,QRectF> boundCircles;
        const auto tags=writeGeometry(geo,segments,circles,spacing,quadratic,boundCircles); geo.close();
        QProcess worker;
        worker.setWorkingDirectory(workspace.path());
        auto env=QProcessEnvironment::systemEnvironment();
        for (const auto key : {"HOME","APPDATA","XDG_CONFIG_HOME","TMPDIR","TMP","TEMP"})
            env.insert(QLatin1String(key),workspace.path());
        worker.setProcessEnvironment(env);
        worker.setProcessChannelMode(QProcess::MergedChannels);
        worker.start(program,arguments);
        if (!worker.waitForStarted(5000)) throw std::runtime_error("Cannot start the Gmsh mesher.");
        if (!worker.waitForFinished(45000)) { worker.kill(); worker.waitForFinished(); throw std::runtime_error("Gmsh sketch generation timed out."); }
        if (worker.exitStatus()!=QProcess::NormalExit || worker.exitCode()!=0)
            throw std::runtime_error(("Gmsh could not mesh this region. "+worker.readAll().right(1000)).constData());
        QFile result(workspace.filePath("sketch.msh"));
        mesh=readMesh(result,quadratic,tags);
        mesh.circles=std::move(boundCircles);
        return true;
    }
    catch (const std::exception &ex) { if (error) *error=QString::fromUtf8(ex.what()); return false; }
}
