#include "rpiezo_experiment_service.h"
#include "rpiezo_axial_experiment_service.h"
#include "rpiezo_solid_recipe.h"
#include <rstructural_piezo_layered_model_adapter.h>
#include <QJsonDocument>
#include <QCryptographicHash>
#include <QFileInfo>
#include <QRegularExpression>
#include <QUuid>
#include <rbl_error.h>
#include <cmath>
#include <limits>
#include <set>
#include <algorithm>
#include <stdexcept>

namespace {
void require(bool ok,const QString &s) {if(!ok) throw std::invalid_argument(s.toStdString());}
void keys(const QJsonObject &o,std::initializer_list<const char*> allowed) {
    std::set<QString> names; for(auto s:allowed) names.insert(QString::fromLatin1(s));
    for(auto it=o.begin();it!=o.end();++it) require(names.count(it.key()),"Unknown field: "+it.key());
}
QJsonObject object(const QJsonValue &v) {require(v.isObject(),"Expected object");return v.toObject();}
QJsonArray array(const QJsonValue &v) {require(v.isArray(),"Expected array");return v.toArray();}
double number(const QJsonValue &v) {require(v.isDouble()&&std::isfinite(v.toDouble()),"Expected finite number");return v.toDouble();}
uint integer(const QJsonValue &v) {double x=number(v);require(x>=0&&x<std::numeric_limits<uint>::max()&&std::floor(x)==x,"Expected bounded unsigned integer");return uint(x);}
QString string(const QJsonValue &v) {require(v.isString(),"Expected string");return v.toString();}
bool boolean(const QJsonValue &v) {require(v.isBool(),"Expected boolean");return v.toBool();}
void finiteTree(const QJsonValue &v,uint depth=0) {require(depth<=64,"Recipe nesting exceeds bound");if(v.isDouble())number(v);else if(v.isArray())for(auto x:v.toArray())finiteTree(x,depth+1);else if(v.isObject())for(auto x:v.toObject())finiteTree(x,depth+1);else require(v.isString()||v.isBool(),"Null or unsupported recipe value");}
template<size_t N> std::array<double,N> vector(const QJsonValue &v) {auto a=array(v);require(a.size()==N,"Vector shape mismatch");std::array<double,N> r{};for(size_t i=0;i<N;++i)r[i]=number(a[int(i)]);return r;}
template<size_t N> QJsonArray json(const std::array<double,N> &v) {QJsonArray a;for(double x:v)a.append(x);return a;}
int choice(const QJsonValue &v,std::initializer_list<const char*> names) {QString s=string(v);int i=0;for(auto n:names){if(s==QString::fromLatin1(n))return i;++i;}throw std::invalid_argument(("Unsupported choice: "+s).toStdString());}
void numericVector(const QJsonValue &v,uint n) {auto a=array(v);require(a.size()==n,"Controller vector shape mismatch");for(auto x:a)number(x);}
void matrix(const QJsonValue &v,uint rows,uint columns) {auto a=array(v);require(a.size()==rows,"Controller matrix row mismatch");for(auto x:a)numericVector(x,columns);}
void externalConnection(const QJsonObject &c) {
    keys(c,{"transport","executable","args","cwd","dependencies","algorithm","handshakeTimeout","requestTimeout","maxLineBytes","host","port","expectedIdentity"});
    const auto transport=string(c["transport"]);require(transport=="stdio"||transport=="tcp","Unknown external transport");
    auto algorithm=object(c["algorithm"]);keys(algorithm,{"id","version"});require(!string(algorithm["id"]).isEmpty()&&!string(algorithm["version"]).isEmpty(),"External algorithm identity is required");
    if(transport=="stdio"){require(QFileInfo(string(c["executable"])).isAbsolute(),"Choose an absolute external executable");if(c.contains("args"))for(auto arg:array(c["args"]))string(arg);if(c.contains("cwd"))require(QFileInfo(string(c["cwd"])).isAbsolute(),"External working directory must be absolute");}
    else {auto host=string(c["host"]);require(host=="127.0.0.1"||host=="localhost"||host=="::1","External TCP is restricted to localhost");require(integer(c["port"])>0&&integer(c["port"])<=65535,"Invalid external TCP port");}
    if(c.contains("dependencies"))for(auto dep:array(c["dependencies"]))require(QFileInfo(string(dep)).isAbsolute(),"External dependencies must use absolute paths");
    for(const char *key:{"handshakeTimeout","requestTimeout"})if(c.contains(key))require(number(c[key])>0&&number(c[key])<=50,"External timeout must be within the 60-second native operation budget");
    if(c.contains("maxLineBytes"))require(integer(c["maxLineBytes"])>=256&&integer(c["maxLineBytes"])<=16*1024*1024,"External line bound must be 256 bytes..16 MiB");
    if(c.contains("expectedIdentity"))object(c["expectedIdentity"]);
}
void controllerShape(const QJsonObject &c,const QJsonObject &design,const RStructuralPiezoLayeredSetup &s) {
    QString kind=string(c["kind"]);QStringList common{"kind","controlEveryFESteps","stateSource","selectedOutputs","voltageLower","voltageUpper","deltaVoltageLimits"},extra,required;
    if(kind=="external"){extra={"external"};required={"external"};auto e=object(c["external"]);keys(e,{"connection","seed","initialState"});externalConnection(object(e["connection"]));if(e.contains("seed"))integer(e["seed"]);if(e.contains("initialState"))object(e["initialState"]);}
    if(kind=="velocity_feedback"){extra={"gain","reference","bias"};required={"gain"};}
    if(kind=="PI"){extra={"kp","ki","reference","bias"};required={"kp","ki"};}
    if(kind=="PD"||kind=="PID"){extra={"kp","kd","reference","bias","derivativeFilterAlpha"};required={"kp","kd","derivativeFilterAlpha"};if(kind=="PID"){extra.append("ki");required.append("ki");}}
    if(kind=="discrete_state_space"){extra={"Ac","Bc","Cc","Dc","initialState","reference","bias","samplingPeriod","inputUnits","outputUnits"};required={"Ac","Bc","Cc","Dc","samplingPeriod","inputUnits","outputUnits"};}
    if (kind=="LQR" || kind=="MPC") {
        extra={"Q","R","stateReference","observer"};
        required={"Q","R"};
        if (kind=="MPC") {
            extra.append({"Qf","horizon","controlHorizon","verificationTolerance","maxIterations"});
            required.append({"Qf","horizon","voltageLower","voltageUpper","deltaVoltageLimits"});
        }
    }
    for(auto it=c.begin();it!=c.end();++it)require(common.contains(it.key())||extra.contains(it.key()),"Irrelevant controller field: "+it.key());for(auto key:required)require(c.contains(key),"Missing controller field: "+key);
    if(c.contains("stateSource"))choice(c["stateSource"],{"full_fe","sensor_only"});
    std::set<QString> ids;for(auto v:design["outputs"].toArray())ids.insert(v.toObject()["id"].toString());for(const auto &port:s.ports)if(port.readout.readout!=RStructuralPiezoReadoutMode::None)require(ids.insert(port.readout.portId).second,"Duplicate physical output ID");uint p=uint(ids.size()),m=0;for(auto port:s.ports)if(port.readout.role!=RStructuralPiezoPortRole::Sensor)++m;
    if(c.contains("selectedOutputs")){std::set<QString> used;for(auto x:array(c["selectedOutputs"])){QString id=string(x);require(ids.count(id)&&used.insert(id).second,"Invalid selected controller output");}p=uint(used.size());}
    if(kind!="none"&&kind!="LQR"&&kind!="MPC")require(p>0,"Feedback controller requires outputs");
    for(auto key:{"reference","bias","voltageLower","voltageUpper","deltaVoltageLimits"})if(c.contains(key))numericVector(c[key],QString(key)=="reference"?p:m);
    require(c.contains("voltageLower")==c.contains("voltageUpper"),"Voltage limits require both bounds");if(c.contains("voltageLower"))for(uint i=0;i<m;++i)require(number(c["voltageLower"].toArray()[int(i)])<number(c["voltageUpper"].toArray()[int(i)]),"Invalid voltage envelope");if(c.contains("deltaVoltageLimits"))for(auto x:c["deltaVoltageLimits"].toArray())require(number(x)>0,"Invalid voltage rate limit");
    for(auto key:{"gain","kp","ki","kd"})if(c.contains(key)){if(c[key].isDouble())require(m==1&&p==1,"Scalar gain requires one input/output");else matrix(c[key],m,p);}
    if(c.contains("derivativeFilterAlpha")){double a=number(c["derivativeFilterAlpha"]);require(a>=0&&a<1,"Invalid derivative filter alpha");}
    if(kind=="discrete_state_space"){uint n=uint(array(c["Ac"]).size());require(n>0,"Empty controller state");matrix(c["Ac"],n,n);matrix(c["Bc"],n,p);matrix(c["Cc"],m,n);matrix(c["Dc"],m,p);if(c.contains("initialState"))numericVector(c["initialState"],n);require(number(c["samplingPeriod"])>0,"Invalid controller period");require(array(c["inputUnits"]).size()==p&&array(c["outputUnits"]).size()==m,"Controller units shape mismatch");for(auto unit:c["outputUnits"].toArray())require(string(unit)=="V","Controller output must use V");}
    if (kind=="LQR" || kind=="MPC") {
        const uint n=uint(array(c["Q"]).size());
        require(n>0,"Empty state cost");
        matrix(c["Q"],n,n);
        matrix(c["R"],m,m);
        if (c.contains("stateReference")) numericVector(c["stateReference"],n);
        if (kind=="MPC") {
            matrix(c["Qf"],n,n);
            const uint horizon=integer(c["horizon"]);
            require(horizon>0,"Invalid MPC prediction horizon");
            if (c.contains("controlHorizon")) {
                const uint moves=integer(c["controlHorizon"]);
                require(moves>0 && moves<=horizon,"MPC control horizon must be between one and the prediction horizon");
            }
        }
        if (c.contains("observer")) {
            auto o=object(c["observer"]);
            keys(o,{"processCovariance","measurementCovariance","initialPrior"});
            require(c["stateSource"].toString()=="sensor_only","Observer requires sensor_only");
            matrix(o["processCovariance"],n,n);
            matrix(o["measurementCovariance"],p,p);
            if (o.contains("initialPrior")) numericVector(o["initialPrior"],n);
        }
    }
}
QJsonObject si() {return {{"system","SI"},{"elasticity","Pa"},{"compliance","1/Pa"},{"stressCoupling","C/m^2"},{"strainCoupling","m/V"},{"permittivity","F/m"},{"density","kg/m^3"},{"length","m"},{"time","s"},{"force","N"},{"voltage","V"},{"charge","C"},{"rotation","rad"}};}
std::vector<RElementGroup*> groups(RModel &m) {std::vector<RElementGroup*> g;for(uint i=0;i<m.getNPoints();++i)g.push_back(&m.getPoint(i));for(uint i=0;i<m.getNLines();++i)g.push_back(&m.getLine(i));for(uint i=0;i<m.getNSurfaces();++i)g.push_back(&m.getSurface(i));for(uint i=0;i<m.getNVolumes();++i)g.push_back(&m.getVolume(i));return g;}
QJsonArray legacy(RModel &m,bool remove) {
    QJsonArray result;for(auto g:groups(m)) {
        for(uint i=0;i<g->getNBoundaryConditions();++i)result.append(QJsonObject{{"groupPhysicalId",double(g->getPhysicalId())},{"kind","boundary"},{"type",int(g->getBoundaryCondition(i).getType())}});
        for(uint i=0;i<g->getNInitialConditions();++i)result.append(QJsonObject{{"groupPhysicalId",double(g->getPhysicalId())},{"kind","initial"},{"type",int(g->getInitialCondition(i).getType())}});
        for(uint i=0;i<g->getNEnvironmentConditions();++i)result.append(QJsonObject{{"groupPhysicalId",double(g->getPhysicalId())},{"kind","environment"},{"type",int(g->getEnvironmentCondition(i).getType())}});
        if(remove) {while(g->getNBoundaryConditions())g->removeBoundaryCondition(uint(0));while(g->getNInitialConditions())g->removeInitialCondition(uint(0));while(g->getNEnvironmentConditions())g->removeEnvironmentCondition(uint(0));}
    }return result;
}
RStructuralPiezoLayeredSetup parse(const QJsonObject &r,bool axial=false) {
    RStructuralPiezoLayeredSetup s;s.enabled=true;
    if(!axial)s.family=static_cast<RStructuralPiezoLayeredModelFamily>(choice(r["family"],{"planarBeam","flatPlate","solid3D"}));
    auto f=object(r["frame"]);keys(f,{"origin","ex","ey","ez"});s.frame.origin=vector<3>(f["origin"]);s.frame.ex=vector<3>(f["ex"]);s.frame.ey=vector<3>(f["ey"]);s.frame.ez=vector<3>(f["ez"]);
    for(auto value:array(r["materials"])) {auto o=object(value);keys(o,{"materialId","form","elasticityOrCompliance","coupling","permittivity","density","piezoelectric","sourceKind","sourceId","sourceSha256","notes"});RStructuralPiezoLayeredMaterial m;
        m.materialId=string(o["materialId"]);m.form=static_cast<RStructuralPiezoMaterialForm>(choice(o["form"],{"stressCharge","strainCharge"}));m.elasticityOrCompliance=vector<36>(o["elasticityOrCompliance"]);m.coupling=vector<18>(o["coupling"]);m.permittivity=vector<9>(o["permittivity"]);m.density=number(o["density"]);m.piezoelectric=boolean(o["piezoelectric"]);m.sourceKind=static_cast<RStructuralPiezoMaterialSourceKind>(choice(o["sourceKind"],{"example","vendor","calibration"}));m.sourceId=string(o["sourceId"]);m.sourceSha256=string(o["sourceSha256"]);if(o.contains("notes"))m.notes=string(o["notes"]);s.materials.push_back(m);
    }
    if(!axial)for(auto value:array(r["members"])) {auto o=object(value);keys(o,{"physicalElementId","layers"});RStructuralPiezoLayeredModelMember m;m.physicalElementId=integer(o["physicalElementId"]);
        for(auto v:array(o["layers"])) {auto l=object(v);keys(l,{"materialId","lowerZ","upperZ","width","portId","polarity","coverage"});RStructuralPiezoLayeredModelLayer x;x.materialId=string(l["materialId"]);x.lowerZ=number(l["lowerZ"]);x.upperZ=number(l["upperZ"]);x.width=number(l["width"]);x.portId=string(l["portId"]);double p=number(l["polarity"]);require(p==1||p==-1,"Invalid polarity");x.polarity=int(p);x.coverage=vector<4>(l["coverage"]);m.layers.push_back(x);}s.members.push_back(m);
    }
    for(auto value:array(r["ports"])) {auto o=object(value);keys(o,{"portId","role","readout","Cf","amplifierPolarity","Qref","VoutBias","initialValue"});RStructuralPiezoLayeredPort p;p.readout.portId=string(o["portId"]);p.readout.role=static_cast<RStructuralPiezoPortRole>(choice(o["role"],{"actuator","sensor","actuatorSensor"}));p.readout.readout=static_cast<RStructuralPiezoReadoutMode>(choice(o["readout"],{"none","openCircuitVoltage","shortCircuitCharge","idealChargeAmplifier","actuatorCharge"}));p.initialValue=number(o["initialValue"]);if(o.contains("Cf"))p.readout.Cf=number(o["Cf"]);if(o.contains("amplifierPolarity")){double x=number(o["amplifierPolarity"]);require(x==1||x==-1,"Invalid amplifier polarity");p.readout.amplifierPolarity=int(x);}if(o.contains("Qref"))p.readout.Qref=number(o["Qref"]);if(o.contains("VoutBias"))p.readout.VoutBias=number(o["VoutBias"]);s.ports.push_back(p);}
    for(auto value:array(r["supports"])) {auto o=object(value);keys(o,{"physicalNodeId","dof","value"});s.supports.push_back({integer(o["physicalNodeId"]),static_cast<RStructuralPiezoPhysicalDof>(choice(o["dof"],{"UX","UY","UZ","RX","RY","RZ"})),number(o["value"])});}
    const auto fields=[&](const char *name,std::vector<RStructuralPiezoLayeredNodeField> &out){for(auto value:array(r[name])){auto o=object(value);keys(o,{"physicalNodeId","values"});out.push_back({integer(o["physicalNodeId"]),vector<6>(o["values"])});}};
    fields("backgroundForces",s.backgroundForces);fields("initialDisplacements",s.initialDisplacements);fields("initialVelocities",s.initialVelocities);
    auto w=object(r["workpoint"]);keys(w,{"available","nodes","ports"});s.workpoint.available=boolean(w["available"]);for(auto value:array(w["nodes"])){auto o=object(value);keys(o,{"physicalNodeId","q0","f0"});s.workpoint.nodes.push_back({integer(o["physicalNodeId"]),vector<6>(o["q0"]),vector<6>(o["f0"])});}for(auto value:array(w["ports"])){auto o=object(value);keys(o,{"portId","V0","Q0"});s.workpoint.ports.push_back({string(o["portId"]),number(o["V0"]),number(o["Q0"])});}
    auto d=object(r["damping"]);keys(d,{"kind","rayleighAlpha","rayleighBeta","uniformRatio","ratios","clusterEnds","importedDimension","importedMatrix","sourceId","sourceSha256"});s.damping.kind=static_cast<RStructuralPiezoDampingKind>(choice(d["kind"],{"none","rayleigh","uniformModal","perMode","perCluster","imported"}));
    if(d.contains("rayleighAlpha"))s.damping.rayleighAlpha=number(d["rayleighAlpha"]);if(d.contains("rayleighBeta"))s.damping.rayleighBeta=number(d["rayleighBeta"]);if(d.contains("uniformRatio"))s.damping.uniformRatio=number(d["uniformRatio"]);if(d.contains("ratios"))for(auto x:array(d["ratios"]))s.damping.ratios.push_back(number(x));if(d.contains("clusterEnds"))for(auto x:array(d["clusterEnds"]))s.damping.clusterEnds.push_back(integer(x));if(d.contains("importedDimension"))s.damping.importedDimension=integer(d["importedDimension"]);if(d.contains("importedMatrix"))for(auto x:array(d["importedMatrix"]))s.damping.importedMatrix.push_back(number(x));if(d.contains("sourceId"))s.damping.sourceId=string(d["sourceId"]);if(d.contains("sourceSha256"))s.damping.sourceSha256=string(d["sourceSha256"]);
    auto c=object(r["controller"]);keys(c,{"kind","controlEveryFESteps","stateSource","selectedOutputs","voltageLower","voltageUpper","deltaVoltageLimits","gain","kp","ki","kd","reference","bias","derivativeFilterAlpha","Ac","Bc","Cc","Dc","initialState","samplingPeriod","inputUnits","outputUnits","Q","R","Qf","horizon","controlHorizon","stateReference","observer","verificationTolerance","maxIterations","external"});choice(c["kind"],{"none","PI","PD","PID","velocity_feedback","discrete_state_space","LQR","MPC","external"});if(c.contains("controlEveryFESteps"))require(integer(c["controlEveryFESteps"])>0,"Invalid controller sampling interval");
    auto e=object(r["excitation"]);keys(e,{"channels","externalFunctions","externalSources"});RPiezoExperimentDeclarations::forceChannels(e);std::set<QString> channels;for(auto value:array(e["channels"])){auto o=object(value);keys(o,{"channelId","unit","terms"});QString id=string(o["channelId"]);require(channels.insert(id).second,"Duplicate force channel");RPiezoExperimentDeclarations::forceDirection(o,axial?QString("axialRod"):string(r["family"]),s.frame);for(auto term:array(o["terms"])){auto t=object(term);QString kind=string(t["kind"]);if(kind=="constant"){keys(t,{"kind","value"});number(t["value"]);}else if(kind=="sine"){keys(t,{"kind","amplitude","frequencyHz","phaseRad"});number(t["amplitude"]);require(number(t["frequencyHz"])>=0,"Negative frequency");number(t["phaseRad"]);}else if(kind=="expression"){keys(t,{"kind","expression"});require(string(t["expression"]).size()<=4096,"Expression too long");}else if(kind=="chirp"){keys(t,{"kind","amplitude","startTime","duration","startFrequencyHz","endFrequencyHz","phaseRad"});number(t["amplitude"]);number(t["startTime"]);require(number(t["duration"])>0&&number(t["startFrequencyHz"])>=0&&number(t["endFrequencyHz"])>=0,"Invalid chirp");number(t["phaseRad"]);}else if(kind=="smoothPulse"){keys(t,{"kind","amplitude","startTime","riseTime","holdTime","fallTime"});number(t["amplitude"]);number(t["startTime"]);require(number(t["riseTime"])>0&&number(t["fallTime"])>0&&number(t["holdTime"])>=0,"Invalid pulse");}else if(kind=="table"){keys(t,{"kind","times","values","interpolation","outOfRange"});require(string(t["interpolation"])=="linear","Invalid interpolation");choice(t["outOfRange"],{"error","hold","zero"});auto ts=array(t["times"]),vs=array(t["values"]);require(ts.size()>=2&&ts.size()==vs.size(),"Invalid force table shape");double last=-std::numeric_limits<double>::infinity();for(int i=0;i<ts.size();++i){double x=number(ts[i]);require(x>last,"Nonincreasing force table");last=x;number(vs[i]);}}else if(kind=="multisine"){keys(t,{"kind","components"});auto cs=array(t["components"]);require(!cs.isEmpty(),"Empty multisine");for(auto v:cs){auto x=object(v);keys(x,{"amplitude","frequencyHz","phaseRad"});number(x["amplitude"]);require(number(x["frequencyHz"])>=0,"Negative frequency");number(x["phaseRad"]);}}else require(false,"Unsupported excitation term");}}
    for(auto v:RPiezoExperimentDeclarations::forceChannels(e))RPiezoExperimentDeclarations::forceDirection(object(v),axial?QString("axialRod"):string(r["family"]),s.frame);
    auto design=object(r["design"]);keys(design,{"modeIndices","outputs"});if(design.contains("modeIndices")){std::set<uint> modes;for(auto x:array(design["modeIndices"]))require(modes.insert(integer(x)).second,"Duplicate mode index");require(!modes.empty(),"Empty selected modes");}std::set<QString> outputs;for(auto v:array(design["outputs"])){auto o=object(v);keys(o,{"id","physicalNodeId","quantity","dof","unit"});integer(o["physicalNodeId"]);int q=choice(o["quantity"],{"displacement","velocity","acceleration"});choice(o["dof"],{"X","Y","Z","RX","RY","RZ"});bool rot=string(o["dof"]).startsWith('R');QString expected=rot?"rad":"m";if(q==1)expected+="/s";if(q==2)expected+="/s^2";if(o.contains("unit"))require(string(o["unit"])==expected,"Output unit mismatch");QString id=string(o["id"]);require(!id.isEmpty()&&outputs.insert(id).second,"Empty or duplicate output ID");}
    s.controllerConfiguration=QJsonDocument(c).toJson(QJsonDocument::Compact);s.excitationConfiguration=QJsonDocument(e).toJson(QJsonDocument::Compact);s.designConfiguration=QJsonDocument(design).toJson(QJsonDocument::Compact);if(!axial)s.validate();return s;
}
}

