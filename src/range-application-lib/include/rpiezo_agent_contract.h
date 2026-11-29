#ifndef RPIEZO_AGENT_CONTRACT_H
#define RPIEZO_AGENT_CONTRACT_H

#include <QJsonObject>
#include <QString>
class RModel;

//! Bounded declarative Agent surface. Core preview remains the physics authority.
//! No external program/file execution is admitted by this contract.
class RPiezoAgentContract
{
public:
    static constexpr int Version = 1;
    // Leave room for the Host/Core envelope and audit fields under their
    // existing 64-KiB transaction limit; do not widen that authority here.
    static constexpr int MaximumRecipeBytes = 48 * 1024;
    static constexpr int MaximumResponseBytes = 256 * 1024;
    static constexpr int MaximumDesignDofs = 128;
    struct Validation {
        bool valid = false;
        QString code, message;
    };
    static QJsonObject recipeSchema();
    static QJsonObject capabilities();
    static Validation validate(const QJsonObject &recipe);
    //! Conservative full-coordinate bound checked before native/backend work.
    static Validation validateSourceBudget(const RModel &source, const QJsonObject &recipe);
    //! Pure read projection; no numerical worker. Throws for an unsafe contract.
    static QJsonObject catalog(const RModel &source, const QJsonObject &recipe);
    //! Real numerical backend on an explicitly labeled modal probe, not a
    //! preview/approval or certification of the original controller/damping.
    static QJsonObject inspectDesign(const RModel &source, const QJsonObject &recipe);
};
#endif
