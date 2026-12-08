// Private numeric sketch protocol emitted by planar_gmsh.cpp. Never execute a
// .geo script: parse the complete restricted input before calling the SDK.
#if defined(RANGE_GMSH_C_WRAPPER)
#include <gmsh.h_cwrap>
#else
#include <gmsh.h>
#endif

#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <locale>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{
constexpr std::size_t maxInputBytes=4*1024*1024;
constexpr std::size_t maxEntities=20000;
constexpr int maxTag=200000;
struct Point { int tag; std::array<double,4> values; };
struct Curve { int tag; bool circle; std::vector<int> points; };
struct Group { int tag; std::vector<int> entities; };
struct Geometry
{
    std::map<std::string,double> options;
    std::vector<Point> points;
    std::vector<Curve> curves;
    std::vector<Group> loops,surfaces,physicalCurves,physicalSurfaces;
};

class Parser
{
    const std::string &input;
    std::size_t position=0,totalEntries=0;
    std::set<int> points,curves,loops,surfaces,physicalCurves,physicalSurfaces;
    [[noreturn]] void reject() const { throw std::runtime_error("Invalid numeric sketch protocol."); }
    static bool digit(char c) { return c>='0' && c<='9'; }
    static bool letter(char c) { return (c>='A' && c<='Z') || (c>='a' && c<='z'); }
    void space()
    {
        while (position<input.size() && (input[position]==' ' || input[position]=='\n' || input[position]=='\r' || input[position]=='\t')) ++position;
    }
    bool take(char c)
    {
        space();
        if (position<input.size() && input[position]==c) { ++position; return true; }
        return false;
    }
    void expect(char c) { if (!take(c)) reject(); }
    std::string word()
    {
        space(); const auto start=position;
        while (position<input.size() && (letter(input[position]) || input[position]=='.')) ++position;
        if (start==position) reject();
        return input.substr(start,position-start);
    }
    double number()
    {
        space(); const auto start=position;
        if (position<input.size() && (input[position]=='+' || input[position]=='-')) ++position;
        std::size_t digits=0;
        while (position<input.size() && digit(input[position])) { ++position; ++digits; }
        if (position<input.size() && input[position]=='.')
        {
            ++position;
            while (position<input.size() && digit(input[position])) { ++position; ++digits; }
        }
        if (!digits) reject();
        if (position<input.size() && (input[position]=='e' || input[position]=='E'))
        {
            ++position;
            if (position<input.size() && (input[position]=='+' || input[position]=='-')) ++position;
            const auto exponentStart=position;
            while (position<input.size() && digit(input[position])) ++position;
            if (position==exponentStart) reject();
        }
        if (position-start>64) reject();
        std::istringstream stream(input.substr(start,position-start)); stream.imbue(std::locale::classic());
        double value=0;
        if (!(stream>>value) || !stream.eof() || !std::isfinite(value)) reject();
        return value;
    }
    int tag(bool signedTag=false)
    {
        const double value=number();
        if (value==0 || std::abs(value)>maxTag || (!signedTag && value<0) || std::trunc(value)!=value) reject();
        return int(value);
    }
    int declaration(std::set<int> &tags)
    {
        expect('('); const int value=tag(); expect(')'); expect('='); expect('{');
        if (tags.size()>=maxEntities || !tags.insert(value).second) reject();
        return value;
    }
    std::vector<int> references(const std::set<int> &known,bool signedTag=false)
    {
        std::vector<int> values;
        do
        {
            const int value=tag(signedTag);
            if (!known.count(std::abs(value)) || ++totalEntries>100000 || values.size()>=4096) reject();
            values.push_back(value);
        } while (take(','));
        expect('}'); expect(';'); return values;
    }
    void option(Geometry &geometry,const std::string &name)
    {
        expect('='); const double value=number(); expect(';');
        // No file paths, plugins, parser expressions, or output options are
        // accepted. These are exactly the options written by the frontend.
        const std::map<std::string,double> fixed{{"General.NumThreads",1},{"General.Terminal",1},
            {"General.SaveOptions",0},{"Mesh.MshFileVersion",2.2},{"Mesh.Binary",0},{"Mesh.Algorithm",6}};
        const auto entry=fixed.find(name);
        if (entry!=fixed.end()) { if (value!=entry->second) reject(); }
        else if (name=="Mesh.ElementOrder") { if (value!=1 && value!=2) reject(); }
        else if (name=="Mesh.MeshSizeMax") { if (!(value>0)) reject(); }
        else reject();
        if (!geometry.options.emplace(name,value).second) reject();
    }
public:
    explicit Parser(const std::string &text) : input(text) {}
    Geometry parse()
    {
        Geometry geometry;
        std::size_t statements=0;
        for (;;)
        {
            space(); if (position==input.size()) break;
            if (++statements>maxEntities) reject();
            const std::string command=word();
            if (command=="Point")
            {
                Point point; point.tag=declaration(points);
                for (int i=0;i<4;++i) { point.values[i]=number(); if (i<3) expect(','); }
                expect('}'); expect(';');
                if (std::abs(point.values[0])>2 || std::abs(point.values[1])>2 || point.values[2]!=0 || !(point.values[3]>0)) reject();
                geometry.points.push_back(point);
            }
            else if (command=="Line" || command=="Circle")
            {
                const int id=declaration(curves); const auto refs=references(points);
                if (refs.size()!=(command=="Line" ? 2u : 3u)) reject();
                geometry.curves.push_back({id,command=="Circle",refs});
            }
            else if (command=="Curve" || command=="Plane" || command=="Physical")
            {
                const std::string kind=word();
                if (command=="Curve" && kind=="Loop")
                { const int id=declaration(loops); geometry.loops.push_back({id,references(curves,true)}); }
                else if (command=="Plane" && kind=="Surface")
                { const int id=declaration(surfaces); geometry.surfaces.push_back({id,references(loops)}); }
                else if (command=="Physical" && kind=="Curve")
                { const int id=declaration(physicalCurves); geometry.physicalCurves.push_back({id,references(curves)}); }
                else if (command=="Physical" && kind=="Surface")
                { const int id=declaration(physicalSurfaces); geometry.physicalSurfaces.push_back({id,references(surfaces)}); }
                else reject();
            }
            else option(geometry,command);
        }
        if (geometry.options.size()!=8 || geometry.surfaces.empty() || geometry.physicalSurfaces.empty() || geometry.physicalCurves.empty()) reject();
        return geometry;
    }
};