namespace RPiezoExperimentDeclarations {
QJsonArray forceChannels(const QJsonObject &e) {
    keys(e,{"channels","externalFunctions","externalSources"});auto result=array(e["channels"]);std::set<QString> functions;
    std::set<QString> owned;
    if(e.contains("externalSources"))for(auto value:array(e["externalSources"])){
        auto source=object(value);keys(source,{"connection","channelIds","sampleEveryFESteps","seed","initialState"});externalConnection(object(source["connection"]));
        if(source.contains("sampleEveryFESteps"))require(integer(source["sampleEveryFESteps"])>0,"Invalid external excitation sampling stride");if(source.contains("seed"))integer(source["seed"]);if(source.contains("initialState"))object(source["initialState"]);
        auto ids=array(source["channelIds"]);require(!ids.isEmpty(),"External excitation requires at least one mapped force port");
        for(auto id:ids){auto name=string(id);require(owned.insert(name).second,"External force port has multiple owners");result.append(QJsonObject{{"channelId",name},{"unit",name.section(':',-1).startsWith('R')?"N m":"N"}});}
    }
    if(!e.contains("externalFunctions"))return result;
    const auto sha=[](const QJsonValue &v){require(QRegularExpression("^[0-9a-f]{64}$").match(string(v)).hasMatch(),"Invalid SHA-256 source identity");};
    for(auto value:array(e["externalFunctions"])){auto o=object(value);keys(o,{"sourcePath","functionName","sourceSha256","dependencyFiles","environment","channels","missingPolicy","cacheExactTime"});
        auto path=string(o["sourcePath"]),name=string(o["functionName"]);require(QFileInfo(path).isAbsolute()&&path.endsWith(".py",Qt::CaseInsensitive),"External sourcePath must be an absolute Python file");require(QRegularExpression("^[A-Za-z_][A-Za-z0-9_]*$").match(name).hasMatch(),"Invalid external function name");require(functions.insert(path+"\n"+name).second,"Duplicate external function");sha(o["sourceSha256"]);
        std::set<QString> deps;for(auto item:array(o["dependencyFiles"])){auto d=object(item);keys(d,{"path","sha256"});auto dep=string(d["path"]);require(QFileInfo(dep).isAbsolute()&&deps.insert(dep).second&&dep!=path,"Invalid or duplicate external dependency");sha(d["sha256"]);}
        auto env=object(o["environment"]);keys(env,{"pythonVersion","numpyVersion","scipyVersion"});for(const char *key:{"pythonVersion","numpyVersion","scipyVersion"})require(!string(env[key]).isEmpty(),"Missing external environment identity");
        auto cs=array(o["channels"]);require(!cs.isEmpty(),"External function requires channels");std::set<QString> ids;for(auto c:cs){auto v=object(c);keys(v,{"channelId","unit"});require(ids.insert(string(v["channelId"])).second,"Duplicate external function force channel");string(v["unit"]);result.append(v);}
        choice(o["missingPolicy"],{"error","zero"});boolean(o["cacheExactTime"]);
    }return result;
}
std::array<double,6> forceDirection(const QJsonObject &o,const QString &family,const RStructuralPiezoLayeredFrame &frame) {
    auto parts=string(o["channelId"]).split(':');bool local=parts.size()==4&&parts[2]=="local";
    require((parts.size()==3||local)&&parts[0]=="node","Invalid force binding");bool ok=false;uint node=parts[1].toUInt(&ok);require(ok&&node>0,"Invalid force node");
    const auto axis=parts.back();int component=choice(axis,local?std::initializer_list<const char*>{"EX","EY","EZ","RX","RY","RZ"}:std::initializer_list<const char*>{"X","Y","Z","RX","RY","RZ"});
    require(string(o["unit"])==(component<3?"N":"N m"),"Force unit mismatch");
    if(family=="axialRod")require(!local&&component<3,"Axial force channels support global X/Y/Z only");
    else if(family=="solid3D"){require(component<3,"Solid force channels support translations only");}
    else {require(family=="planarBeam"||family=="flatPlate","Unknown force source family");if(local)require(family=="planarBeam"?(component==0||component==2||component==4):component!=5,"Unsupported source-family local force/moment axis");}
    std::array<double,6> direction{};if(!local)direction[size_t(component)]=1;
    else {const auto &basis=component%3==0?frame.ex:component%3==1?frame.ey:frame.ez;for(size_t i=0;i<3;++i)direction[3*size_t(component/3)+i]=basis[i];}return direction;
}
RStructuralPiezoLayeredSetup parseAxialCommon(const QJsonObject &r) { return parse(r,true); }
void validateController(const QJsonObject &r,const RStructuralPiezoLayeredSetup &s) { controllerShape(object(r["controller"]),object(r["design"]),s); }
}

