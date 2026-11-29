#include "rpiezo_agent_contract.h"
#include <rml_model.h>
#include <rpiezo_experiment_service.h>
#include <piezo_axial_backend_bridge.h>
#include <piezo_native_backend_bridge.h>
#include <QCryptographicHash>
#include <stdexcept>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>
#include <QUrl>
#include <cmath>
#include <limits>

namespace {
using J = QJsonObject;
using A = QJsonArray;
J object(const J &properties, const A &required = {}) {
    return {{"type","object"},{"properties",properties},{"required",required},{"additionalProperties",false}};
}
J enumeration(A values) { return {{"type","string"},{"enum",values}}; }
J text(int maximum=4096) { return {{"type","string"},{"maxLength",maximum}}; }
J identifier() { auto s=text(128);s["minLength"]=1;return s; }
J number() { return {{"type","number"}}; }
J positive() { return {{"type","number"},{"exclusiveMinimum",0}}; }
J integer(int minimum,int maximum) {return {{"type","integer"},{"minimum",minimum},{"maximum",maximum}};}
J list(const J &items,int minimum=0,int maximum=256) {return {{"type","array"},{"items",items},{"minItems",minimum},{"maxItems",maximum}};}
J vector(int size) {return list(number(),size,size);}
J numbers() {return list(number(),0,256);}
J matrix() {return list(list(number(),1,256),1,256);}
J alternatives(const A &values) {return {{"anyOf",values}};}
J gain() {return alternatives({number(),matrix()});}
J boolean() {return {{"type","boolean"}};}
J sha() {return {{"type","string"},{"pattern","^[0-9a-f]{64}$"},{"minLength",64},{"maxLength",64}};}

// Deliberately only the keywords used by recipeSchema(). Unknown keywords fail
// closed so schema changes cannot silently create a wider runtime acceptance.
bool matches(const QJsonValue &value,const J &s,const QString &path,QString *error,int depth=0) {
    auto fail=[&](const QString &message){*error=path+": "+message;return false;};
    if(depth>40)return fail("schema depth exceeded");
    static const QSet<QString> keywords{"type","properties","required","additionalProperties","items","minItems","maxItems",
        "minLength","maxLength","minimum","maximum","exclusiveMinimum","exclusiveMaximum","enum","const","pattern","anyOf"};
    for(auto it=s.begin();it!=s.end();++it)if(!keywords.contains(it.key()))return fail("unknown contract keyword");
    if(s.contains("anyOf")) {
        const auto branches=s.value("anyOf").toArray();if(branches.isEmpty())return fail("empty schema alternatives");
        for(const auto &branch:branches){QString ignored;if(branch.isObject()&&matches(value,branch.toObject(),path,&ignored,depth+1))return true;}
        return fail("does not match an admitted variant");
    }
    const auto type=s.value("type").toString();
    if(type=="object") {
        if(!value.isObject())return fail("expected object");const auto o=value.toObject(),props=s.value("properties").toObject();
        for(const auto &key:s.value("required").toArray())if(!o.contains(key.toString()))return fail("missing "+key.toString());
        for(auto it=o.begin();it!=o.end();++it){if(!props.contains(it.key()))return fail("unknown field "+it.key());
            if(!matches(it.value(),props.value(it.key()).toObject(),path+'/'+it.key(),error,depth+1))return false;}
    } else if(type=="array") {
        if(!value.isArray())return fail("expected array");const auto a=value.toArray();
        if(a.size()<s.value("minItems").toInt(0)||a.size()>s.value("maxItems").toInt(256))return fail("array size exceeds contract");
        for(int i=0;i<a.size();++i)if(!matches(a[i],s.value("items").toObject(),path+'/'+QString::number(i),error,depth+1))return false;
    } else if(type=="string") {
        if(!value.isString())return fail("expected string");const auto t=value.toString();
        if(t.size()<s.value("minLength").toInt(0)||t.size()>s.value("maxLength").toInt(4096))return fail("string length exceeds contract");
        if(s.contains("pattern")&&!QRegularExpression(s.value("pattern").toString()).match(t).hasMatch())return fail("string grammar mismatch");
    } else if(type=="number"||type=="integer") {
        if(!value.isDouble()||!std::isfinite(value.toDouble()))return fail("expected finite number");const double n=value.toDouble();
        if(type=="integer"&&std::floor(n)!=n)return fail("expected integer");
        if((s.contains("minimum")&&n<s["minimum"].toDouble())||(s.contains("maximum")&&n>s["maximum"].toDouble())
            ||(s.contains("exclusiveMinimum")&&n<=s["exclusiveMinimum"].toDouble())
            ||(s.contains("exclusiveMaximum")&&n>=s["exclusiveMaximum"].toDouble()))return fail("number outside contract");
    } else if(type=="boolean") {if(!value.isBool())return fail("expected boolean");}
    else return fail("unknown schema type");
    if(s.contains("const")&&value!=s.value("const"))return fail("constant mismatch");
    if(s.contains("enum")&&!s.value("enum").toArray().contains(value))return fail("unknown choice");
    return true;
}
bool boundedTree(const QJsonValue &v,int depth,int &remaining) {
    if(depth>32||--remaining<0)return false;
    if(v.isDouble())return std::isfinite(v.toDouble());
    if(v.isString()) {
        const auto t=v.toString();if(t.size()>8192)return false;
        for(int i=0;i<t.size();++i){const auto c=t[i];if(c.unicode()==0)return false;
            if(c.isHighSurrogate()){if(i+1>=t.size()||!t[++i].isLowSurrogate())return false;}
            else if(c.isLowSurrogate())return false;}
        return true;
    }
    if(v.isBool())return true;
    if(v.isArray()){if(v.toArray().size()>16384)return false;for(const auto &x:v.toArray())if(!boundedTree(x,depth+1,remaining))return false;return true;}
    if(v.isObject()){const auto o=v.toObject();if(o.size()>64)return false;for(auto it=o.begin();it!=o.end();++it)
        if(it.key().size()>128||!boundedTree(it.value(),depth+1,remaining))return false;return true;}
    return false;
}
RPiezoAgentContract::Validation reject(const QString &code,const QString &message){return {false,code,message};}
}

