#include "solver_setup_checker.h"
#include <rmesh_rebind_service.h>
#include <set>

void SolverSetupChecker::_init(const SolverSetupChecker *pSolverSetupChecker)
{
    if (pSolverSetupChecker)
    {

    }
}

SolverSetupChecker::SolverSetupChecker(const RModel &rModel)
    : rModel(rModel)
{
    this->_init();
}

SolverSetupChecker::SolverSetupChecker(const SolverSetupChecker &solverSetupChecker)
    : rModel(solverSetupChecker.rModel)
{
    this->_init(&solverSetupChecker);
}

SolverSetupChecker::~SolverSetupChecker()
{

}

SolverSetupChecker &SolverSetupChecker::operator =(const SolverSetupChecker &solverSetupChecker)
{
    this->_init(&solverSetupChecker);
    return (*this);
}

void SolverSetupChecker::perform(QStringList &warnings, QStringList &errors) const
{
    warnings.clear();
    errors.clear();

    if (this->rModel.getProblemTaskTree().getProblemTypeMask() == R_PROBLEM_NONE)
    {
        errors.append(QObject::tr("No solver problem task is configured."));
    }
    this->checkElements(warnings,errors);
    this->checkMaterials(warnings,errors);
    this->checkBoundaryConditions(warnings,errors);
}

void SolverSetupChecker::checkElements(QStringList &warnings, QStringList &errors) const
{
    if (this->rModel.getNElements() == 0)
    {
        errors.append("Empty model.");
        return;
    }

    // A line-only structural model is a complete 1D finite-element model; the
    // absence of volume entities is not a setup warning for rods and beams.
    if (this->rModel.getNVolumes() == 0 && this->rModel.getNLines() == 0)
    {
        warnings.append(QObject::tr("Model does not contain any volume elements."));
    }
}

void SolverSetupChecker::checkMaterials(QStringList &warnings, QStringList &errors) const
{
    RProblemTypeMask problemTypeMask = this->rModel.getProblemTaskTree().getProblemTypeMask();
    QList<RMaterialProperty::Type> materialProperties = RMaterialProperty::getRequiredTypes(problemTypeMask);

    // This proof is shared with the bounded native rebind geometry guard.
    // Only empty materials on verified noncontributing static boundary roles
    // qualify; structural surfaces, point mass, other tasks and unknown geometry
    // retain the general material gate.
    std::set<const RElementGroup *> materialFreeBoundaries;
    if (RMeshRebindService::hasMaterialFreeStaticBoundaryRoles(this->rModel))
    {
        for (uint p=0;p<this->rModel.getNPoints();++p) materialFreeBoundaries.insert(this->rModel.getPointPtr(p));
        for (uint s=0;s<this->rModel.getNSurfaces();++s) materialFreeBoundaries.insert(this->rModel.getSurfacePtr(s));
    }
    const auto materialFree=[&materialFreeBoundaries](const RElementGroup *group) {
        return group->getMaterial().size()==0 && materialFreeBoundaries.count(group)>0;
    };

    QStringList matErrors;
    // Check if entities have material group assigned.
    for (uint i=0;i<this->rModel.getNElementGroups();i++)
    {
        const RElementGroup *pElementGroup = this->rModel.getElementGroupPtr(i);

        if (materialFree(pElementGroup)) continue;

        if (pElementGroup->getMaterial().size() == 0)
        {
            QString errorMessage = QObject::tr("Entity %1 has no material assigned.").arg(pElementGroup->getName());
            matErrors.append(errorMessage);
        }
    }

    if (uint(matErrors.size()) == this->rModel.getNElementGroups())
    {
        errors.append(QObject::tr("Model has no material assigned."));
        return;
    }
    if (matErrors.size() > 10)
    {
        QString errorMessage = QObject::tr("Multiple") + " " + QLocale().toString(matErrors.size()) + " " + QObject::tr("entities have no material assigned.");
        errors.append(errorMessage);
        return;
    }
    if (matErrors.size() > 0)
    {
        errors.append(matErrors);
        return;
    }

    // Check if entities have material properties needed for starting the solver.
    for (uint i=0;i<this->rModel.getNElementGroups();i++)
    {
        const RElementGroup *pElementGroup = this->rModel.getElementGroupPtr(i);

        if (materialFree(pElementGroup)) continue;

        if (!pElementGroup->getMaterial().hasProperties(materialProperties))
        {
            QString errorMessage = QObject::tr("Entity %1 has a material that is missing required properties.").arg(pElementGroup->getName());
            warnings.append(errorMessage);
        }
    }
}