RModel RPiezoExperimentService::templateCandidate(const RModel &source,const QJsonObject &a) {
    if(a["kind"].toString()=="solidHex"||a["kind"].toString()=="solidTet")return RPiezoSolidRecipe::templateCandidate(source,a);
    if(a["kind"].toString()=="axialTruss")return RPiezoAxialExperimentService::templateCandidate(source,a);
    require(source.getNNodes()==0&&source.getNElements()==0,"Templates require an empty model");keys(a,{"kind","length","width","thickness","elements"});int kind=choice(a["kind"],{"cantileverBeam","flatPlate"});double length=number(a["length"]),width=number(a["width"]),thickness=number(a["thickness"]);uint count=integer(a["elements"]);require(length>0&&width>0&&thickness>0&&count>0&&count<=100,"Invalid template dimensions or count");RModel m=source;
    for(uint i=0;i<=count;++i){m.addNode(RNode(length*i/count,0,0));if(kind)m.addNode(RNode(length*i/count,width,0));}
    for(uint i=0;i<count;++i){RElement e(kind?R_ELEMENT_QUAD1:R_ELEMENT_BEAM1);if(kind){e.setNodeId(0,2*i);e.setNodeId(1,2*i+2);e.setNodeId(2,2*i+3);e.setNodeId(3,2*i+1);}else{e.setNodeId(0,i);e.setNodeId(1,i+1);}m.addElement(e,true,0);}
    // Recompiling the same template during approval must reproduce the host
    // group's material identity, which participates in the candidate hash.
    const QUuid materialNamespace(QStringLiteral("{8a77ab93-7261-5a59-a10f-0f218b8a7505}"));
    auto &group = kind ? static_cast<RElementGroup &>(m.getSurface(0))
                       : static_cast<RElementGroup &>(m.getLine(0));
    const QByteArray identity = "range-fea/piezo-layered-template/v1/"
        + a.value("kind").toString().toUtf8() + '/' + QByteArray::number(group.getPhysicalId());
    group.getMaterial().setID(QUuid::createUuidV5(materialNamespace, identity));
    return m;
}

