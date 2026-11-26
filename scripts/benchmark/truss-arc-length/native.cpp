// Standalone two-DOF continuation benchmark using Range's native TRUSS1 assembly.
#include <rstructural_truss_assembly.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {
constexpr double halfSpan = 1.;
constexpr double rise = .15;
constexpr double leftRigidity = 100000.;
constexpr double forceScale = leftRigidity * rise * rise * rise;
using Vector = std::array<double, 3>;
using Matrix = std::array<Vector, 3>;

double dot(const Vector &left, const Vector &right)
{
    return left[0]*right[0] + left[1]*right[1] + left[2]*right[2];
}

double norm(const Vector &values)
{
    return std::hypot(values[0], values[1], values[2]);
}

Vector solve(Matrix matrix, Vector rhs)
{
    for (std::size_t column = 0; column < matrix.size(); ++column) {
        auto pivot = column;
        for (auto row = column + 1; row < matrix.size(); ++row) {
            if (std::abs(matrix[row][column]) > std::abs(matrix[pivot][column]))
                pivot = row;
        }
        if (std::abs(matrix[pivot][column]) < 1e-12)
            throw std::runtime_error("The scaled continuation system is singular");
        std::swap(matrix[column], matrix[pivot]);
        std::swap(rhs[column], rhs[pivot]);
        for (auto row = column + 1; row < matrix.size(); ++row) {
            const double multiplier = matrix[row][column] / matrix[column][column];
            for (auto k = column + 1; k < matrix.size(); ++k)
                matrix[row][k] -= multiplier * matrix[column][k];
            rhs[row] -= multiplier * rhs[column];
        }
    }
    Vector solution{};
    for (std::size_t row = matrix.size(); row-- > 0;) {
        double value = rhs[row];
        for (auto column = row + 1; column < matrix.size(); ++column)
            value -= matrix[row][column] * solution[column];
        solution[row] = value / matrix[row][row];
    }
    if (!std::isfinite(norm(solution)))
        throw std::runtime_error("The continuation system produced a nonfinite solution");
    return solution;
}

struct Evaluation {
    Vector residual{};
    Matrix jacobian{};
};

class Truss {
public:
    explicit Truss(double rightRigidity)
        : members{{1, 0, 2, RStructuralTrussPassiveLaw{std::hypot(halfSpan, rise), leftRigidity}},
                  {2, 1, 2, RStructuralTrussPassiveLaw{std::hypot(halfSpan, rise), rightRigidity}}}
    {
    }

    Evaluation evaluate(const Vector &state, const Vector &constraint) const
    {
        // Positive normalized displacement coordinate 1 is downward.
        const std::vector<double> displacements{0., 0., 0., 0., 0., 0.,
                                                 rise*state[0], -rise*state[1], 0.};
        const auto assembly = RStructuralTrussAssembly::evaluate(nodes, displacements, members, inputs);
        const auto &force = assembly.internalForces;
        const auto &tangent = assembly.tangent;
        return {
            {force.at(6)/forceScale, -force.at(7)/forceScale-state[2], 0.},
            {{{tangent.findValue(6, 6)*rise/forceScale, -tangent.findValue(6, 7)*rise/forceScale, 0.},
              {-tangent.findValue(7, 6)*rise/forceScale, tangent.findValue(7, 7)*rise/forceScale, -1.},
              constraint}}
        };
    }

private:
    const std::vector<RStructuralTrussVector3> nodes{{-halfSpan, 0., 0.}, {halfSpan, 0., 0.}, {0., rise, 0.}};
    const std::vector<RStructuralTrussMember> members;
    const std::vector<RStructuralTrussInput> inputs{RStructuralTrussNoInput{}, RStructuralTrussNoInput{}};
};

Vector tangentAt(const Truss &truss, const Vector &state, const Vector &orientation)
{
    // Border the equilibrium Jacobian by the previous tangent. This stays
    // invertible at a simple load fold even when the structural tangent is singular.
    auto tangent = solve(truss.evaluate(state, orientation).jacobian, {0., 0., 1.});
    const double length = norm(tangent);
    for (double &component : tangent)
        component /= length;
    if (dot(tangent, orientation) <= 0)
        throw std::runtime_error("The tangent lost its continuation orientation");
    return tangent;
}

struct Point {
    Vector state;
    Vector tangent;
    double forceResidualN;
    int corrections;
};

Point correct(const Truss &truss, const Point &start, double step)
{
    auto predicted = start.state;
    for (std::size_t i = 0; i < predicted.size(); ++i)
        predicted[i] += step * start.tangent[i];
    auto candidate = predicted;
    for (int iteration = 0; iteration < 12; ++iteration) {
        auto evaluation = truss.evaluate(candidate, start.tangent);
        Vector offset{};
        for (std::size_t i = 0; i < offset.size(); ++i)
            offset[i] = candidate[i] - predicted[i];
        evaluation.residual[2] = dot(start.tangent, offset);
        if (norm(evaluation.residual) <= 5e-13) {
            return {candidate, tangentAt(truss, candidate, start.tangent),
                    forceScale*std::hypot(evaluation.residual[0], evaluation.residual[1]), iteration};
        }
        for (double &entry : evaluation.residual)
            entry = -entry;
        const auto correction = solve(evaluation.jacobian, evaluation.residual);
        for (std::size_t i = 0; i < candidate.size(); ++i)
            candidate[i] += correction[i];
    }
    throw std::runtime_error("The arc-length corrector did not converge");
}

void trace(const Truss &truss, double step)
{
    std::cout << "step,apex_x_m,apex_down_m,load_n,tangent_x,tangent_down,tangent_load,"
                 "force_residual_n,correction_iterations\n" << std::setprecision(17);
    Point point{{}, tangentAt(truss, {}, {0., 0., 1.}), 0., 0};
    for (int checkpoint = 0; checkpoint < 1200; ++checkpoint) {
        std::cout << checkpoint << ',' << rise*point.state[0] << ',' << rise*point.state[1]
                  << ',' << forceScale*point.state[2] << ',' << point.tangent[0] << ','
                  << point.tangent[1] << ',' << point.tangent[2] << ',' << point.forceResidualN
                  << ',' << point.corrections << '\n';
        if (point.state[1] >= 2.)
            return;
        point = correct(truss, point, step);
    }
    throw std::runtime_error("The continuation step budget was exhausted");
}
}

int main(int argc, char **argv)
{
    try {
        if (argc != 3)
            throw std::invalid_argument("Usage: truss_arc_length symmetric|unequal coarse|fine");
        const std::string_view caseName(argv[1]), level(argv[2]);
        if ((caseName != "symmetric" && caseName != "unequal") ||
            (level != "coarse" && level != "fine"))
            throw std::invalid_argument("Expected a known fixture and refinement level");
        trace(Truss(caseName == "symmetric" ? leftRigidity : .65*leftRigidity),
              level == "coarse" ? .04 : .02);
        if (!std::cout)
            throw std::runtime_error("Could not write the equilibrium trace");
    } catch (const RError &error) {
        std::cerr << error.getMessage().toStdString() << '\n';
        return 1;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