void SolverSetupChecker::checkBoundaryConditions(QStringList &warnings, QStringList &errors) const
{
    const auto hasEnabledComponent = [](const RBoundaryCondition &condition)
    {
        for (uint i = 0; i < condition.size(); ++i)
        {
            if (condition.getComponent(i).getEnabled())
                return true;
        }
        return false;
    };
    bool hasExplicit = false;
    bool hasImplicit = false;
    int inactiveConditions = 0;

    std::vector<RProblemType> problemTypes = RProblem::getTypes(this->rModel.getProblemTaskTree().getProblemTypeMask());

    for (uint i=0;i<this->rModel.getNElementGroups();i++)
    {
        const RElementGroup *pElementGroup = this->rModel.getElementGroupPtr(i);

        for (uint j=0;j<pElementGroup->getNBoundaryConditions();j++)
        {
            const auto &condition = pElementGroup->getBoundaryCondition(j);
            if (!hasEnabledComponent(condition))
            {
                if (inactiveConditions++ < 5)
                    warnings.append(QObject::tr("%1 on %2 has no enabled components and will be ignored.")
                        .arg(RBoundaryCondition::getName(condition.getType()), pElementGroup->getName()));
                continue;
            }
            if (condition.getExplicit())
            {
                hasExplicit = true;
            }
            else
            {
                hasImplicit = true;
            }
        }
    }

    if (inactiveConditions > 5)
        warnings.append(QObject::tr("Additional boundary conditions with no enabled components: %1.")
            .arg(inactiveConditions - 5));

    if (!hasExplicit && !hasImplicit)
    {
        errors.append(inactiveConditions == 0 ? QObject::tr("No boundary condition assigned.")
                                               : QObject::tr("No active boundary condition assigned."));
        return;
    }

    for (uint i=0;i<problemTypes.size();i++)
    {
        if (problemTypes[i] == R_PROBLEM_MESH)
        {
            continue;
        }
        hasExplicit = hasImplicit = false;

        std::vector<RBoundaryConditionType> conditionTypes = RBoundaryCondition::getTypes(problemTypes[i]);

        for (uint j=0;j<conditionTypes.size();j++)
        {
            if ((RBoundaryCondition::getExplicit(conditionTypes[j]) && hasExplicit) ||
                (!RBoundaryCondition::getExplicit(conditionTypes[j]) && hasImplicit))
            {
                continue;
            }
            for (uint k=0;k<this->rModel.getNElementGroups();k++)
            {
                const RElementGroup *pElementGroup = this->rModel.getElementGroupPtr(k);

                if (pElementGroup->hasBoundaryCondition(conditionTypes[j]) &&
                    hasEnabledComponent(pElementGroup->getBoundaryCondition(conditionTypes[j])))
                {
                    if (RBoundaryCondition::getExplicit(conditionTypes[j]))
                    {
                        hasExplicit = true;
                    }
                    else
                    {
                        hasImplicit = true;
                    }
                    break;
                }
            }
            if (hasExplicit && hasImplicit)
            {
                break;
            }
        }

        if (!hasExplicit)
        {
            warnings.append(QObject::tr("%1: No explicit boundary condition assigned.").arg(RProblem::getName(problemTypes[i])));
        }
        // Modal eigenvalue analysis is defined by the constrained stiffness and
        // mass operators; it does not require an implicit load boundary condition.
        if (!hasImplicit && problemTypes[i] != R_PROBLEM_STRESS_MODAL)
        {
            warnings.append(QObject::tr("%1: No implicit boundary condition assigned.").arg(RProblem::getName(problemTypes[i])));
        }
    }
}
