#!/usr/bin/env python3
"""Generate coursework 08 through the production Gmsh TRI2 sketch path.

Requires a completed Linux build containing range-model-lib and the optional
range-gmsh-sketch SDK worker; no existing build is mutated or invoked.
"""
import argparse
import os
import re
from pathlib import Path
import shlex
import shutil
import subprocess

SOURCE = r'''
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <rml_model.h>
#include "planar_region.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <stdexcept>

QRectF bounds(const RModel &model,const RLine &line)
{
    double x0=1e30,y0=1e30,x1=-1e30,y1=-1e30;
    for(uint j=0;j<line.size();++j) {
        const auto &edge=model.getElement(line.get(j));
        for(uint k=0;k<2;++k) {
            const auto &node=model.getNode(edge.getNodeId(k));
            x0=std::min(x0,node.getX()); x1=std::max(x1,node.getX());
            y0=std::min(y0,node.getY()); y1=std::max(y1,node.getY());
        }
    }
    return QRectF(QPointF(x0,y0),QPointF(x1,y1));
}
bool same(const QRectF &a,const QRectF &b)
{
    return std::abs(a.left()-b.left())<1e-8 && std::abs(a.right()-b.right())<1e-8
        && std::abs(a.top()-b.top())<1e-8 && std::abs(a.bottom()-b.bottom())<1e-8;
}
int main(int argc,char **argv)
{
    QCoreApplication application(argc,argv);
    try {
        if(argc!=5) throw std::runtime_error("Expected source04 output08 summary edgeLength.");
        RModel source; source.read(argv[1]);
        const double h=QString(argv[4]).toDouble();
        const QVector<QPointF> outline{{0,0},{.4,0},{.4,3.3},{3.4,3.3},{6.4,3.3},{6.4,0},{6.8,0},{6.8,3.3},
            {12.8,3.3},{12.8,0},{13.2,0},{13.2,4.1},{10.55,4.1},{9.95,4.1},{8.95,4.1},{8.35,4.1},
            {4.15,4.1},{3.55,4.1},{2.55,4.1},{1.95,4.1},{0,4.1}};
        QPainterPath region(outline.first());
        for(const auto &p:outline.mid(1)) region.lineTo(p);
        region.closeSubpath();
        std::vector<QRectF> circles;
        for(double x:{2.7,3.0}) {
            const QRectF circle(x-.1,3.6,.2,.2); circles.push_back(circle);
            QPainterPath cut; cut.addEllipse(circle); region=PlanarRegion::subtract(region,cut);
        }
        RModel model; QString error;
        if(!PlanarRegion::append(model,region,&error,h,PlanarRegion::ElementFamily::Tri2,PlanarRegion::Backend::Gmsh,circles))
            throw std::runtime_error(error.toStdString());
        model.setName("141 | Gmsh TRI2 + CAD circles | adaptive seed A");
        auto &face=model.getSurface(0); const auto &originalFace=source.getSurface(0);
        face.setName("Connected concrete frame"); face.setThickness(originalFace.getThickness());
        face.setStructuralFormulation(originalFace.getStructuralFormulation()); face.setMaterial(originalFace.getMaterial());
        for(uint g=0;g<model.getNElementGroups();++g) model.getElementGroupPtr(g)->removeAllEnvironmentConditions();
        face.addEnvironmentCondition(originalFace.getEnvironmentCondition(R_ENVIRONMENT_CONDITION_G_ACCELERATION));
        uint feet=0,loads=0,cad=0; double totalForce=0; QJsonArray names;
        for(uint g=0;g<model.getNLines();++g) {
            auto &line=model.getLine(g);
            if(line.hasCadCircle()) {
                ++cad; line.setName(QString("CAD circular hole %1 | R=0.1 m").arg(cad));
                for(uint j=0;j<line.size();++j) {
                    const auto &edge=model.getElement(line.get(j));
                    for(uint k=0;k<edge.size();++k) {
                        const auto &node=model.getNode(edge.getNodeId(k)); const auto &c=line.getCadCircleCenter();
                        if(std::abs(std::hypot(node.getX()-c[0],node.getY()-c[1])-.1)>1e-11)
                            throw std::runtime_error("Generated circle lost its CAD radius.");
                    }
                }
                continue;
            }
            const QRectF target=bounds(model,line);
            for(uint old=0;old<source.getNLines();++old) {
                const auto &previous=source.getLine(old);
                if(!same(target,bounds(source,previous))) continue;
                if(previous.hasBoundaryCondition(R_BOUNDARY_CONDITION_DISPLACEMENT)) {
                    line.addBoundaryCondition(previous.getBoundaryCondition(R_BOUNDARY_CONDITION_DISPLACEMENT));
                    line.setName(previous.getName()); ++feet;
                }
                if(previous.hasBoundaryCondition(R_BOUNDARY_CONDITION_FORCE)) {
                    double minimum=1e30,maximum=0;
                    for(uint j=0;j<line.size();++j) {
                        const auto &edge=model.getElement(line.get(j));
                        const auto &a=model.getNode(edge.getNodeId(0)),&b=model.getNode(edge.getNodeId(1));
                        const double length=std::hypot(a.getX()-b.getX(),a.getY()-b.getY());
                        minimum=std::min(minimum,length); maximum=std::max(maximum,length);
                    }
                    if(maximum-minimum>1e-8) throw std::runtime_error("Load carriers must have equal lengths.");
                    auto condition=previous.getBoundaryCondition(R_BOUNDARY_CONDITION_FORCE);
                    for(const auto type:{R_VARIABLE_FORCE_X,R_VARIABLE_FORCE_Y,R_VARIABLE_FORCE_Z}) {
                        auto &component=condition.getComponent(condition.findComponentPosition(type));
                        const double total=component.getValue(0)*previous.size();
                        component.clear(); component.add(0,total/line.size());
                        if(type==R_VARIABLE_FORCE_Y) totalForce+=total;
                    }
                    line.addBoundaryCondition(condition); line.setName(previous.getName()); ++loads;
                }
            }
            if(line.hasBoundaryCondition(R_BOUNDARY_CONDITION_DISPLACEMENT) || line.hasBoundaryCondition(R_BOUNDARY_CONDITION_FORCE))
                names.append(QJsonObject{{"index",int(g)},{"name",line.getName()},{"elements",int(line.size())}});
        }
        if(feet!=3 || loads!=4 || cad!=2 || std::abs(totalForce+840)>1e-8 || model.getNSurfaces()!=1)
            throw std::runtime_error("Frame groups or cabinet load total changed.");
        model.setProblemTaskTree(source.getProblemTaskTree()); model.getTimeSolver().setEnabled(false);
        auto &cg=model.getMatrixSolverConf(RMatrixSolverConf::CG);
        cg=source.getMatrixSolverConf(RMatrixSolverConf::CG);
        model.getProblemSetup().setMeshSetup(source.getProblemSetup().getMeshSetup());
        const QString path=model.write(argv[2],false);
        RModel restored; restored.read(path);
        uint restoredCircles=0;
        for(uint g=0;g<restored.getNLines();++g) restoredCircles+=restored.getLine(g).hasCadCircle();
        if(restoredCircles!=2 || restored.getNNodes()!=model.getNNodes()) throw std::runtime_error("Model roundtrip failed.");
        QJsonObject report{{"model",path},{"source",QString(argv[1])},{"nodes",int(model.getNNodes())},
            {"tri2",int(face.size())},{"elements",int(model.getNElements())},{"lineGroups",int(model.getNLines())},
            {"pointGroups",int(model.getNPoints())},{"footGroups",int(feet)},{"loadGroups",int(loads)},
            {"cadCircles",int(cad)},{"cabinetForceY_N",totalForce},{"nominalEdgeM",h},{"groups",names},
            {"material",face.getMaterial().getName()},{"thicknessM",face.getThickness()},
            {"cgRelativeTolerance",cg.getSolverCvgValue()},{"cgIterationLimit",int(cg.getNInnerIterations())},{"cgOuterIterations",int(cg.getNOuterIterations())}};
        QFile summary(argv[3]); if(!summary.open(QIODevice::WriteOnly)) throw std::runtime_error("Cannot write summary.");
        summary.write(QJsonDocument(report).toJson());
        std::puts(QJsonDocument(report).toJson().constData()); return 0;
    } catch(const RError &error) { std::fprintf(stderr,"%s\n",qPrintable(error.getMessage())); }
      catch(const std::exception &error) { std::fprintf(stderr,"%s\n",error.what()); }
    return 1;
}
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--build-dir', type=Path, required=True)
    parser.add_argument('--run-dir', type=Path, required=True)
    parser.add_argument('--edge', type=float, default=.35)
    parser.add_argument('--output', type=Path)
    parser.add_argument('--overwrite', action='store_true', help='explicitly replace an existing generated output')
    parser.add_argument('--gmsh-library', type=Path)
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[2]
    build = args.build_dir.resolve(strict=True)
    run = args.run_dir.resolve()
    if not run.is_relative_to(root / 'artifacts'):
        parser.error('--run-dir must be inside this checkout artifacts/')
    run.mkdir(parents=True, exist_ok=True)
    output = args.output.resolve() if args.output else run / '08-gmsh-adaptive-seed-A.rbm'
    if not output.is_relative_to(root) or output.suffix != '.rbm':
        parser.error('--output must be an .rbm file inside this checkout')
    if output == root / 'src/fea/examples/coursework-141/models/04-native-sketch-seed-A.rbm':
        parser.error('the source 04 model cannot be overwritten')
    if output.exists() and not args.overwrite:
        parser.error('output exists; use a new path or explicitly pass --overwrite')
    maker = run / 'maker.cpp'
    maker.write_text(SOURCE)
    libraries = [build / group / f'lib{group}.a' for group in ('range-model-lib', 'range-base-lib')]
    libraries.append(build / 'TetGen/libTetGen.a')
    if not all(path.is_file() for path in libraries):
        parser.error('--build-dir requires completed model, base and TetGen libraries')
    command = shlex.split(os.environ.get('CXX', 'c++')) + ['-std=c++20', '-O1', '-fPIC', '-fopenmp']
    command += ['-I' + str(root / 'src' / group / 'include') for group in ('range-model-lib', 'range-base-lib')]
    command += ['-I' + str(root / 'src/fea/src'), '-I' + str(root / 'src/range-application-lib/include')]
    # Reuse the build's exported vendor/version defines instead of duplicating
    # project metadata or invoking a second CMake/Ninja build.
    definitions = re.search(r'^  DEFINES = (.*MODEL_FILE_RELEASE_VERSION[^\n]*)',
                            (build / 'build.ninja').read_text(), re.MULTILINE)
    if not definitions:
        parser.error('--build-dir must contain Ninja model compiler definitions')
    command += shlex.split(definitions.group(1))
    command += shlex.split(subprocess.check_output(['pkg-config', '--cflags', 'Qt6Gui', 'Qt6Core'], text=True))
    command += [str(maker), str(root / 'src/fea/src/planar_region.cpp'), str(root / 'src/fea/src/planar_gmsh.cpp')]
    command += [str(path) for path in libraries]
    command += shlex.split(subprocess.check_output(['pkg-config', '--libs', 'Qt6Gui', 'Qt6Core'], text=True))
    if args.gmsh_library:
        command.append(str(args.gmsh_library.resolve(strict=True)))
    else:
        import ctypes.util
        library = ctypes.util.find_library('gmsh')
        if library:
            command.append('-l:' + library)
    command += ['-lcrypto', '-o', str(run / 'maker')]
    env = os.environ.copy()
    for key in ('HOME', 'APPDATA', 'XDG_CONFIG_HOME', 'XDG_CACHE_HOME', 'XDG_DATA_HOME', 'XDG_STATE_HOME', 'TMPDIR', 'TMP', 'TEMP'):
        env[key] = str(run)
    with (run / 'compile.log').open('w') as log:
        subprocess.run(command, cwd=root, env=env, stdout=log, stderr=subprocess.STDOUT, check=True)
    worker = build / 'fea/range-gmsh-sketch'
    if worker.is_file():
        shutil.copy2(worker, run / worker.name)
    source = root / 'src/fea/examples/coursework-141/models/04-native-sketch-seed-A.rbm'
    with (run / 'generate.log').open('w') as log:
        subprocess.run([str(run / 'maker'), str(source), str(output), str(run / 'summary.json'), str(args.edge)],
                       cwd=run, env=env, stdout=log, stderr=subprocess.STDOUT, check=True)
    print((run / 'summary.json').read_text())


if __name__ == '__main__':
    main()