QJsonObject RPiezoExperimentService::exampleRecipe(const RModel &source,const QString &family,const QJsonArray &selection) {
    if(family=="solid3D"||RPiezoSolidRecipe::supports(source)){try {
        if(!source.getNElements()&&!source.getNNodes()){QJsonObject t{{"kind","solidHex"},{"length",1.},{"width",.1},{"thickness",.01},{"patchThickness",.0005},{"elements",4}};auto r=RPiezoSolidRecipe::example(RPiezoSolidRecipe::templateCandidate(source,t),selection);r["template"]=t;r["replaceLegacyConditions"]=true;return r;}
        require(family.isEmpty()||family=="solid3D","Solid source family mismatch");return RPiezoSolidRecipe::example(source,selection);
    }catch(...){return {};}}
    if(family=="axialRod")return RPiezoAxialExperimentService::exampleRecipe(source,selection);
    if(family.isEmpty())for(uint i=0;i<source.getNElements();++i)if(source.getElement(i).getType()==R_ELEMENT_TRUSS1)return RPiezoAxialExperimentService::exampleRecipe(source,selection);
    try {
        if(!source.getNNodes()&&!source.getNElements()) {
            bool plate=family=="flatPlate";require(family.isEmpty()||family=="planarBeam"||plate,"Unsupported template family");QJsonObject t{{"kind",plate?"flatPlate":"cantileverBeam"},{"length",1.0},{"width",.1},{"thickness",.01},{"elements",4}};
            auto recipe=exampleRecipe(templateCandidate(source,t),plate?"flatPlate":"planarBeam",selection);if(!recipe.isEmpty()){recipe["template"]=t;recipe["replaceLegacyConditions"]=true;}return recipe;
        }
        require(source.getNElements()>0&&source.getNNodes()>1,"Incomplete source topology");bool plate=source.getElement(0).getType()==R_ELEMENT_QUAD1;auto type=plate?R_ELEMENT_QUAD1:R_ELEMENT_BEAM1;for(uint i=0;i<source.getNElements();++i)require(source.getElement(i).getType()==type,"Only homogeneous BEAM1 or QUAD1 meshes supported");QString name=plate?"flatPlate":"planarBeam";require(family.isEmpty()||family==name,"Family mismatches actual source");
        using V=std::array<double,3>;const auto node=[&](uint i){const auto &n=source.getNode(i);return V{{n.getX(),n.getY(),n.getZ()}};};const auto sub=[](V a,V b){for(int i=0;i<3;++i)a[i]-=b[i];return a;};const auto dot=[](V a,V b){double x=0;for(int i=0;i<3;++i)x+=a[i]*b[i];return x;};const auto cross=[](V a,V b){return V{{a[1]*b[2]-a[2]*b[1],a[2]*b[0]-a[0]*b[2],a[0]*b[1]-a[1]*b[0]}};};const auto unit=[&](V a){double l=std::sqrt(dot(a,a));require(l>1e-12&&std::isfinite(l),"Degenerate geometry");for(double &x:a)x/=l;return a;};const auto &first=source.getElement(0);V origin=node(first.getNodeId(0)),ex=unit(sub(node(first.getNodeId(1)),origin)),ey{},ez{};
        if(plate){ez=unit(cross(ex,sub(node(first.getNodeId(3)),origin)));ey=unit(cross(ez,ex));}
        else {V globalY{{0,1,0}};if(std::abs(dot(ex,globalY))>.9)globalY={{0,0,1}};ey=unit(sub(globalY,V{{ex[0]*dot(ex,globalY),ex[1]*dot(ex,globalY),ex[2]*dot(ex,globalY)}}));ez=unit(cross(ex,ey));}
        double minX=std::numeric_limits<double>::infinity(),maxX=-minX;uint tip=0;for(uint i=0;i<source.getNNodes();++i){V v=sub(node(i),origin);double x=dot(v,ex);require(std::abs(dot(v,plate?ez:ey))<=1e-9*std::max(1.,std::sqrt(dot(v,v))),"Source is outside inferred plane");if(x>maxX){maxX=x;tip=i;}minX=std::min(minX,x);}
        require(maxX>minX,"Degenerate model extent");std::set<uint> selected;for(auto value:selection)require(selected.insert(integer(value)).second,"Duplicate selected member");std::set<uint> actual;for(uint i=0;i<source.getNElements();++i)actual.insert(source.getElementPhysicalId(i));for(uint id:selected)require(actual.count(id),"Unknown selected member");
        QJsonArray materials;auto native=RStructuralPiezoContinuumMaterial::isotropic(7e10,.3,2700);RStructuralPiezoLayeredMaterial host;host.materialId="host";host.elasticityOrCompliance=native.elasticity;host.density=2700;auto active=host;active.materialId="examplePiezo";active.piezoelectric=true;active.density=7500;active.coupling[12]=.1;active.coupling[13]=.1;active.permittivity={{1e-8,0,0,0,1e-8,0,0,0,1e-8}};
        for(const auto &m:{host,active}){QJsonObject o{{"materialId",m.materialId},{"form","stressCharge"},{"elasticityOrCompliance",json(m.elasticityOrCompliance)},{"coupling",json(m.coupling)},{"permittivity",json(m.permittivity)},{"density",m.density},{"piezoelectric",m.piezoelectric},{"sourceKind","example"},{"sourceId","range-fea/synthetic-SI/"+m.materialId+"/v1"},{"notes","Synthetic SI demonstration data; not a vendor datasheet, calibration or hardware qualification"}};o["sourceSha256"]=QString::fromLatin1(QCryptographicHash::hash(QJsonDocument(o).toJson(QJsonDocument::Compact),QCryptographicHash::Sha256).toHex());materials.append(o);}
        const auto layer=[plate](QString mat,double lo,double hi,QString port){return QJsonObject{{"materialId",mat},{"lowerZ",lo},{"upperZ",hi},{"width",plate?1.:.1},{"portId",port},{"polarity",1},{"coverage",QJsonArray{-1,1,-1,1}}};};QJsonArray members;for(uint i=0;i<source.getNElements();++i){uint id=source.getElementPhysicalId(i);QJsonArray layers{layer("host",-.005,.005,"")};if(selected.empty()||selected.count(id)){layers.append(layer("examplePiezo",.005,.0055,"drive"));layers.append(layer("examplePiezo",-.0055,-.005,"sense"));}members.append(QJsonObject{{"physicalElementId",double(id)},{"layers",layers}});}
        const auto alignedAxis=[](V v){for(int i=0;i<3;++i)if(std::abs(std::abs(v[i])-1)<1e-12)return i;return -1;};int normal=alignedAxis(plate?ez:ey);const char *physicalDofs[]={"UX","UY","UZ","RX","RY","RZ"};QJsonArray supports;for(uint i=0;i<source.getNNodes();++i)if(std::abs(dot(sub(node(i),origin),ex)-minX)<=1e-10){if(!plate&&i!=first.getNodeId(0))continue;for(int d=0;d<6;++d){if(normal>=0&&((plate&&d==normal+3)||(!plate&&(d==normal||(d>=3&&d!=normal+3)))))continue;supports.append(QJsonObject{{"physicalNodeId",double(source.getNodePhysicalId(i))},{"dof",physicalDofs[d]},{"value",0.}});}}
        int axis=0;for(int i=1;i<3;++i)if(std::abs(ez[i])>std::abs(ez[axis]))axis=i;const char *dofs[]={"X","Y","Z"};QJsonArray outputs;int index=0;for(const char *q:{"displacement","velocity","acceleration"})outputs.append(QJsonObject{{"id",QString("tip_%1").arg(q)},{"physicalNodeId",double(source.getNodePhysicalId(tip))},{"dof",dofs[axis]},{"quantity",q},{"unit",index++==0?"m":index==2?"m/s":"m/s^2"}});
        return {{"family",name},{"frame",QJsonObject{{"origin",json(origin)},{"ex",json(ex)},{"ey",json(ey)},{"ez",json(ez)}}},{"materials",materials},{"members",members},{"ports",QJsonArray{QJsonObject{{"portId","drive"},{"role","actuator"},{"readout","actuatorCharge"},{"initialValue",0.}},QJsonObject{{"portId","sense"},{"role","sensor"},{"readout","openCircuitVoltage"},{"initialValue",0.}}}},{"supports",supports},{"backgroundForces",QJsonArray{}},{"initialDisplacements",QJsonArray{}},{"initialVelocities",QJsonArray{}},{"workpoint",QJsonObject{{"available",false},{"nodes",QJsonArray{}},{"ports",QJsonArray{}}}},{"damping",QJsonObject{{"kind","none"}}},{"controller",QJsonObject{{"kind","none"}}},{"excitation",QJsonObject{{"channels",QJsonArray{}}}},{"design",QJsonObject{{"outputs",outputs}}},{"dt",.001},{"steps",100},{"units",si()},{"replaceLegacyConditions",false}};
    }catch(...){return {};}
}