QJsonObject RPiezoAgentContract::recipeSchema() {
    const auto id=identifier(),n=number(),pid=integer(1,2147483647),v6=vector(6);
    const auto frame=object({{"origin",vector(3)},{"ex",vector(3)},{"ey",vector(3)},{"ez",vector(3)}},{"origin","ex","ey","ez"});
    const auto material=object({{"materialId",id},{"form",enumeration({"stressCharge","strainCharge"})},
        {"elasticityOrCompliance",vector(36)},{"coupling",vector(18)},{"permittivity",vector(9)},
        {"density",positive()},{"piezoelectric",boolean()},{"sourceKind",enumeration({"example","vendor","calibration"})},
        {"sourceId",text(4096)},{"sourceSha256",sha()},{"notes",text(4096)}},
        {"materialId","form","elasticityOrCompliance","coupling","permittivity","density","piezoelectric","sourceKind","sourceId","sourceSha256"});
    const auto layer=object({{"materialId",id},{"lowerZ",n},{"upperZ",n},{"width",positive()},{"portId",text(128)},
        {"polarity",J{{"type","integer"},{"enum",A{-1,1}}}},{"coverage",vector(4)}},
        {"materialId","lowerZ","upperZ","width","portId","polarity","coverage"});
    const auto member=alternatives({
        object({{"physicalElementId",pid},{"layers",list(layer,1,16)}},{"physicalElementId","layers"}),
        object({{"physicalElementId",pid},{"kind",enumeration({"active"})},{"materialId",id},{"area",positive()},{"portId",id},
            {"polarity",J{{"type","integer"},{"enum",A{-1,1}}}}},{"physicalElementId","kind","materialId","area","portId","polarity"}),
        object({{"physicalElementId",pid},{"kind",enumeration({"passive"})},{"materialId",id},{"area",positive()}},
            {"physicalElementId","kind","materialId","area"}),
        object({{"physicalElementId",pid},{"kind",enumeration({"cable"})},{"materialId",id},{"area",positive()},{"initialTension",n}},
            {"physicalElementId","kind","materialId","area"})});
    const auto port=object({{"portId",id},{"role",enumeration({"actuator","sensor","actuatorSensor"})},
        {"readout",enumeration({"none","openCircuitVoltage","shortCircuitCharge","idealChargeAmplifier","actuatorCharge"})},
        {"Cf",n},{"amplifierPolarity",J{{"type","integer"},{"enum",A{-1,1}}}},{"Qref",n},{"VoutBias",n},{"initialValue",n}},
        {"portId","role","readout","initialValue"});
    const auto field=object({{"physicalNodeId",pid},{"values",v6}},{"physicalNodeId","values"});
    const auto workpoint=object({{"available",boolean()},
        {"nodes",list(object({{"physicalNodeId",pid},{"q0",v6},{"f0",v6}},{"physicalNodeId","q0","f0"}))},
        {"ports",list(object({{"portId",id},{"V0",n},{"Q0",n}},{"portId","V0","Q0"}),0,32)}},
        {"available","nodes","ports"});
    const auto damping=object({{"kind",enumeration({"none","rayleigh","uniformModal","perMode","perCluster","imported"})},
        {"rayleighAlpha",n},{"rayleighBeta",n},{"uniformRatio",n},{"ratios",numbers()},
        {"clusterEnds",list(integer(1,128),0,128)},{"importedDimension",integer(0,128)},
        {"importedMatrix",list(n,0,16384)},{"sourceId",text()},{"sourceSha256",alternatives({sha(),J{{"type","string"},{"const",""}}})}},{"kind"});
    J common{{"kind",enumeration({"none"})},{"controlEveryFESteps",integer(1,1000000)},
        {"stateSource",enumeration({"full_fe","sensor_only"})},{"selectedOutputs",list(id,0,64)},
        {"voltageLower",numbers()},{"voltageUpper",numbers()},{"deltaVoltageLimits",numbers()}};
    A variants;
    const auto variant=[&](const QString &kind,J extra={},A required={}) {
        J props=common;props["kind"]=enumeration({kind});for(auto it=extra.begin();it!=extra.end();++it)props[it.key()]=it.value();
        required.prepend("kind");variants.append(object(props,required));
    };
    J feedback{{"reference",numbers()},{"bias",numbers()}};
    variant("none");
    auto f=feedback;f["gain"]=gain();variant("velocity_feedback",f,{"gain"});
    for(const auto &kind:{QString("PI"),QString("PD"),QString("PID")}) {
        auto props=feedback;props["kp"]=gain();A required{"kp"};
        if(kind!="PD"){props["ki"]=gain();required.append("ki");}
        if(kind!="PI"){props["kd"]=gain();props["derivativeFilterAlpha"]=J{{"type","number"},{"minimum",0},{"exclusiveMaximum",1}};
            required.append("kd");required.append("derivativeFilterAlpha");}
        variant(kind,props,required);
    }
    auto discrete=feedback;
    for(const auto *key:{"Ac","Bc","Cc","Dc"})discrete[key]=matrix();
    discrete["initialState"]=numbers();discrete["samplingPeriod"]=positive();
    discrete["inputUnits"]=list(text(32),1,64);discrete["outputUnits"]=list(enumeration({"V"}),1,32);
    variant("discrete_state_space",discrete,{"Ac","Bc","Cc","Dc","samplingPeriod","inputUnits","outputUnits"});
    const auto observer=object({{"processCovariance",matrix()},{"measurementCovariance",matrix()},{"initialPrior",numbers()}},
        {"processCovariance","measurementCovariance"});
    J optimal{{"Q",matrix()},{"R",matrix()},{"stateReference",numbers()},{"observer",observer}};
    variant("LQR",optimal,{"Q","R"});optimal["Qf"]=matrix();optimal["horizon"]=integer(1,64);
    optimal["verificationTolerance"]=positive();optimal["maxIterations"]=integer(1,10000);
    variant("MPC",optimal,{"Q","R","Qf","horizon","voltageLower","voltageUpper","deltaVoltageLimits"});
    const auto harmonic=object({{"amplitude",n},{"frequencyHz",n},{"phaseRad",n}},{"amplitude","frequencyHz","phaseRad"});
    A terms{
        object({{"kind",enumeration({"constant"})},{"value",n}},{"kind","value"}),
        object({{"kind",enumeration({"expression"})},{"expression",text(4096)}},{"kind","expression"}),
        object({{"kind",enumeration({"sine"})},{"amplitude",n},{"frequencyHz",n},{"phaseRad",n}},{"kind","amplitude","frequencyHz","phaseRad"}),
        object({{"kind",enumeration({"multisine"})},{"components",list(harmonic,1,32)}},{"kind","components"}),
        object({{"kind",enumeration({"chirp"})},{"amplitude",n},{"startTime",n},{"duration",positive()},
            {"startFrequencyHz",n},{"endFrequencyHz",n},{"phaseRad",n}},
            {"kind","amplitude","startTime","duration","startFrequencyHz","endFrequencyHz","phaseRad"}),
        object({{"kind",enumeration({"smoothPulse"})},{"amplitude",n},{"startTime",n},{"riseTime",positive()},{"holdTime",n},{"fallTime",positive()}},
            {"kind","amplitude","startTime","riseTime","holdTime","fallTime"}),
        object({{"kind",enumeration({"table"})},{"times",numbers()},{"values",numbers()},{"interpolation",enumeration({"linear"})},
            {"outOfRange",enumeration({"error","hold","zero"})}},{"kind","times","values","interpolation","outOfRange"})};
    const auto channel=object({{"channelId",text(128)},{"unit",enumeration({"N","N m"})},{"terms",list(alternatives(terms),1,32)}},
        {"channelId","unit","terms"});
    J unitProps;const J units{{"system","SI"},{"elasticity","Pa"},{"compliance","1/Pa"},{"stressCoupling","C/m^2"},
        {"strainCoupling","m/V"},{"permittivity","F/m"},{"density","kg/m^3"},{"length","m"},{"time","s"},
        {"force","N"},{"voltage","V"},{"charge","C"},{"rotation","rad"}};A unitKeys;
    for(auto it=units.begin();it!=units.end();++it){unitProps[it.key()]=J{{"type","string"},{"const",it.value()}};unitKeys.append(it.key());}
    const auto output=object({{"id",id},{"physicalNodeId",pid},{"quantity",enumeration({"displacement","velocity","acceleration"})},
        {"dof",enumeration({"X","Y","Z","RX","RY","RZ"})},{"unit",text(32)}},{"id","physicalNodeId","quantity","dof"});
    J props{{"family",enumeration({"axialRod","planarBeam","flatPlate","solid3D"})},{"frame",frame},
        {"materials",list(material,1,32)},{"members",list(member,1,256)},{"ports",list(port,1,32)},
        {"supports",list(object({{"physicalNodeId",pid},{"dof",enumeration({"UX","UY","UZ","RX","RY","RZ"})},{"value",n}},
            {"physicalNodeId","dof","value"}),0,768)},
        {"backgroundForces",list(field)},{"initialDisplacements",list(field)},{"initialVelocities",list(field)},
        {"workpoint",workpoint},{"damping",damping},{"controller",alternatives(variants)},
        {"excitation",object({{"channels",list(channel,0,64)},{"externalFunctions",list(object({}),0,0)},
            {"externalSources",list(object({}),0,0)}},{"channels"})},
        {"design",object({{"modeIndices",list(integer(0,127),1,128)},{"outputs",list(output,0,64)}},{"outputs"})},
        {"dt",positive()},{"steps",integer(1,1000000)},{"units",object(unitProps,unitKeys)},
        {"replaceLegacyConditions",boolean()},
        {"template",object({{"kind",enumeration({"axialTruss","cantileverBeam","flatPlate","solidHex","solidTet"})},
            {"length",positive()},{"width",positive()},{"thickness",positive()},{"patchThickness",positive()},{"elements",integer(1,100)}},
            {"kind","length","width","thickness","elements"})}};
    return object(props,{"family","frame","materials","members","ports","supports","backgroundForces","initialDisplacements",
        "initialVelocities","workpoint","damping","controller","excitation","design","dt","steps","units","replaceLegacyConditions"});
}