void mesh(const Geometry &geometry)
{
    for (const auto &option : geometry.options) gmsh::option::setNumber(option.first,option.second);
    gmsh::model::add("range-sketch");
    for (const auto &point : geometry.points)
        gmsh::model::geo::addPoint(point.values[0],point.values[1],0,point.values[3],point.tag);
    for (const auto &curve : geometry.curves)
    {
        if (curve.circle) gmsh::model::geo::addCircleArc(curve.points[0],curve.points[1],curve.points[2],curve.tag,0,0,1);
        else gmsh::model::geo::addLine(curve.points[0],curve.points[1],curve.tag);
    }
    for (const auto &loop : geometry.loops) gmsh::model::geo::addCurveLoop(loop.entities,loop.tag);
    for (const auto &surface : geometry.surfaces) gmsh::model::geo::addPlaneSurface(surface.entities,surface.tag);
    for (const auto &group : geometry.physicalCurves) gmsh::model::geo::addPhysicalGroup(1,group.entities,group.tag);
    for (const auto &group : geometry.physicalSurfaces) gmsh::model::geo::addPhysicalGroup(2,group.entities,group.tag);
    gmsh::model::geo::synchronize();
    gmsh::model::mesh::generate(2);
    std::vector<std::size_t> nodes;
    std::vector<double> coordinates,parametric;
    gmsh::model::mesh::getNodes(nodes,coordinates,parametric);
    if (nodes.size()>220000) throw std::runtime_error("Sketch node budget exceeded.");
    std::vector<int> types;
    std::vector<std::vector<std::size_t>> elements,connectivity;
    gmsh::model::mesh::getElements(types,elements,connectivity);
    std::size_t count=0;
    for (const auto &group : elements) count+=group.size();
    if (count>200000) throw std::runtime_error("Sketch element budget exceeded.");
    gmsh::write("sketch.msh");
}

class SdkSession
{
public:
    SdkSession() { gmsh::initialize(0,nullptr,false,false); }
    ~SdkSession() { try { gmsh::finalize(); } catch (...) {} }
    SdkSession(const SdkSession &)=delete;
    SdkSession &operator=(const SdkSession &)=delete;
};
}

int main(int argc,char **)
{
    try
    {
        if (argc!=1) throw std::runtime_error("This private worker accepts no command-line arguments.");
        const auto status=std::filesystem::symlink_status("sketch.geo");
        if (!std::filesystem::is_regular_file(status) || std::filesystem::file_size("sketch.geo")>maxInputBytes)
            throw std::runtime_error("Missing or oversized private sketch input.");
        if (std::filesystem::exists(std::filesystem::symlink_status("sketch.msh")))
            throw std::runtime_error("Private sketch output already exists.");
        std::ifstream file("sketch.geo",std::ios::binary);
        if (!file) throw std::runtime_error("Cannot open private sketch input.");
        std::string input(maxInputBytes+1,'\0');
        file.read(input.data(),static_cast<std::streamsize>(input.size()));
        input.resize(static_cast<std::size_t>(file.gcount()));
        if (file.bad()) throw std::runtime_error("Cannot read private sketch input.");
        if (input.empty() || input.size()>maxInputBytes) throw std::runtime_error("Invalid private sketch input size.");
        const Geometry geometry=Parser(input).parse();
        SdkSession session;
        mesh(geometry);
        return 0;
    }
    catch (const std::exception &error) { std::cerr<<"Gmsh sketch: "<<error.what()<<'\n'; }
    catch (const std::string &error) { std::cerr<<"Gmsh SDK: "<<error<<'\n'; }
    catch (int error) { std::cerr<<"Gmsh SDK error "<<error<<'\n'; }
    catch (...) { std::cerr<<"Gmsh SDK failed.\n"; }
    return 1;
}