RPiezoExperimentService::Result RPiezoExperimentService::preview(const RModel &source,const QJsonObject &r) {
    if(r["family"].toString()=="axialRod")return RPiezoAxialExperimentService::preview(source,r);
    Result result;result.candidate=source;try {
        finiteTree(r);keys(r,{"family","frame","materials","members","ports","supports","backgroundForces","initialDisplacements","initialVelocities","workpoint","damping","controller","excitation","design","dt","steps","units","replaceLegacyConditions","template"});require(object(r["units"])==si(),"Recipe must declare exact SI units");auto setup=parse(r);double dt=number(r["dt"]);uint steps=integer(r["steps"]);require(dt>0&&steps>0&&steps<=1000000,"Invalid integration grid");
        controllerShape(object(r["controller"]),object(r["design"]),setup);RModel candidate=r.contains("template")?templateCandidate(source,object(r["template"])):source;
        const auto mask=source.getProblemTaskTree().getProblemTypeMask();require((mask&~(R_PROBLEM_STRESS|R_PROBLEM_STRESS_MODAL))==0,"Unsupported source analysis");
        bool replace=r.contains("replaceLegacyConditions")?boolean(r["replaceLegacyConditions"]):false;auto removed=legacy(candidate,false);require(removed.isEmpty()||replace,"Legacy conditions require explicit replaceLegacyConditions=true; all old loads/supports will be replaced");if(replace)legacy(candidate,true);
        auto &p=candidate.getProblemSetup();p.setRestart(false);p.setStructuralDynamicsRestartData({});p.setStructuralTrussDynamicsRestartData({});p.setStructuralPiezoLayeredRestart({});p.getStructuralNativeControlState()={};
        candidate.clearResults();candidate.clearEntityVariableData();RProblemTaskItem task;task.setNIterations(1);task.addChild(RProblemTaskItem(R_PROBLEM_STRESS));candidate.setProblemTaskTree(task);p.setMassMatrixType(RMassMatrixType::Consistent);p.getStructuralDynamicsSetup()={};auto &d=p.getStructuralDynamicsSetup();d.setEnabled(true);d.setTimeStep(dt);d.setNSteps(steps);
        double start=source.getTimeSolver().getInputStartTime();require(std::isfinite(start),"Nonfinite source clock");double initial=start-dt;require(std::isfinite(initial),"Invalid initial time");std::vector<double> times;for(uint i=0;i<steps;++i){double t=initial+double(i+1)*dt;require(std::isfinite(t)&&(times.empty()||t>times.back()),"Integration clock cannot represent requested grid");times.push_back(t);}candidate.getTimeSolver().setTimes(times);candidate.getTimeSolver().setInputStartTime(start);candidate.getTimeSolver().setInputNTimeSteps(steps);candidate.getTimeSolver().setInputTimeStepSize(dt);candidate.getTimeSolver().setCurrentTimeStep(0);candidate.getTimeSolver().setComputedTime(initial);
        setup.bindToModel(candidate);p.getStructuralPiezoLayeredSetup()=setup;setup.validate(candidate);
        const bool modal=setup.damping.kind==RStructuralPiezoDampingKind::UniformModal||setup.damping.kind==RStructuralPiezoDampingKind::PerMode||setup.damping.kind==RStructuralPiezoDampingKind::PerCluster;auto preliminary=setup;if(modal){preliminary.damping={};preliminary.sourceFingerprint.clear();}
        RStructuralPiezoLayeredModelAdapter adapter(candidate,preliminary);
        std::set<uint> physical;for(uint i=0;i<candidate.getNNodes();++i)physical.insert(candidate.getNodePhysicalId(i));for(auto v:r["design"].toObject()["outputs"].toArray())require(physical.count(integer(v.toObject()["physicalNodeId"])),"Unknown design output node");
        for(auto v:RPiezoExperimentDeclarations::forceChannels(object(r["excitation"]))){auto o=object(v);auto parts=string(o["channelId"]).split(':');uint id=parts[1].toUInt();auto node=std::find(adapter.mesh().nodeIds.begin(),adapter.mesh().nodeIds.end(),id);require(node!=adapter.mesh().nodeIds.end(),"Unknown excitation physical node");const auto nodal=RPiezoExperimentDeclarations::forceDirection(o,string(r["family"]),setup.frame);std::vector<double> direction(6*adapter.mesh().nodeIds.size(),0);std::copy(nodal.begin(),nodal.end(),direction.begin()+6*size_t(node-adapter.mesh().nodeIds.begin()));adapter.mesh().projectPhysical(direction,RStructuralPiezoPhysicalDomain::ForceAndMoment);}
        auto control=r["controller"].toObject();if(control["kind"].toString()=="discrete_state_space"){uint every=control.contains("controlEveryFESteps")?integer(control["controlEveryFESteps"]):1;require(number(control["samplingPeriod"])==dt*every,"Controller samplingPeriod differs from FE control period");}
        result.candidate=std::move(candidate);result.valid=true;result.code="ok";result.message="Whole experiment preview compiled";result.normalizedArguments=r;result.normalizedArguments["replaceLegacyConditions"]=replace;result.units=si();result.invalidation={{"results",true},{"restart",true},{"modes",true},{"rom",true},{"controllerGains",true},{"approval",true}};
        for(auto it=r.begin();it!=r.end();++it)result.changedPaths.append("/"+it.key());result.changedPaths.append("/problemSetup");result.changedPaths.append("/results");result.changedPaths.append("/timeSolver");
        QJsonArray ports;for(const auto &port:setup.ports)ports.append(QJsonObject{{"portId",port.readout.portId},{"role",int(port.readout.role)},{"readout",int(port.readout.readout)},{"unit",rStructuralPiezoReadoutUnit(port.readout.readout)}});
        result.report={{"totalMass",adapter.mesh().operators.totalMass},{"massUnit","kg"},{"fullDofs",int(adapter.data().fullDofs)},{"freeDofs",int(adapter.data().freeDofs)},{"denseDofLimit",2048},{"members",int(setup.members.size())},{"ports",ports},{"sourceFingerprint",setup.sourceFingerprint},{"removedLegacyConditions",removed},{"legacyConditionPolicy","Old loads/supports are REPLACED by the recipe, not migrated"},{"modalBackendRequired",modal},{"designBackendRequired",true},{"declarationValidation","Controller gains, modal design, observer, expression evaluation and controller numerical certification require the production backend before approval"},{"certification",modal?"Actual FE M/K and reference certified with preliminary damping none; modal C still requires backend":"Actual FE M/K/C and reference certified"},{"initialTime",initial},{"targetTime",times.back()},{"oldResultsInvalidated",true}};
    }catch(const RError &e){result.code="invalid_recipe";result.message=e.getMessage();}catch(const std::exception &e){result.code="invalid_recipe";result.message=QString::fromUtf8(e.what());}
    if(!result.valid)result.diagnostics.append(QJsonObject{{"code",result.code},{"message",result.message}});return result;
}