RPiezoAgentContract::Validation RPiezoAgentContract::validate(const J &recipe) {
    int remaining=32768;
    if(!boundedTree(recipe,0,remaining)||QJsonDocument(recipe).toJson(QJsonDocument::Compact).size()>MaximumRecipeBytes)
        return reject("PIEZO_AGENT_RECIPE_LIMIT","Recipe is nonfinite, null, too deep, or exceeds the bounded Agent contract.");
    if(recipe.value("controller").toObject().value("kind")==QJsonValue("external")
        ||!recipe.value("excitation").toObject().value("externalFunctions").toArray().isEmpty()
        ||!recipe.value("excitation").toObject().value("externalSources").toArray().isEmpty())
        return reject("PIEZO_AGENT_EXTERNAL_EXECUTION_DENIED","External programs and file functions require the separate trusted workflow; this Agent contract admits declarations only.");
    QString error;if(!matches(recipe,recipeSchema(),"recipe",&error))return reject("PIEZO_AGENT_RECIPE_INVALID",error);
    for(const auto &entry:recipe.value("ports").toArray()) {
        const auto id=entry.toObject().value("portId").toString();
        const auto encoded=QUrl::toPercentEncoding(id);
        if(id.trimmed()!=id||encoded.isEmpty()||encoded.size()+QByteArray("piezo:action::amplitudeLimited").size()>128
            ||encoded.size()+QByteArray("piezo:port::amplifierVoltage:absolute").size()>128)
            return reject("PIEZO_AGENT_CHANNEL_LIMIT","Port identity cannot fit the canonical 128-byte result-channel contract.");
        for(const auto c:id)if(c.unicode()<32||c.unicode()==127)return reject("PIEZO_AGENT_RECIPE_INVALID","Port identity contains a control character.");
    }
    return {true,"ok",{}};
}
RPiezoAgentContract::Validation RPiezoAgentContract::validateSourceBudget(const RModel &source,const J &recipe) {
    const auto valid=validate(recipe);if(!valid.valid)return valid;
    quint64 nodes=source.getNNodes();const auto family=recipe.value("family").toString();
    if(recipe.contains("template")) {
        if(source.getNNodes()||source.getNElements())return reject("PIEZO_AGENT_TEMPLATE_SOURCE","Templates require an empty source document.");
        const auto t=recipe.value("template").toObject();const quint64 cells=quint64(t.value("elements").toInt());
        nodes=(cells+1)*(family=="solid3D"?6u:family=="flatPlate"?2u:1u);
    }
    const quint64 per=family=="flatPlate"?5u:3u;
    if(nodes==0||nodes>quint64(MaximumDesignDofs)/per||source.getNElements()>512)
        return reject("PIEZO_AGENT_DESIGN_LIMIT","Interactive Agent design is limited to 128 full supported coordinates before native/backend allocation; use the workbench for larger models.");
    return {true,"ok",{}};
}
QJsonObject RPiezoAgentContract::catalog(const RModel &source,const J &recipe) {
    const auto valid=validateSourceBudget(source,recipe);if(!valid.valid)throw std::invalid_argument(valid.message.toStdString());
    const RModel model=recipe.contains("template")?RPiezoExperimentService::templateCandidate(source,recipe.value("template").toObject()):source;
    A nodes,members;
    for(uint i=0;i<model.getNNodes();++i){const auto &n=model.getNode(i);nodes.append(J{{"physicalNodeId",double(model.getNodePhysicalId(i))},
        {"xyzM",A{n.getX(),n.getY(),n.getZ()}}});}
    for(uint i=0;i<model.getNElements();++i){const auto &e=model.getElement(i);if(e.getType()==R_ELEMENT_POINT)continue;
        A ends;for(uint j=0;j<e.size();++j)ends.append(double(model.getNodePhysicalId(e.getNodeId(j))));
        members.append(J{{"physicalElementId",double(model.getElementPhysicalId(i))},{"type",RElement::getName(e.getType())},{"physicalNodeIds",ends}});}
    return {{"nodes",nodes},{"members",members},{"ports",recipe.value("ports")},{"outputs",recipe.value("design").toObject().value("outputs")},
        {"coordinateOrder","Physical IDs; candidate template IDs are proposals, not accepted source geometry"}};
}
QJsonObject RPiezoAgentContract::inspectDesign(const RModel &source,const J &recipe) {
    const auto valid=validateSourceBudget(source,recipe);if(!valid.valid)throw std::invalid_argument(valid.message.toStdString());
    const auto probe=RPiezoExperimentService::modalInspectionRecipe(recipe);
    const auto candidate=RPiezoExperimentService::preview(source,probe);
    if(!candidate.valid)throw std::invalid_argument(candidate.message.toStdString());
    if(candidate.report.value("freeDofs").toInt(MaximumDesignDofs+1)>MaximumDesignDofs)
        throw std::invalid_argument("Interactive free-coordinate budget exceeded");
    const auto package=recipe.value("family")==QJsonValue("axialRod")
        ?PiezoAxialBackendBridge::create(candidate.candidate).exportPackage:PiezoNativeBackendBridge::create(candidate.candidate).exportPackage;
    const auto design=package.value("design").toObject();J modal;
    for(const auto *key:{"selectedModes","omega","clusters","modalResiduals","massOrthogonalityError"})modal[key]=design.value(key);
    const int modes=design.value("omega").toArray().size();
    const auto digest=[](const J &o){return QString::fromLatin1(QCryptographicHash::hash(QJsonDocument(o).toJson(QJsonDocument::Compact),QCryptographicHash::Sha256).toHex());};
    const auto runtime=package.value("privateRuntime").toObject();J versions;
    for(const auto *key:{"python","numpy","scipy"})versions[key]=runtime.value(key);
    return {{"basis","no-controller-no-damping-full-modal-probe"},{"controllerCertified",false},{"dampingCertified",false},
        {"independentResultVerified",false},{"originalRecipeSha256",digest(recipe)},{"probeRecipeSha256",digest(probe)},
        {"fullDofs",candidate.report.value("fullDofs")},{"freeDofs",candidate.report.value("freeDofs")},
        {"sourceFingerprint",package.value("sourceFingerprint")},{"modal",modal},{"dofs",package.value("dofs")},
        {"inputs",package.value("inputs")},{"outputs",package.value("outputs")},{"forceCatalog",package.value("forceCatalog")},
        {"controllerDimensions",J{{"fullModalState",2*modes},{"actuators",package.value("inputs").toArray().size()},
            {"availableOutputs",package.value("outputs").toArray().size()},
            {"selectionRule","Q/Qf use twice the number of selected whole-cluster modes; R uses actuator count; observer measurement covariance uses selected outputs"}}},
        {"runtimeVersions",versions},{"backendIdentity",package.value("backendIdentity")}};
}

QJsonObject RPiezoAgentContract::capabilities() {
    return {{"version",Version},{"maximumRecipeBytes",MaximumRecipeBytes},{"maximumResponseBytes",MaximumResponseBytes},
        {"maximumDesignDofs",MaximumDesignDofs},{"coordinateBudget","conservative-full-supported-coordinates"},
        {"externalExecution",false},{"requiresManualApproval",true},{"units","SI"},
        {"families",A{"axialRod","planarBeam","flatPlate","solid3D"}},
        {"physicsAuthority","existing Core whole-experiment preview and production backend"},
        {"independentPiezoResultVerifier",false},{"axialAcceptedEndpointVerifier",true}};
}