QJsonObject RPiezoExperimentService::modalInspectionRecipe(QJsonObject recipe) {
    recipe["controller"]=QJsonObject{{"kind","none"}};
    recipe["damping"]=QJsonObject{{"kind","none"}};
    auto design=recipe.value("design").toObject();design.remove("modeIndices");recipe["design"]=design;
    return recipe;
}

QJsonObject RPiezoExperimentService::recipeFromModel(const RModel &source) {
    if(source.getProblemSetup().getStructuralPiezoAxialSetup().enabled)return RPiezoAxialExperimentService::recipeFromModel(source);
    try {
        const auto &s=source.getProblemSetup().getStructuralPiezoLayeredSetup();require(s.enabled&&!s.sourceFingerprint.isEmpty(),"No bound layered experiment");s.validate(source);
        QJsonObject r{{"family",s.family==RStructuralPiezoLayeredModelFamily::PlanarBeam?"planarBeam":s.family==RStructuralPiezoLayeredModelFamily::Solid3D?"solid3D":"flatPlate"},{"frame",QJsonObject{{"origin",json(s.frame.origin)},{"ex",json(s.frame.ex)},{"ey",json(s.frame.ey)},{"ez",json(s.frame.ez)}}},{"units",si()},{"replaceLegacyConditions",false},{"dt",source.getProblemSetup().getStructuralDynamicsSetup().getTimeStep()},{"steps",int(source.getProblemSetup().getStructuralDynamicsSetup().getNSteps())}};
        QJsonArray materials;for(const auto &m:s.materials)materials.append(QJsonObject{{"materialId",m.materialId},{"form",m.form==RStructuralPiezoMaterialForm::StressCharge?"stressCharge":"strainCharge"},{"elasticityOrCompliance",json(m.elasticityOrCompliance)},{"coupling",json(m.coupling)},{"permittivity",json(m.permittivity)},{"density",m.density},{"piezoelectric",m.piezoelectric},{"sourceKind",m.sourceKind==RStructuralPiezoMaterialSourceKind::Example?"example":m.sourceKind==RStructuralPiezoMaterialSourceKind::Vendor?"vendor":"calibration"},{"sourceId",m.sourceId},{"sourceSha256",m.sourceSha256},{"notes",m.notes}});r["materials"]=materials;
        QJsonArray members;for(const auto &m:s.members){QJsonArray layers;for(const auto &l:m.layers)layers.append(QJsonObject{{"materialId",l.materialId},{"lowerZ",l.lowerZ},{"upperZ",l.upperZ},{"width",l.width},{"portId",l.portId},{"polarity",l.polarity},{"coverage",json(l.coverage)}});members.append(QJsonObject{{"physicalElementId",double(m.physicalElementId)},{"layers",layers}});}r["members"]=members;
        const char *roles[]={"actuator","sensor","actuatorSensor"},*readouts[]={"none","openCircuitVoltage","shortCircuitCharge","idealChargeAmplifier","actuatorCharge"},*dofs[]={"UX","UY","UZ","RX","RY","RZ"},*damping[]={"none","rayleigh","uniformModal","perMode","perCluster","imported"};QJsonArray ports;for(const auto &p:s.ports)ports.append(QJsonObject{{"portId",p.readout.portId},{"role",roles[int(p.readout.role)]},{"readout",readouts[int(p.readout.readout)]},{"initialValue",p.initialValue},{"Cf",p.readout.Cf},{"amplifierPolarity",p.readout.amplifierPolarity},{"Qref",p.readout.Qref},{"VoutBias",p.readout.VoutBias}});r["ports"]=ports;
        QJsonArray supports;for(const auto &v:s.supports)supports.append(QJsonObject{{"physicalNodeId",double(v.physicalNodeId)},{"dof",dofs[int(v.dof)]},{"value",v.value}});r["supports"]=supports;
        const auto field=[](const std::vector<RStructuralPiezoLayeredNodeField> &values){QJsonArray a;for(const auto &f:values)a.append(QJsonObject{{"physicalNodeId",double(f.physicalNodeId)},{"values",json(f.values)}});return a;};r["backgroundForces"]=field(s.backgroundForces);r["initialDisplacements"]=field(s.initialDisplacements);r["initialVelocities"]=field(s.initialVelocities);
        QJsonArray wn,wp;for(const auto &n:s.workpoint.nodes)wn.append(QJsonObject{{"physicalNodeId",double(n.physicalNodeId)},{"q0",json(n.q0)},{"f0",json(n.f0)}});for(const auto &p:s.workpoint.ports)wp.append(QJsonObject{{"portId",p.portId},{"V0",p.V0},{"Q0",p.Q0}});r["workpoint"]=QJsonObject{{"available",s.workpoint.available},{"nodes",wn},{"ports",wp}};
        const auto &d=s.damping;QJsonArray ratios,ends,imported;for(double x:d.ratios)ratios.append(x);for(uint x:d.clusterEnds)ends.append(double(x));for(double x:d.importedMatrix)imported.append(x);r["damping"]=QJsonObject{{"kind",damping[int(d.kind)]},{"rayleighAlpha",d.rayleighAlpha},{"rayleighBeta",d.rayleighBeta},{"uniformRatio",d.uniformRatio},{"ratios",ratios},{"clusterEnds",ends},{"importedDimension",double(d.importedDimension)},{"importedMatrix",imported},{"sourceId",d.sourceId},{"sourceSha256",d.sourceSha256}};
        const auto declaration=[](const QByteArray &bytes){QJsonParseError error;auto doc=QJsonDocument::fromJson(bytes,&error);require(error.error==QJsonParseError::NoError&&doc.isObject(),"Stored experiment has no supported JSON declaration");return doc.object();};r["controller"]=declaration(s.controllerConfiguration);r["excitation"]=declaration(s.excitationConfiguration);r["design"]=declaration(s.designConfiguration);
        finiteTree(r);parse(r);controllerShape(r["controller"].toObject(),r["design"].toObject(),s);return r;
    }catch(...){return {};}
}
